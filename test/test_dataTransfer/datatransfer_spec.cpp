#include "dataTransfer.hpp"
#include "Arduino.h"
#include "Esp.h"
#include "LittleFS.h"
#include "Update.h"
#include "MD5Builder.h"
#include "base64.hpp"
#include "BDDTest.h"
#include <string>
#include <cstring>

// DataTransferError bit positions (mirror of the private enum).
namespace Err {
  // clang-format off
  constexpr uint32_t FILE_SIZE_ZERO     = 1UL << 0U;
  constexpr uint32_t MD5_NULLPTR        = 1UL << 1U;
  constexpr uint32_t MD5_INVALID        = 1UL << 2U;
  constexpr uint32_t NAME_NULLPTR       = 1UL << 3U;
  constexpr uint32_t NAME_INVALID       = 1UL << 4U;
  constexpr uint32_t NAME_NOT_ALLOWED   = 1UL << 5U;
  constexpr uint32_t NOT_ENOUGH_STORAGE = 1UL << 6U;
  constexpr uint32_t BEGIN_NOT_CALLED   = 1UL << 7U;
  constexpr uint32_t WRONG_PIECE_NUMBER = 1UL << 8U;
  constexpr uint32_t DATA_NULLPTR       = 1UL << 10U;
  constexpr uint32_t B64_SIZE_ERROR     = 1UL << 11U;
  constexpr uint32_t PIECE_SIZE_ERROR   = 1UL << 13U;
  constexpr uint32_t B64_DECODED_ERROR  = 1UL << 14U;
  constexpr uint32_t TEMP_OPEN_ERROR    = 1UL << 15U;
  constexpr uint32_t TEMP_WRITE_ERROR   = 1UL << 16U;
  constexpr uint32_t RECEIVED_SIZE_ERR  = 1UL << 17U;
  constexpr uint32_t FILE_MD5_ERROR     = 1UL << 18U;
  constexpr uint32_t TEMP_READ_ERROR    = 1UL << 25U;
  constexpr uint32_t TEMP_RENAME_ERROR  = 1UL << 19U;
  constexpr uint32_t FW_BEGIN_FAILED    = 1UL << 20U;
  constexpr uint32_t FW_SET_MD5_FAILED  = 1UL << 21U;
  constexpr uint32_t FW_WRITE_FAILED    = 1UL << 22U;
  constexpr uint32_t FW_END_FAILED      = 1UL << 23U;
  constexpr uint32_t DATA_OVERRUN       = 1UL << 24U;
  constexpr uint32_t FILE_IN_USE        = 1UL << 26U;
  // clang-format on
}  // namespace Err

// clang-format off
static const char* kMd5        = "0123456789abcdef0123456789abcdef";  // 32 chars; for begin() validation
static const char* kMd5_abc    = "900150983cd24fb0d6963f7d28e17f72";  // MD5("abc")
static const char* kMd5_abcdef = "e80b5017098950fc58aad83c8c14978e";  // MD5("abcdef")
static const char* kMd5_empty  = "d41d8cd98f00b204e9800998ecf8427e";  // MD5("")
// clang-format on

// ---- checkOk callback capture ----
static int32_t g_cbCount;
static bool g_lastValid;
static void onCheckOk(bool valid) {
  g_lastValid = valid;
  ++g_cbCount;
}

// ---- fileInUse predicate capture ----
static bool g_inUseAnswer;
static std::string g_inUseAsked;
static bool onFileInUse(const char* fileName) {
  g_inUseAsked = (fileName != nullptr) ? fileName : "";
  return g_inUseAnswer;
}

static void resetEnv() {
  LittleFS.reset();
  Update.reset();
  g_cbCount = 0;
  g_lastValid = false;
  g_inUseAnswer = false;
  g_inUseAsked.clear();
}

static std::string b64(const std::string& raw) {
  uint8_t out[512] = { 0U };
  const uint32_t n = Base64::encodeBase64(reinterpret_cast<const uint8_t*>(raw.data()), out,
                                          static_cast<uint32_t>(raw.size()), sizeof(out));
  return std::string(reinterpret_cast<char*>(out), n);
}

static const char* fileName() { return FileName::getCanAlertFwLocation(); }   // "/canAlertFw.bin"
static const char* fwName() { return FileName::getOtaFwLocation(); }        // "espFirmware"
static const char* tempName() { return FileName::getTempFileLocation(); }     // "/temp.tmp"

// ---- begin() validation ----

bool test_begin_refuses_a_file_someone_is_still_reading() {
  IT("begin() refuses a file the predicate reports as still being read");
  resetEnv();
  g_inUseAnswer = true;
  DataTransfer dt(onCheckOk, onFileInUse);
  // The transfer ends by renaming a new file onto this name; the reader that still holds the old
  // one open would go on reading blocks the filesystem has freed by then.
  IS_FALSE(dt.begin(3U, kMd5_abc, fileName()));
  IS_EQUAL(dt.getErrorCode(), Err::FILE_IN_USE);
  IS_TRUE(g_inUseAsked == fileName());
  IS_FALSE(LittleFS.exists(tempName()));   // nothing was opened for writing
  END_IT
}

bool test_begin_proceeds_when_the_file_is_free() {
  IT("begin() proceeds when the predicate reports the file as free");
  resetEnv();
  g_inUseAnswer = false;
  DataTransfer dt(onCheckOk, onFileInUse);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_EQUAL(dt.getErrorCode(), 0U);
  IS_TRUE(g_inUseAsked == fileName());
  END_IT
}

bool test_a_rejected_name_is_never_asked_about() {
  IT("a name that is not allowed is rejected before the predicate is asked");
  resetEnv();
  g_inUseAnswer = true;
  DataTransfer dt(onCheckOk, onFileInUse);
  IS_FALSE(dt.begin(3U, kMd5_abc, "/etc/shadow"));
  IS_EQUAL(dt.getErrorCode(), Err::NAME_NOT_ALLOWED);
  IS_TRUE(g_inUseAsked.empty());
  END_IT
}

bool test_begin_rejects_zero_size() {
  IT("begin() rejects a zero file size");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(0U, kMd5, fileName()));
  IS_EQUAL(dt.getErrorCode(), Err::FILE_SIZE_ZERO);
  END_IT
}

bool test_begin_rejects_null_md5() {
  IT("begin() rejects a null MD5");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(10U, nullptr, fileName()));
  IS_EQUAL(dt.getErrorCode(), Err::MD5_NULLPTR);
  END_IT
}

bool test_begin_rejects_empty_md5() {
  IT("begin() rejects an empty MD5");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(10U, "", fileName()));
  IS_EQUAL(dt.getErrorCode(), Err::MD5_INVALID);
  END_IT
}

bool test_begin_rejects_null_name() {
  IT("begin() rejects a null file name");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(10U, kMd5, nullptr));
  IS_EQUAL(dt.getErrorCode(), Err::NAME_NULLPTR);
  END_IT
}

bool test_begin_rejects_empty_name() {
  IT("begin() rejects an empty file name");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(10U, kMd5, ""));
  IS_EQUAL(dt.getErrorCode(), Err::NAME_INVALID);
  END_IT
}

bool test_begin_rejects_disallowed_name() {
  IT("begin() rejects a file name not on the allow-list");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(10U, kMd5, "/etc/passwd"));
  IS_EQUAL(dt.getErrorCode(), Err::NAME_NOT_ALLOWED);
  END_IT
}

bool test_begin_rejects_insufficient_storage() {
  IT("begin() rejects a file larger than the free space");
  resetEnv();
  LittleFS.setCapacity(8U);                   // tiny FS
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(100U, kMd5, fileName())); // 100 > 8
  IS_EQUAL(dt.getErrorCode(), Err::NOT_ENOUGH_STORAGE);
  END_IT
}

bool test_begin_succeeds_for_valid_file() {
  IT("begin() succeeds for a valid file and exposes the name");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(10U, kMd5, fileName()));
  IS_EQUAL(dt.getErrorCode(), 0U);
  IS_TRUE(strcmp(dt.getFileName(), fileName()) == 0);
  END_IT
}

// ---- storeBase64() validation ----

bool test_store_before_begin_fails() {
  IT("storeBase64() fails when begin() was not called");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.storeBase64(0U, b64("data").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::BEGIN_NOT_CALLED);
  END_IT
}

bool test_store_wrong_piece_number_fails() {
  IT("storeBase64() rejects an out-of-sequence piece number");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(10U, kMd5, fileName()));
  IS_FALSE(dt.storeBase64(5U, b64("data").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::WRONG_PIECE_NUMBER);
  END_IT
}

bool test_store_null_data_fails() {
  IT("storeBase64() rejects null data");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(10U, kMd5, fileName()));
  IS_FALSE(dt.storeBase64(0U, nullptr));
  IS_EQUAL(dt.getErrorCode(), Err::DATA_NULLPTR);
  END_IT
}

bool test_store_unaligned_base64_fails() {
  IT("storeBase64() rejects base64 whose length is not a multiple of 4");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(10U, kMd5, fileName()));
  IS_FALSE(dt.storeBase64(0U, "abc"));        // length 3
  IS_EQUAL(dt.getErrorCode(), Err::B64_SIZE_ERROR);
  END_IT
}

bool test_store_oversized_piece_fails() {
  IT("storeBase64() rejects a piece whose decoded size exceeds the maximum");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(512U, kMd5, fileName()));
  // 132 raw bytes -> 176 base64 chars -> piece size 133 > 127 (maxFilePieceLength).
  const std::string oversized = b64(std::string(132U, 'x'));
  IS_FALSE(dt.storeBase64(0U, oversized.c_str()));
  IS_EQUAL(dt.getErrorCode(), 1UL << 12U);  // FILE_PIECE_SIZE_OVEFLOW
  END_IT
}

bool test_store_max_size_piece_succeeds() {
  IT("storeBase64() accepts a piece at the 126-byte raw size cap");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(512U, kMd5, fileName()));
  // 126 raw bytes -> 168 base64 chars (no padding) -> piece size 127 == maxFilePieceLength.
  const std::string maxPiece = b64(std::string(126U, 'x'));
  IS_TRUE(dt.storeBase64(0U, maxPiece.c_str()));
  IS_EQUAL(dt.getErrorCode(), 0U);
  END_IT
}

bool test_store_data_overrun_aborts() {
  IT("storeBase64() rejects a piece that exceeds the declared file size and aborts the transfer");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));          // 3 declared bytes
  IS_FALSE(dt.storeBase64(0U, b64("abcdef").c_str()));  // 6 decoded bytes > 3 remaining
  IS_EQUAL(dt.getErrorCode(), Err::DATA_OVERRUN);
  // The transfer is aborted: the next piece is rejected as if begin() was never called.
  dt.runValidityCheck();                                // CLEANUP -> IDLE
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::BEGIN_NOT_CALLED);
  END_IT
}

bool test_store_all_padding_piece_fails() {
  IT("storeBase64() rejects a piece that decodes to zero bytes (all-padding base64)");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(8U, kMd5, fileName()));
  IS_FALSE(dt.storeBase64(0U, "A==="));
  IS_EQUAL(dt.getErrorCode(), Err::PIECE_SIZE_ERROR);
  END_IT
}

bool test_store_invalid_base64_chars_fails() {
  IT("storeBase64() rejects a piece containing invalid base64 characters");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(8U, kMd5, fileName()));
  IS_FALSE(dt.storeBase64(0U, "!!!!"));
  IS_EQUAL(dt.getErrorCode(), Err::B64_DECODED_ERROR);
  END_IT
}

bool test_rebegin_replaces_open_transfer() {
  IT("begin() during an unfinished transfer closes the old file and starts cleanly");
  resetEnv();
  const std::string raw = "abc";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(6U, kMd5_abcdef, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));   // partial: temp file stays open
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64(raw).c_str()));     // new transfer completes
  dt.runValidityCheck();                             // read + hash
  dt.runValidityCheck();                             // compare + rename
  IS_TRUE(g_lastValid);
  IS_TRUE(LittleFS.fileContent(fileName()) == raw);
  END_IT
}

bool test_check_phase_timeout_aborts() {
  IT("a transfer stuck in the MD5-check phase is aborted by the transfer timeout");
  resetEnv();
  setFakeMillis(0U);
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));   // completes -> CHECK state
  setFakeMillis(16U * 60U * 1000U);                  // > 15 min transfer timeout
  dt.runValidityCheck();                             // timeout -> CLEANUP -> IDLE
  IS_FALSE(LittleFS.exists(fileName()));             // never verified, never renamed
  IS_FALSE(dt.storeBase64(1U, b64("def").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::BEGIN_NOT_CALLED);
  clearFakeMillis();
  END_IT
}

bool test_an_arriving_piece_pushes_the_deadline_out() {
  IT("a transfer whose pieces keep arriving is not cut off by the transfer timeout");
  resetEnv();
  setFakeMillis(0U);
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(6U, kMd5_abcdef, fileName()));
  setFakeMillis(14U * 60U * 1000U);                 // inside the window begin() opened
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  setFakeMillis(27U * 60U * 1000U);                 // 27 min since begin(), 13 min since that piece
  dt.runValidityCheck();
  IS_TRUE(dt.storeBase64(1U, b64("def").c_str()));  // still open
  clearFakeMillis();
  END_IT
}

bool test_transfer_timeout_aborts() {
  IT("an idle transfer is aborted after the transfer timeout elapses");
  resetEnv();
  setFakeMillis(0U);
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));     // STORING, timer = 0
  setFakeMillis(16U * 60U * 1000U);                // > 15 min transfer timeout
  dt.runValidityCheck();                           // timeout -> CLEANUP -> IDLE
  // Transfer is gone: a piece is now rejected as if begin() was never called.
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), 1UL << 7U);          // BEGIN_NOT_CALLED
  clearFakeMillis();
  END_IT
}

bool test_a_timeout_is_carried_out_once() {
  IT("a transfer given up on the timeout is torn down once, not on every pass after it");
  resetEnv();
  setFakeMillis(0U);
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  setFakeMillis(16U * 60U * 1000U);                 // > 15 min transfer timeout
  dt.runValidityCheck();                            // timeout -> CLEANUP -> IDLE
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str())); // leaves BEGIN_NOT_CALLED pending
  g_cbCount = 0;
  // Kept running well past the window, so a timer the idle pass failed to put forward would show
  // up as a tear-down on every one of these.
  for(uint8_t i = 0U; i < 50U; ++i) {
    setFakeMillis((17U + i) * 60U * 1000U);
    dt.runValidityCheck();
  }
  IS_EQUAL(g_cbCount, 0);                           // an idle transfer has nothing left to clean up
  clearFakeMillis();
  END_IT
}

// ---- happy path (file transfer) ----

bool test_full_file_transfer_succeeds() {
  IT("a full file transfer writes, verifies the real MD5 and renames the temp file into place");
  resetEnv();
  const std::string raw = "abc";                    // MD5 verified against the real digest
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64(raw).c_str()));    // completes -> CHECK state
  dt.runValidityCheck();                            // read + hash
  dt.runValidityCheck();                            // compare + rename
  IS_EQUAL(g_cbCount, 1);
  IS_TRUE(g_lastValid);
  IS_TRUE(LittleFS.exists(fileName()));
  IS_TRUE(LittleFS.fileContent(fileName()) == raw);
  IS_FALSE(LittleFS.exists(tempName()));            // temp renamed away
  END_IT
}

bool test_multi_piece_transfer_succeeds() {
  IT("a transfer split across two pieces reassembles the file in order");
  resetEnv();
  const std::string part0 = "abc";                  // 3 bytes -> 4 b64 chars
  const std::string part1 = "def";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(6U, kMd5_abcdef, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64(part0).c_str()));
  IS_TRUE(dt.storeBase64(1U, b64(part1).c_str()));  // completes
  dt.runValidityCheck();
  dt.runValidityCheck();
  IS_TRUE(g_lastValid);
  IS_TRUE(LittleFS.fileContent(fileName()) == "abcdef");
  END_IT
}

bool test_md5_mismatch_fails_and_keeps_no_file() {
  IT("an MD5 mismatch reports FILE_MD5_ERROR and does not publish the file");
  resetEnv();
  const std::string raw = "abc";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5, fileName()));  // kMd5 != MD5("abc")
  IS_TRUE(dt.storeBase64(0U, b64(raw).c_str()));
  dt.runValidityCheck();                            // read + hash
  dt.runValidityCheck();                            // compare -> mismatch -> CLEANUP
  dt.runValidityCheck();                            // CLEANUP -> callback(false)
  IS_EQUAL(dt.getErrorCode(), Err::FILE_MD5_ERROR);
  IS_TRUE(g_lastValid == false);
  IS_TRUE(g_cbCount >= 1);
  IS_FALSE(LittleFS.exists(fileName()));
  END_IT
}

bool test_aborted_transfer_does_not_block_the_next_one() {
  IT("the space an aborted transfer used is reclaimed, so the next one still fits");
  resetEnv();
  setFakeMillis(0U);
  LittleFS.setCapacity(20U);                        // room for one 12-byte file, not two
  const std::string raw = "abcdefghijkl";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64(raw).c_str()));
  IS_TRUE(LittleFS.exists(tempName()));

  setFakeMillis(15U * 60U * 1000U + 1U);            // transfer timeout -> CLEANUP in the same call
  dt.runValidityCheck();
  IS_TRUE(LittleFS.exists(tempName()));             // deliberately left; begin() truncates it

  // Reclaiming that space is what lets an identical transfer start again.
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5, fileName()));
  clearFakeMillis();
  END_IT
}

// ---- firmware (Update) path ----

bool test_firmware_transfer_succeeds() {
  IT("a firmware transfer streams to Update, which verifies size and MD5 on the last piece");
  resetEnv();
  const std::string raw = "abc";                    // Update.end() checks the real MD5 against setMD5()
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5_abc, fwName()));
  IS_TRUE(dt.storeBase64(0U, b64(raw).c_str()));    // completes via Update.end()
  IS_EQUAL(g_cbCount, 1);
  IS_TRUE(g_lastValid);
  IS_EQUAL(Update.written(), raw.size());
  END_IT
}

bool test_a_temp_file_left_by_a_reset_does_not_block_the_next_transfer() {
  IT("a temp file a reset left behind is reclaimed, not counted against the next transfer");
  resetEnv();
  setFakeMillis(0U);
  LittleFS.setCapacity(20U);
  LittleFS.setFile(tempName(), std::string(12U, 'x'));   // what a reset interrupted, with no cleanup to follow
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(12U, kMd5, fileName()));              // only fits once those 12 bytes are back
  END_IT
}

bool test_firmware_transfer_can_be_restarted() {
  IT("a firmware transfer abandoned half-way can be started again");
  resetEnv();
  setFakeMillis(0U);
  const std::string raw = "abcdef";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5_abcdef, fwName()));
  IS_TRUE(dt.storeBase64(0U, b64(std::string("abc")).c_str()));   // half the image, then the sender gives up
  IS_TRUE(Update.isOpen());
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5_abcdef, fwName()));
  IS_TRUE(dt.storeBase64(0U, b64(raw).c_str()));                  // the retry completes
  IS_TRUE(g_lastValid);
  END_IT
}

bool test_cleanup_releases_an_unfinished_firmware_image() {
  IT("an abandoned firmware image is released by the cleanup, not left open until the next transfer");
  resetEnv();
  setFakeMillis(0U);
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(6U, kMd5_abcdef, fwName()));
  IS_TRUE(dt.storeBase64(0U, b64(std::string("abc")).c_str()));
  IS_TRUE(Update.isOpen());
  setFakeMillis(16U * 60U * 1000U);                               // > 15 min transfer timeout
  dt.runValidityCheck();                                          // timeout -> CLEANUP -> IDLE
  IS_FALSE(Update.isOpen());
  END_IT
}

bool test_an_abandoned_firmware_image_is_released_by_a_file_transfer() {
  IT("an abandoned firmware image is released when the next transfer is an ordinary file");
  resetEnv();
  setFakeMillis(0U);
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(6U, kMd5_abcdef, fwName()));
  IS_TRUE(dt.storeBase64(0U, b64(std::string("abc")).c_str()));   // half the image, then the sender moves on
  IS_TRUE(Update.isOpen());
  // begin() is the last moment the open image can still be seen: the cleanup that would release
  // it decides on isFwTransfer, and a file transfer clears that flag.
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_FALSE(Update.isOpen());
  END_IT
}

bool test_firmware_begin_failure() {
  IT("begin() reports FW_UPGRADE_BEGIN_FAILED when Update.begin fails");
  resetEnv();
  Update.setBeginResult(false);
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(16U, kMd5, fwName()));
  IS_EQUAL(dt.getErrorCode(), Err::FW_BEGIN_FAILED);
  END_IT
}

bool test_firmware_write_failure() {
  IT("storeBase64() reports FW_UPGRADE_WRITE_FAILED when Update.write fails");
  resetEnv();
  Update.setWriteSucceeds(false);
  const std::string raw = "FIRMWAREBLOB";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5, fwName()));
  IS_FALSE(dt.storeBase64(0U, b64(raw).c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::FW_WRITE_FAILED);
  END_IT
}

bool test_firmware_end_failure() {
  IT("a firmware transfer reports FW_UPGRADE_END_FAILED when Update.end fails");
  resetEnv();
  Update.setEndResult(false);
  const std::string raw = "FIRMWAREBLOB";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5, fwName()));
  IS_FALSE(dt.storeBase64(0U, b64(raw).c_str()));   // completes -> end() fails
  IS_EQUAL(dt.getErrorCode(), Err::FW_END_FAILED);
  END_IT
}

bool test_firmware_md5_mismatch_rejected() {
  IT("firmware whose bytes do not match setMD5() is rejected by Update.end()");
  resetEnv();
  const std::string raw = "abc";
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(static_cast<uint32_t>(raw.size()), kMd5, fwName()));  // kMd5 != MD5("abc")
  IS_FALSE(dt.storeBase64(0U, b64(raw).c_str()));  // completes -> Update.end() MD5 check fails
  IS_EQUAL(dt.getErrorCode(), Err::FW_END_FAILED);
  END_IT
}

// ---- file-system failure modes ----

bool test_temp_open_failure() {
  IT("begin() reports TEMP_FILE_OPENING_ERROR when the temp file cannot be opened");
  resetEnv();
  LittleFS.setFailWriteOpen(true);
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(3U, kMd5_abc, fileName()));
  IS_EQUAL(dt.getErrorCode(), Err::TEMP_OPEN_ERROR);
  END_IT
}

bool test_temp_read_failure() {
  IT("a temp file that reads short reports it, instead of blaming the MD5");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  LittleFS.setFailRead(true);
  dt.runValidityCheck();                            // the hashing pass hits the failing read
  IS_EQUAL(dt.getErrorCode(), Err::TEMP_READ_ERROR);
  LittleFS.setFailRead(false);
  IS_FALSE(LittleFS.exists(fileName()));            // nothing was published
  END_IT
}

bool test_temp_write_failure() {
  IT("storeBase64() reports TEMP_FILE_WRITING_ERROR on a short write");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  LittleFS.setFailWrite(true);
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::TEMP_WRITE_ERROR);
  END_IT
}

bool test_temp_write_failure_ends_the_transfer() {
  IT("a short write ends the transfer, as the firmware path already did");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  LittleFS.setFailWrite(true);
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  LittleFS.setFailWrite(false);
  dt.runValidityCheck();                            // CLEANUP runs here
  // Left in STORING the transfer would sit on the open temp file for the whole 15 minute
  // timeout, and accept further pieces meanwhile.
  IS_EQUAL(g_cbCount, 1);                           // cleanup reported the failure to the owner
  IS_FALSE(g_lastValid);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));      // back to IDLE: a fresh transfer starts
  END_IT
}

bool test_rename_failure() {
  IT("a verified file that cannot be renamed reports TEMP_FILE_RENAMING_ERROR");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));  // -> CHECK
  LittleFS.setFailRename(true);
  dt.runValidityCheck();                            // read + hash
  dt.runValidityCheck();                            // MD5 ok -> rename fails
  IS_EQUAL(dt.getErrorCode(), Err::TEMP_RENAME_ERROR);
  IS_FALSE(LittleFS.exists(fileName()));
  END_IT
}

bool test_fw_set_md5_failure() {
  IT("begin() reports FW_UPGRADE_SET_MD5_FAILED when Update.setMD5 fails");
  resetEnv();
  Update.setSetMd5Result(false);
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(16U, kMd5, fwName()));
  IS_EQUAL(dt.getErrorCode(), Err::FW_SET_MD5_FAILED);
  END_IT
}

bool test_failed_firmware_begin_leaves_no_firmware_transfer_behind() {
  IT("a firmware transfer that cannot begin does not stay marked as one");
  resetEnv();
  Update.setBeginResult(false);
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(16U, kMd5, fwName()));
  IS_FALSE(dt.isFirmwareTransfer());
  END_IT
}

bool test_failed_firmware_md5_leaves_no_firmware_transfer_behind() {
  IT("a firmware transfer whose MD5 cannot be set does not stay marked as one");
  resetEnv();
  Update.setSetMd5Result(false);
  DataTransfer dt(onCheckOk);
  IS_FALSE(dt.begin(16U, kMd5, fwName()));
  IS_FALSE(dt.isFirmwareTransfer());
  END_IT
}

// ---- MD5 shim self-check ----

bool test_md5_builder_matches_known_vectors() {
  IT("the MD5 shim reproduces RFC 1321 test vectors");
  MD5Builder empty;
  empty.begin();
  empty.calculate();
  IS_TRUE(empty.toString() == std::string(kMd5_empty));
  MD5Builder abc;
  abc.begin();
  abc.add(reinterpret_cast<const uint8_t*>("abc"), 3U);
  abc.calculate();
  IS_TRUE(abc.toString() == std::string(kMd5_abc));
  END_IT
}

bool test_no_piece_is_taken_once_everything_arrived() {
  IT("storeBase64() takes no piece while the finished file is being checked");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_FALSE(dt.storeBase64(1U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::BEGIN_NOT_CALLED);
  END_IT
}

bool test_store_rejects_an_empty_piece() {
  IT("storeBase64() rejects an empty piece as one of the wrong length");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_FALSE(dt.storeBase64(0U, ""));
  IS_EQUAL(dt.getErrorCode(), Err::B64_SIZE_ERROR);
  END_IT
}

bool test_a_file_that_cannot_be_read_back_is_not_published() {
  IT("a finished file that is gone or came out shorter is reported and not published");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  LittleFS.setLoseOnClose(File::Loss::File);
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::TEMP_OPEN_ERROR);
  dt.runValidityCheck();
  IS_FALSE(LittleFS.exists(fileName()));

  LittleFS.setLoseOnClose(File::Loss::LastByte);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::RECEIVED_SIZE_ERR);
  dt.runValidityCheck();
  IS_FALSE(LittleFS.exists(fileName()));
  IS_EQUAL(g_cbCount, 0);
  END_IT
}

bool test_a_failure_is_told_once_and_only_when_there_was_one() {
  IT("the callback hears of a failed transfer, and only of a success after a good one");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  for(uint8_t i = 0U; i < 5U; i++) { dt.runValidityCheck(); }
  IS_EQUAL(g_cbCount, 1);
  IS_TRUE(g_lastValid);

  IS_TRUE(dt.begin(3U, kMd5_abcdef, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  for(uint8_t i = 0U; i < 5U; i++) { dt.runValidityCheck(); }
  IS_EQUAL(g_cbCount, 2);
  IS_FALSE(g_lastValid);

  // Without a callback the same two endings pass quietly.
  DataTransfer quiet(nullptr);
  IS_TRUE(quiet.begin(3U, kMd5_abcdef, fileName()));
  IS_TRUE(quiet.storeBase64(0U, b64("abc").c_str()));
  for(uint8_t i = 0U; i < 5U; i++) { quiet.runValidityCheck(); }
  IS_EQUAL(quiet.getErrorCode(), Err::FILE_MD5_ERROR);
  END_IT
}

bool test_a_refused_begin_ends_the_transfer_it_took_over() {
  IT("a begin that fails after taking over leaves nothing of the earlier transfer running");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  dt.runValidityCheck();                                          // read + hash
  LittleFS.setFailWriteOpen(true);
  IS_FALSE(dt.begin(3U, kMd5_abc, fileName()));
  LittleFS.setFailWriteOpen(false);
  IS_EQUAL(dt.getErrorCode(), Err::TEMP_OPEN_ERROR);
  for(uint8_t i = 0U; i < 5U; i++) { dt.runValidityCheck(); }
  IS_FALSE(LittleFS.exists(fileName()));
  IS_EQUAL(g_cbCount, 0);

  IS_TRUE(dt.begin(6U, kMd5_abcdef, fileName()));
  LittleFS.setFailWriteOpen(true);
  IS_FALSE(dt.begin(6U, kMd5_abcdef, fileName()));
  LittleFS.setFailWriteOpen(false);
  (void)dt.getErrorCode();
  IS_FALSE(dt.storeBase64(0U, b64("abc").c_str()));
  IS_EQUAL(dt.getErrorCode(), Err::BEGIN_NOT_CALLED);
  END_IT
}

bool test_a_new_begin_does_not_inherit_an_error() {
  IT("a begin that succeeds does not carry the error of the transfer before it");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(3U, kMd5_abcdef, fileName()));
  IS_TRUE(dt.storeBase64(0U, b64("abc").c_str()));
  dt.runValidityCheck();                                          // read + hash
  dt.runValidityCheck();                                          // MD5 mismatch, not reported yet
  IS_TRUE(dt.begin(3U, kMd5_abc, fileName()));
  IS_EQUAL(dt.getErrorCode(), 0U);
  END_IT
}

bool test_the_cleanup_of_a_file_leaves_an_open_image_alone() {
  IT("a file given up on does not release an image something else has open");
  resetEnv();
  DataTransfer dt(onCheckOk);
  IS_TRUE(dt.begin(6U, kMd5_abcdef, fileName()));
  IS_TRUE(Update.begin(100U));
  IS_FALSE(dt.storeBase64(0U, b64("abcdefg").c_str()));     // more than was announced: given up on
  dt.runValidityCheck();
  IS_TRUE(Update.isOpen());
  Update.reset();
  END_IT
}

bool test_firmware_that_does_not_fit_is_refused_before_the_updater() {
  IT("firmware larger than the space for it is refused without asking the Updater");
  resetEnv();
  DataTransfer dt(onCheckOk);
  const uint32_t space = ESP.getFreeSketchSpace();
  for(const uint32_t size : { space + 1U, UINT32_MAX - 4095U, UINT32_MAX - 4094U, UINT32_MAX }) {
    IS_FALSE(dt.begin(size, kMd5, fwName()));
    IS_EQUAL(dt.getErrorCode(), Err::NOT_ENOUGH_STORAGE);
    IS_FALSE(Update.isOpen());
    IS_FALSE(dt.isFirmwareTransfer());
  }
  IS_TRUE(dt.begin(space, kMd5, fwName()));
  END_IT
}

int main() {
  SUITE("DataTransfer");
  test_md5_builder_matches_known_vectors();
  test_begin_refuses_a_file_someone_is_still_reading();
  test_begin_proceeds_when_the_file_is_free();
  test_a_rejected_name_is_never_asked_about();
  test_begin_rejects_zero_size();
  test_begin_rejects_null_md5();
  test_begin_rejects_empty_md5();
  test_begin_rejects_null_name();
  test_begin_rejects_empty_name();
  test_begin_rejects_disallowed_name();
  test_begin_rejects_insufficient_storage();
  test_begin_succeeds_for_valid_file();
  test_store_before_begin_fails();
  test_store_wrong_piece_number_fails();
  test_store_null_data_fails();
  test_store_unaligned_base64_fails();
  test_store_oversized_piece_fails();
  test_store_max_size_piece_succeeds();
  test_store_data_overrun_aborts();
  test_store_all_padding_piece_fails();
  test_store_invalid_base64_chars_fails();
  test_rebegin_replaces_open_transfer();
  test_check_phase_timeout_aborts();
  test_an_arriving_piece_pushes_the_deadline_out();
  test_transfer_timeout_aborts();
  test_a_timeout_is_carried_out_once();
  test_full_file_transfer_succeeds();
  test_multi_piece_transfer_succeeds();
  test_md5_mismatch_fails_and_keeps_no_file();
  test_aborted_transfer_does_not_block_the_next_one();
  test_firmware_transfer_succeeds();
  test_a_temp_file_left_by_a_reset_does_not_block_the_next_transfer();
  test_firmware_transfer_can_be_restarted();
  test_cleanup_releases_an_unfinished_firmware_image();
  test_an_abandoned_firmware_image_is_released_by_a_file_transfer();
  test_firmware_begin_failure();
  test_firmware_write_failure();
  test_firmware_end_failure();
  test_firmware_md5_mismatch_rejected();
  test_temp_open_failure();
  test_temp_read_failure();
  test_temp_write_failure();
  test_temp_write_failure_ends_the_transfer();
  test_rename_failure();
  test_fw_set_md5_failure();
  test_failed_firmware_begin_leaves_no_firmware_transfer_behind();
  test_failed_firmware_md5_leaves_no_firmware_transfer_behind();
  test_no_piece_is_taken_once_everything_arrived();
  test_store_rejects_an_empty_piece();
  test_a_file_that_cannot_be_read_back_is_not_published();
  test_a_failure_is_told_once_and_only_when_there_was_one();
  test_a_refused_begin_ends_the_transfer_it_took_over();
  test_a_new_begin_does_not_inherit_an_error();
  test_the_cleanup_of_a_file_leaves_an_open_image_alone();
  test_firmware_that_does_not_fit_is_refused_before_the_updater();
  FINISH
}
