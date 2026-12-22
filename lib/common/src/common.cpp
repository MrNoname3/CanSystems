#include "common.hpp"
#ifdef __AVR_ATmega328P__
#include <avr/boot.h>                                               /// Reading fuses.
#include "resetHandler.hpp"                                         /// Reset reason captured during startup.
#elif defined(ESP8266) || defined(ESP32)
#include "resetHandler.hpp"                                         /// Handles MCU reset from the program.
#include <inttypes.h>                                               /// PRIu32/PRIx32: uint32_t is not unsigned int on every core.
#include <time.h>                                                  /// UTC time retrieval/formatting (NTP-backed clock).
#elif defined(NATIVE_TEST)
#include <inttypes.h>                                               /// PRId32 for the UTC offset.
#include <stdlib.h>                                                 /// abs() for the UTC offset.
#include <time.h>                                                   /// The host's clock, for the time strings' tests.
#endif

#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
namespace {
  /// @brief Returns the current time as a validated UTC `tm`, or nullptr if the clock is unset.
  const tm* utcNow() {
    const time_t currentTime = time(nullptr);
    if(currentTime == -1) { return nullptr; }           // Clock not set yet (NTP not synced).
    return gmtime(&currentTime);                        // Always UTC, independent of any TZ setting.
  }

  /// @brief Returns the current time as a validated local `tm`, or nullptr if the clock is unset.
  const tm* localNow() {
    const time_t currentTime = time(nullptr);
    if(currentTime == -1) { return nullptr; }           // Clock not set yet (NTP not synced).
    return localtime(&currentTime);                     // Applies the POSIX TZ rule set at NTP sync (DST automatic).
  }
}  // namespace

// The time strings are printed field by field rather than with strftime(), which would link newlib's
// strftime and its locale tables for three fixed formats.
bool Time::getIsoUtcString(char* buf, size_t bufSize) {
  const tm* utc = utcNow();
  if(utc == nullptr) { return false; }
  const int32_t formattedSize = snprintf_P(buf, bufSize, PSTR("%04d-%02d-%02dT%02d:%02d:%02dZ"), utc->tm_year + 1900, utc->tm_mon + 1,
                                           utc->tm_mday, utc->tm_hour, utc->tm_min, utc->tm_sec);
  return (formattedSize > 0 && static_cast<size_t>(formattedSize) < bufSize);
}

bool Time::getUtcFileStamp(char* buf, size_t bufSize) {
  const tm* utc = utcNow();
  if(utc == nullptr) { return false; }
  const int32_t formattedSize = snprintf_P(buf, bufSize, PSTR("%04d%02d%02d_%02d%02d%02dZ"), utc->tm_year + 1900, utc->tm_mon + 1,
                                           utc->tm_mday, utc->tm_hour, utc->tm_min, utc->tm_sec);
  return (formattedSize > 0 && static_cast<size_t>(formattedSize) < bufSize);
}

bool Time::getLocalString(char* buf, size_t bufSize) {
  const time_t currentTime = time(nullptr);
  if(currentTime == -1) { return false; }             // Clock not set yet (NTP not synced).
  const tm* localPtr = localtime(&currentTime);
  if(localPtr == nullptr) { return false; }
  const tm local = *localPtr;                         // gmtime() below reuses the same static tm.
  const tm* utc = gmtime(&currentTime);
  if(utc == nullptr) { return false; }
  // The UTC offset from the two calendars of one instant, which lie less than a day apart.
  int32_t dayDiff = local.tm_yday - utc->tm_yday;
  if(local.tm_year != utc->tm_year) { dayDiff = (local.tm_year > utc->tm_year) ? 1 : -1; }   // Across New Year.
  const int32_t offsetMin = (dayDiff * 1440) + ((local.tm_hour - utc->tm_hour) * 60) + (local.tm_min - utc->tm_min);
  const int32_t magnitude = abs(offsetMin);
  const int32_t formattedSize = snprintf_P(buf, bufSize, PSTR("%04d-%02d-%02dT%02d:%02d:%02d%c%02" PRId32 "%02" PRId32), local.tm_year + 1900,
                                           local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec,
                                           (offsetMin < 0) ? '-' : '+', magnitude / 60, magnitude % 60);
  return (formattedSize > 0 && static_cast<size_t>(formattedSize) < bufSize);
}

bool Time::getLocalTm(tm& out) {
  const tm* local = localNow();
  if(local == nullptr) { return false; }
  out = *local;
  return true;
}
#endif

// Single implementation shared by the ESP and native-test builds: strcmp_P collapses to strcmp
// off-target (see the pgmspace shim), so there is only one copy to keep in sync with the list.
#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
bool FileName::isValidFileName(const char* fileName) {
  static constexpr const char* const allowedLocations[] = {
    otaFwLocation,
    mqttServerCertLocation,
    mqttServerCredLocation,
    canAlertFwLocation,
    tubeConfigLocation,
  };
  // The fixed allow-list is clearer as a raw loop; any_of would not shrink it. (strcmp_P keeps
  // clang-tidy quiet on ESP, but the host build sees plain strcmp, hence the explicit suppressions.)
  // cppcheck-suppress useStlAlgorithm
  for(const char* const location : allowedLocations) {  // NOLINT(readability-use-anyofallof)
    // cppcheck-suppress useStlAlgorithm
    if(strcmp_P(fileName, location) == 0) { return true; }
  }
  return false;
}

bool FileName::isOwnFirmwareFileName(const char* fileName) {
  return strcmp_P(fileName, otaFwLocation) == 0;
}
#endif

void Build::printBuildInfo() {
#ifdef __AVR_ATmega328P__
  // This print is also what puts the environment name into the image: nothing else on this part
  // reads it, so without a reference the string is not linked in at all. ota/otaUpdate.py reads it
  // back out of the .bin to refuse sending one node's firmware to the other, which is the only
  // identity check the CAN update path has - the device end only sees a checksum.
  Logger::get()->print(F("Env: "));
  Logger::get()->println(getPioEnvFlash());
  Logger::get()->print(F("CPP: "));
  Logger::get()->println(getCppVersion());
  Logger::get()->print(F("FW: "));
  Logger::get()->println(getFwVersion());
  Logger::get()->print(F("GIT: "));
  // print(uint32_t, HEX) drops leading zeros, and a hash that does not paste back into git is
  // worth nothing; the nibbles go out one by one instead.
  for(int8_t shift = 28; shift >= 0; shift -= 4) {
    Logger::get()->print(static_cast<uint8_t>((getGitHash() >> static_cast<uint8_t>(shift)) & 0x0FU), HEX);
  }
  Logger::get()->println();
  Logger::get()->print(F("Dirty: "));
  Logger::get()->println(getGitDirty());
  Logger::get()->print(F("Fuses: "));
  // avr-libc's fuse read builds its command from _BV(n), a signed shift.
  // NOLINTBEGIN(bugprone-signed-bitwise)
  Logger::get()->print(boot_lock_fuse_bits_get(GET_LOW_FUSE_BITS), HEX);
  Logger::get()->print(Str::getSpacerStr());
  Logger::get()->print(boot_lock_fuse_bits_get(GET_HIGH_FUSE_BITS), HEX);
  Logger::get()->print(Str::getSpacerStr());
  Logger::get()->print(boot_lock_fuse_bits_get(GET_EXTENDED_FUSE_BITS), HEX);
  Logger::get()->print(Str::getSpacerStr());
  Logger::get()->println(boot_lock_fuse_bits_get(GET_LOCK_BITS), HEX);
  // NOLINTEND(bugprone-signed-bitwise)
  Logger::get()->print(F("Reset: "));
  Logger::get()->println(ResetHandler::getResetReason(), HEX);
#elif defined(ESP8266) || defined(ESP32)
  Logger::get()->printf_P(PSTR("Build info:\r\n"));
  Logger::get()->printf_P(PSTR("  Env: %s\r\n"), getPioEnv());
  Logger::get()->printf_P(PSTR("  CPP: %" PRIu32 "\r\n"), getCppVersion());
  Logger::get()->printf_P(PSTR("  FW: %hu\r\n"), getFwVersion());
  Logger::get()->printf_P(PSTR("  GIT: %08" PRIx32 "\r\n"), getGitHash());
  Logger::get()->printf_P(PSTR("  Dirty: %hu\r\n"), getGitDirty());
  Logger::get()->printf_P(PSTR("Reset reason: %hu\r\n"), ResetHandler::getResetReason());
#endif
}
