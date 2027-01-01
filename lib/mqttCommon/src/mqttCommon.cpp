#include "mqttCommon.hpp"
#include <ArduinoJson.h>                                            /// Handle JSON files.
#include "resetHandler.hpp"                                         /// Handles MCU reset from the program.
#include "common.hpp"                                               /// Common definitions and functions.
#include <inttypes.h>                                               /// PRIu32: uint32_t is not unsigned int on every core.

MqttCommon::MqttCommon(Connectivity& connectivity, const char* subtopic) :
  MqttBase(connectivity, subtopic),
  dataTransfer(fileValidCb, OtaRegistry::isFileInUse) {}

bool MqttCommon::init() {
  return true;
}

bool MqttCommon::publishDiscovery() {
  using HA = Connectivity::HADiscovery;
  const HA::EntityConfig config = HA::EntityConfig::button(PSTR("Reboot"), cmdReboot, HA::DeviceClass::restart);
  return doPublishEntityDiscovery(config);
}

bool MqttCommon::run() {
  // The result is dealt with in the pass that finds it: a message arriving in between could begin
  // the next transfer, and the file name and the error code are that one's from then on.
  dataTransfer.runValidityCheck();
  if(isFileCheckDone) {
    isFileCheckDone = false;
    const uint32_t errCode = dataTransfer.getErrorCode();
    sendResult(isFileValid, errCode);
    if(!isFileValid) {
      Logger::get()->printf_P(PSTR("[COMMON] Stored file is not valid!\r\n  Code: %" PRIu32 "\r\n"), errCode);
    } else {
      if(isRestartRequired) {
        reboot();
      } else {
        OtaRegistry::queueForFile(dataTransfer.getFileName());
      }
    }
  }
  return true;
}

void MqttCommon::fileValidCb(bool isValid) {
  isFileCheckDone = true;
  isFileValid = isValid;
}

bool MqttCommon::sendResult(bool result, uint32_t errCode) {
  const bool sendingResult = MqttBase::sendResponse((result ? MqttBase::Response::ACK : MqttBase::Response::NACK), 0U, errCode);
  if(!sendingResult) {
    Logger::get()->printf_P(PSTR("[COMMON] Failed to send response '%hu'\r\n"), static_cast<uint8_t>(result));
  }
  return sendingResult;
}

void MqttCommon::messageArrivedCallback(JsonVariant payloadJson) {
  JsonVariant binIdJsonVar = payloadJson[F("binId")];
  JsonVariant fileNameJsonVar = payloadJson[F("name")];
  JsonVariant fileSizeJsonVar = payloadJson[F("fileSize")];
  JsonVariant fileMd5JsonVar = payloadJson[F("md5")];
  JsonVariant filePieceJsonVar = payloadJson[F("piece")];
  JsonVariant fileDataJsonVar = payloadJson[F("data")];
  JsonVariant cmdJsonVar = payloadJson[F("cmd")];

  // Check for a command message first, before any file transfer fields.
  if(cmdJsonVar.is<const char*>()) {
    dispatchCommand(cmdJsonVar.as<const char*>());
    return;
  }

  const bool binIdPresented = binIdJsonVar.is<const char*>();
  const bool fileNamePresented = fileNameJsonVar.is<const char*>();
  const bool fileSizePresented = fileSizeJsonVar.is<uint32_t>();
  const bool fileMd5Presented = fileMd5JsonVar.is<const char*>();
  const bool filePiecePresented = filePieceJsonVar.is<uint32_t>();
  const bool fileDataPresented = fileDataJsonVar.is<const char*>();

  if(fileNamePresented && fileSizePresented && fileMd5Presented) {
    const uint32_t fileSize = fileSizeJsonVar.as<uint32_t>();
    const char* fileMd5 = fileMd5JsonVar.as<const char*>();
    const char* fileName = fileNameJsonVar.as<const char*>();
    // A message replacing the running firmware has to say which build it carries. The check is
    // tied to the name being written rather than to the presence of the field, so a sender cannot
    // opt out of it by leaving the field off.
    if(FileName::isOwnFirmwareFileName(fileName) && !binIdPresented) {
      Logger::get()->printf_P(PSTR("[COMMON] FW file ID is missing, expected: '%s'\r\n"), Build::getPioEnv());
      sendResult(false);
      return;
    }
    if(binIdPresented) {
      const char* binId = binIdJsonVar.as<const char*>();
      // The terminator is part of the comparison: without it every id that merely starts with this
      // environment's name would pass, and getPioEnv() is a plain RAM string, not a PROGMEM one.
      if(strncmp(binId, Build::getPioEnv(), Build::getPioEnvLength() + 1U) != 0) {
        Logger::get()->printf_P(PSTR("[COMMON] Wrong FW file ID: '%s' expected: '%s'\r\n"), binId, Build::getPioEnv());
        sendResult(false);
        return;
      }
    }
    const bool transferBeginResult = dataTransfer.begin(fileSize, fileMd5, fileName);
    // What the device reboots into is decided by what is being written, which the transfer
    // works out from the file name; binId only says whether this image belongs to this device.
    if(transferBeginResult) {
      isRestartRequired = dataTransfer.isFirmwareTransfer();
    }
    const uint32_t beginErrCode = dataTransfer.getErrorCode();
    sendResult(transferBeginResult, beginErrCode);
    if(!transferBeginResult) {
      Logger::get()->printf_P(PSTR("[COMMON] Can't begin file transfer: %s\r\n  Code: %" PRIu32 "\r\n"), fileName, beginErrCode);
    }
  } else if(filePiecePresented && fileDataPresented) {
    const uint32_t filePieceNumber = filePieceJsonVar.as<uint32_t>();
    const char* filePieceB64 = fileDataJsonVar.as<const char*>();
    const bool storingResult = dataTransfer.storeBase64(filePieceNumber, filePieceB64);
    const uint32_t storingErrCode = dataTransfer.getErrorCode();
    sendResult(storingResult, storingErrCode);
    if(!storingResult) {
      Logger::get()->printf_P(PSTR("[COMMON] File storing failed!\r\n  Code: %" PRIu32 "\r\n"), storingErrCode);
    }
  } else {
    Logger::get()->printf_P(PSTR("[COMMON] Unknown JSON file!\r\n"));
  }
}

void MqttCommon::reboot() {
  shutdownMqtt();
  ResetHandler::restartMCU();
}

// Lookup table mapping command strings to their handler functions.
const MqttCommon::CmdEntry MqttCommon::cmdTable[] = {
  { cmdReboot, &MqttCommon::handleReboot },
};

void MqttCommon::dispatchCommand(const char* cmd) {
  for(const CmdEntry& entry : cmdTable) {
    // cppcheck-suppress useStlAlgorithm
    if(strncmp_P(cmd, entry.name, maxCmdLength) == 0) {
      (this->*entry.handler)();
      return;
    }
  }
  Logger::get()->printf_P(PSTR("[COMMON] Unknown cmd: '%s'\r\n"), cmd);
  sendResult(false);
}

void MqttCommon::handleReboot() {
  Logger::get()->printf_P(PSTR("[COMMON] Reboot command received.\r\n"));
  sendResult(true);
  reboot();
}
