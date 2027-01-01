#include "dataTransfer.hpp"
#include "base64.hpp"                                               /// Base64 encoding and decoding utilities.
#include <Esp.h>                                                    /// The space a firmware update may take.
#include <inttypes.h>                                               /// PRIu32: uint32_t is not unsigned int on every core.
#ifdef ESP8266
#include <Updater.h>                                                /// ESP8266-specific firmware update functionality.
#elif defined ESP32
#include <Update.h>                                                 /// ESP32-specific firmware update functionality.
#else
#include <Update.h>                                                 /// Native unit-test shim (test/_shims).
#endif

namespace {
  // Throws away a firmware image that will never be finished. The ESP8266 Updater has no abort();
  // its end(false) resets quietly, while the ESP32 one logs the unfinished image as an error.
  void abortFirmwareUpdate() {
#ifdef ESP8266
    (void)Update.end(false);
#else
    Update.abort();
#endif
  }
} // namespace

DataTransfer::DataTransfer(void (*checkOkCallback)(bool isValid), bool (*fileInUseCallback)(const char* fileName)) :
  checkOkCallback(checkOkCallback),
  fileInUseCallback(fileInUseCallback),

  md5() {}

DataTransfer::~DataTransfer() {
  if(receivedFile) {
    receivedFile.close();
  }
}

bool DataTransfer::begin(uint32_t fileSize, const char* fileMd5, const char* fileName) {
  if(fileSize == 0U) {
    dataTransferErrState.setError(DataTransferError::FILE_SIZE_ZERO);
    return false;
  }
  if(fileMd5 == nullptr) {
    dataTransferErrState.setError(DataTransferError::FILE_MD5_NULLPTR);
    return false;
  }
  if(strlen(fileMd5) == 0U) {
    dataTransferErrState.setError(DataTransferError::FILE_MD5_INVALID);
    return false;
  }
  if(fileName == nullptr) {
    dataTransferErrState.setError(DataTransferError::FILE_NAME_NULLPTR);
    return false;
  }
  if(strlen(fileName) == 0U) {
    dataTransferErrState.setError(DataTransferError::FILE_NAME_INVALID);
    return false;
  }
  if(!FileName::isValidFileName(fileName)) {
    dataTransferErrState.setError(DataTransferError::FILE_NAME_NOT_ALLOWED);
    return false;
  }
  // Asked before anything here is touched: the transfer ends by renaming a new file onto this
  // name, and littlefs frees the blocks of the one it replaces even while a reader still holds it
  // open - the reader would go on reading blocks the allocator has since handed out.
  if((fileInUseCallback != nullptr) && fileInUseCallback(fileName)) {
    Logger::get()->printf_P(PSTR("[FT] File is still in use: %s\r\n"), fileName);
    dataTransferErrState.setError(DataTransferError::FILE_IN_USE);
    return false;
  }
  // The earlier transfer ends here, with whatever it had to report: a failure below must not leave
  // its state running on this one's name and checksum.
  transferState = TransferState::IDLE;
  dataTransferErrState.clearAllErrors();
  fileSizeLocal = fileSize;
  memset(fileMd5Local, '\0', sizeof(fileMd5Local));
  strncpy(fileMd5Local, fileMd5, sizeof(fileMd5Local) - 1U);
  fileMd5Local[sizeof(fileMd5Local) - 1U] = '\0';
  nextFilePieceNumberLocal = 0U;
  remainingFileSizeLocal = fileSize;
  memset(fileNameLocal, '\0', sizeof(fileNameLocal));
  strncpy(fileNameLocal, fileName, sizeof(fileNameLocal) - 1U);
  fileNameLocal[sizeof(fileNameLocal) - 1U] = '\0';
  if(receivedFile) {
    receivedFile.close();
  }
  // Releasing an image the previous transfer left open has to happen before the flag is
  // recomputed: past that point nothing remembers one was open, so neither the cleanup nor the
  // timeout reaches it. Update.begin() also refuses while one is still open.
  if(isFwTransfer) {
    abortFirmwareUpdate();
  }
  isFwTransfer = FileName::isOwnFirmwareFileName(fileNameLocal);
  if(isFwTransfer) {
    // Asked here too: the ESP8266 Updater rounds the size up to a sector, which takes one close to
    // 2^32 to 0, and the ESP32 one takes the largest for "not known".
    if(fileSizeLocal > ESP.getFreeSketchSpace()) {
      Logger::get()->printf_P(PSTR("[FT] Firmware does not fit: %" PRIu32 "\r\n"), fileSizeLocal);
      dataTransferErrState.setError(DataTransferError::NOT_ENOUGH_STORAGE);
      isFwTransfer = false;
      return false;
    }
    const bool updateBeginResult = Update.begin(fileSizeLocal);
    Logger::get()->printf_P(PSTR("[FT] Firmware update begin -> %s\r\n"), Str::getStateStr(updateBeginResult));
    // Neither early return below reaches CLEANUP, which is where the flag is otherwise cleared:
    // left standing, it makes the next transfer throw away an image that is not there.
    if(!updateBeginResult) {
      dataTransferErrState.setError(DataTransferError::FW_UPGRADE_BEGIN_FAILED);
      isFwTransfer = false;
      return false;
    }
    if(!Update.setMD5(fileMd5Local)) {
      Logger::get()->printf_P(PSTR("[FT] Failed to set MD5 for firmware update!\r\n"));
      dataTransferErrState.setError(DataTransferError::FW_UPGRADE_SET_MD5_FAILED);
      abortFirmwareUpdate();
      isFwTransfer = false;
      return false;
    }
  } else {
    // Opened before the free space is measured: "w" truncates, so a temp file an interrupted
    // transfer left behind is reclaimed rather than counted against this one.
    receivedFile = LittleFS.open(FPSTR(FileName::getTempFileLocation()), "w");
    if(!receivedFile) {
      Logger::get()->printf_P(PSTR("[FT] Opening failed for write: %s\r\n"), FileName::getTempFileLocation());
      dataTransferErrState.setError(DataTransferError::TEMP_FILE_OPENING_ERROR);
      return false;
    }
#ifdef ESP8266
    FSInfo fsInfo;
    LittleFS.info(fsInfo);
    const uint32_t freeSpace = fsInfo.totalBytes - fsInfo.usedBytes;
#elif defined ESP32
    const uint32_t freeSpace = LittleFS.totalBytes() - LittleFS.usedBytes();
#else
    const uint32_t freeSpace = static_cast<uint32_t>(LittleFS.totalBytes() - LittleFS.usedBytes());
#endif
    const bool isEnoughFreeSpace = freeSpace > fileSizeLocal;
    if(!isEnoughFreeSpace) {
      Logger::get()->printf_P(PSTR("[FT] Not enough free space!\r\n  Available: %" PRIu32 "\r\n  Required: %" PRIu32 "\r\n"), freeSpace, fileSizeLocal);
      dataTransferErrState.setError(DataTransferError::NOT_ENOUGH_STORAGE);
      receivedFile.close();
      return false;
    }
  }
  Logger::get()->printf_P(PSTR("[FT] File transfer started:\r\n  Name: %s\r\n  Size: %" PRIu32 "\r\n  MD5: %s\r\n"), fileNameLocal, fileSizeLocal, fileMd5Local);
  transferTimeoutTimer = millis();
  transferState = TransferState::STORING;
  return true;
}

bool DataTransfer::storeBase64(uint32_t filePieceNumber, const char* fileData) {
  if(transferState != TransferState::STORING) {
    dataTransferErrState.setError(DataTransferError::BEGIN_NOT_CALLED);
    return false;
  }
  if(filePieceNumber != nextFilePieceNumberLocal) {
    dataTransferErrState.setError(DataTransferError::WRONG_FILE_PIECE_NUMBER);
    return false;
  }
  if(remainingFileSizeLocal == 0U) {
    dataTransferErrState.setError(DataTransferError::FILE_ALREADY_STORED);
    return false;
  }
  if(fileData == nullptr) {
    dataTransferErrState.setError(DataTransferError::FILE_DATA_NULLPTR);
    return false;
  }
  const uint32_t filePieceB64Size = strlen(fileData);
  if((filePieceB64Size == 0U) || (filePieceB64Size % 4U != 0U)) {
    dataTransferErrState.setError(DataTransferError::B64_FILE_DATA_SIZE_ERROR);
    return false;
  }
  const uint16_t filePieceSize = static_cast<uint16_t>(filePieceB64Size * 3U / 4U + 1U);
  if(filePieceSize > maxFilePieceLength) {
    dataTransferErrState.setError(DataTransferError::FILE_PIECE_SIZE_OVEFLOW);
    return false;
  }
  uint8_t decodedData[maxFilePieceLength];
  const uint32_t decodedPreSize = Base64::decodedLength(reinterpret_cast<const uint8_t*>(fileData), filePieceB64Size);
  if(decodedPreSize > filePieceSize || decodedPreSize == 0U) {
    Logger::get()->printf_P(PSTR("[FT] File piece size error!\r\n"));
    dataTransferErrState.setError(DataTransferError::FILE_PIECE_SIZE_ERROR);
    return false;
  }
  const uint32_t decodedPostSize = Base64::decodeBase64(reinterpret_cast<const uint8_t*>(fileData), decodedData, filePieceB64Size, filePieceSize);
  if(decodedPreSize != decodedPostSize) {
    Logger::get()->printf_P(PSTR("[FT] Decoded size check error!\r\n"));
    dataTransferErrState.setError(DataTransferError::B64_DECODED_SIZE_ERROR);
    return false;
  }
  // Without this check the unsigned subtraction below would wrap on an oversized last piece,
  // leaving the transfer stuck (a huge "remaining" count) until the timeout fires.
  if(decodedPostSize > remainingFileSizeLocal) {
    Logger::get()->printf_P(PSTR("[FT] Received more data than the declared file size!\r\n"));
    dataTransferErrState.setError(DataTransferError::RECEIVED_DATA_OVERRUN);
    transferState = TransferState::CLEANUP;
    return false;
  }
  if(isFwTransfer) {
    const uint32_t writtenBytes = Update.write(decodedData, decodedPostSize);
    if(writtenBytes != decodedPostSize) {
      Logger::get()->printf_P(PSTR("[FT] Firmware write failed!\r\n"));
      dataTransferErrState.setError(DataTransferError::FW_UPGRADE_WRITE_FAILED);
      transferState = TransferState::CLEANUP;
      return false;
    }
  } else {
    const uint32_t writtenBytes = receivedFile.write(decodedData, decodedPostSize);
    if(writtenBytes != decodedPostSize) {
      Logger::get()->printf_P(PSTR("[FT] Writing failed: %s\r\n"), FileName::getTempFileLocation());
      dataTransferErrState.setError(DataTransferError::TEMP_FILE_WRITING_ERROR);
      transferState = TransferState::CLEANUP;
      return false;
    }
  }
  nextFilePieceNumberLocal++;
  remainingFileSizeLocal -= decodedPostSize;
  transferTimeoutTimer = millis();
  if(remainingFileSizeLocal == 0U) {
    return finalizeTransfer();
  }
  return true;
}

bool DataTransfer::finalizeTransfer() {
  if(isFwTransfer) {
    const bool updateEndResult = Update.end();
    Logger::get()->printf_P(PSTR("[FT] Firmware update end -> %s\r\n"), Str::getStateStr(updateEndResult));
    if(!updateEndResult) {
      dataTransferErrState.setError(DataTransferError::FW_UPGRADE_END_FAILED);
      transferState = TransferState::CLEANUP;
      return false;
    }
    Logger::get()->printf_P(PSTR("[FT] Firmware received and verified: %s\r\n"), fileNameLocal);
    transferState = TransferState::CLEANUP;
    if(checkOkCallback != nullptr) {
      checkOkCallback(true);
    }
  } else {
    receivedFile.close();
    receivedFile = LittleFS.open(FPSTR(FileName::getTempFileLocation()), "r");
    if(!receivedFile) {
      Logger::get()->printf_P(PSTR("[FT] Opening file for read failed: %s\r\n"), FileName::getTempFileLocation());
      dataTransferErrState.setError(DataTransferError::TEMP_FILE_OPENING_ERROR);
      transferState = TransferState::CLEANUP;
      return false;
    }
    if(receivedFile.size() != fileSizeLocal) {
      Logger::get()->printf_P(PSTR("[FT] File size mismatch! %u != %" PRIu32 "\r\n"), receivedFile.size(), fileSizeLocal);
      dataTransferErrState.setError(DataTransferError::RECEIVED_FILE_SIZE_ERROR);
      transferState = TransferState::CLEANUP;
      return false;
    }
    md5.begin();
    transferState = TransferState::CHECK;
    transferTimeoutTimer = millis();
  }
  return true;
}

void DataTransfer::runValidityCheck() {
  const uint32_t actualTime = millis();
  // Only the states that wait on the sender: CLEANUP and IDLE would otherwise keep re-arming the
  // timeout, because nothing puts the timer forward again once it has fired.
  const bool transferInProgress = (transferState == TransferState::STORING) || (transferState == TransferState::CHECK);
  if(transferInProgress && Time::hasElapsed(actualTime, transferTimeoutTimer, transferTimeoutTime)) {
    Logger::get()->printf_P(PSTR("[FT] Transfer timed out: %s\r\n"), fileNameLocal);
    transferState = TransferState::CLEANUP;
  }
  switch(transferState) {
    case TransferState::IDLE: {
      transferTimeoutTimer = actualTime;
    } break;
    case TransferState::STORING: {
    } break;
    case TransferState::CHECK: {
      const uint32_t remainingBytes = receivedFile.available();
      if(remainingBytes > 0U) {
        uint8_t readBuffer[readBufferSize] = { 0U };
        const uint8_t readLength = (remainingBytes >= readBufferSize) ? readBufferSize : static_cast<uint8_t>(remainingBytes);
        if(receivedFile.read(readBuffer, readLength) != readLength) {
          Logger::get()->printf_P(PSTR("[FT] Short read while hashing %s\r\n"), FileName::getTempFileLocation());
          dataTransferErrState.setError(DataTransferError::TEMP_FILE_READING_ERROR);
          transferState = TransferState::CLEANUP;
          break;
        }
        md5.add(readBuffer, readLength);
      } else {
        transferState = TransferState::CLEANUP;
        md5.calculate();
        const bool fileMd5Ok = (strncasecmp(md5.toString().c_str(), fileMd5Local, sizeof(fileMd5Local)) == 0);
        if(!fileMd5Ok) {
          Logger::get()->printf_P(PSTR("[FT] File MD5 mismatch! %s != %s\r\n"), md5.toString().c_str(), fileMd5Local);
          dataTransferErrState.setError(DataTransferError::FILE_MD5_ERROR);
          break;
        }
        if(receivedFile) {
          receivedFile.close();
        }
        if(!LittleFS.rename(FPSTR(FileName::getTempFileLocation()), fileNameLocal)) {
          Logger::get()->printf_P(PSTR("[FT] Renaming failed: %s -> %s\r\n"), FileName::getTempFileLocation(), fileNameLocal);
          dataTransferErrState.setError(DataTransferError::TEMP_FILE_RENAMING_ERROR);
          break;
        }
        Logger::get()->printf_P(PSTR("[FT] File received: %s\r\n"), fileNameLocal);
        if(checkOkCallback != nullptr) {
          checkOkCallback(true);
        }
      }
    } break;
    case TransferState::CLEANUP: {
      cleanupTransfer();
    } break;
  }
}

void DataTransfer::cleanupTransfer() {
  // An image left half-written holds the Updater's sector buffer until the next begin().
  if(isFwTransfer && (remainingFileSizeLocal > 0U)) {
    abortFirmwareUpdate();
  }
  fileSizeLocal = 0U;
  memset(fileMd5Local, '\0', sizeof(fileMd5Local));
  nextFilePieceNumberLocal = invalidFilePieceNumber;
  remainingFileSizeLocal = 0U;
  isFwTransfer = false;
  if(receivedFile) {
    receivedFile.close();
  }
  // The temp file is left where it is; begin() truncates it before measuring the free space.
  transferState = TransferState::IDLE;
  if((checkOkCallback != nullptr) && (dataTransferErrState.getRawErrorState() > 0U)) {
    checkOkCallback(false);
  }
}

DataTransfer::DataTransferErrorType DataTransfer::getErrorCode() {
  const DataTransferErrorType errCode = dataTransferErrState.getRawErrorState();
  dataTransferErrState.clearAllErrors();
  return errCode;
}
