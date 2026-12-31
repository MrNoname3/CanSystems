#pragma once
#include <Arduino.h>                                                /// Arduino libraries header.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <HardwareSerial.h>                                         /// Hardware serial driver for communication with peripheral devices.
#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
#include <pgmspace.h>                                               /// Provides PROGMEM support (real on ESP, shim natively for strcmp_P etc.).
#endif
#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
#include <time.h>                                                   /// `tm` type for the local-time component accessor.
#endif
#include "sync.hpp"                                                 /// Cross-platform mutex/lock-guard (no-op off ESP32) for the Logger lock.

/// @brief Utility class for time unit conversions and elapsed time checks.
class Time final {
public:
  /// @brief Converts hours to milliseconds.
  /// @param hour The number of hours to convert.
  /// @return The equivalent time in milliseconds.
  static constexpr uint32_t hrToMs(uint16_t hour) {
    return hour * 60UL * 60UL * 1000UL;
  }

  /// @brief Converts minutes to milliseconds.
  /// @param minute The number of minutes to convert.
  /// @return The equivalent time in milliseconds.
  static constexpr uint32_t minToMs(uint16_t minute) {
    return minute * 60UL * 1000UL;
  }

  /// @brief Converts seconds to milliseconds.
  /// @param second The number of seconds to convert.
  /// @return The equivalent time in milliseconds.
  static constexpr uint32_t secToMs(uint16_t second) {
    return second * 1000UL;
  }

  /// @brief Converts hours to minutes.
  /// @param hour The number of hours to convert.
  /// @return The equivalent time in minutes.
  static constexpr uint32_t hrToMin(uint16_t hour) {
    return hour * 60UL;
  }

  /// @brief Converts milliseconds to microseconds.
  /// @param ms The number of milliseconds to convert.
  /// @return The equivalent time in microseconds.
  static constexpr uint32_t msToUs(uint16_t ms) {
    return ms * 1000UL;
  }

  /// @brief How long ago an event was, measured from a later reading of the same clock.
  /// @details The subtraction is unsigned, so the answer stays right across the clock's wrap.
  /// That is what makes two of these safe to compare with each other, which the timestamps they
  /// are taken from are not: after a wrap the newer one holds the smaller value.
  /// @param currentTime The current time (e.g., from a timer or clock).
  /// @param eventTimer The time of the event.
  /// @return Time since the event, in the clock's own unit.
  static constexpr uint32_t elapsedSince(uint32_t currentTime, uint32_t eventTimer) {
    return currentTime - eventTimer;
  }

  /// @brief Checks whether more than a given duration has passed since an event.
  /// @details The comparison is strict: a period built on this first reads elapsed one tick
  /// past the duration named, and `hasElapsed(t, t, 0)` is false.
  /// Every caller works in seconds or minutes, where that tick does not show.
  /// @param currentTime The current time (e.g., from a timer or clock).
  /// @param eventTimer The time of the event's start.
  /// @param duration The duration to compare against.
  /// @return `true` once strictly more than `duration` has passed, `false` otherwise.
  static constexpr bool hasElapsed(uint32_t currentTime, uint32_t eventTimer, uint32_t duration) {
    return elapsedSince(currentTime, eventTimer) > duration;
  }

#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
  static constexpr uint8_t utcFileStampSize = 17U;   // "20260522_121115Z" + null terminator.

  /// @brief Writes the current UTC time as an ISO 8601 extended string ("2026-05-22T12:11:15Z").
  /// @param buf Destination buffer.
  /// @param bufSize Size of the destination buffer.
  /// @return `true` on success; `false` if the system clock is unset or formatting failed.
  [[nodiscard]] static bool getIsoUtcString(char* buf, size_t bufSize);

  /// @brief Writes the current UTC time as a filename-safe, phone-style stamp ("20260522_121115Z").
  /// @param buf Destination buffer (>= utcFileStampSize bytes).
  /// @param bufSize Size of the destination buffer.
  /// @return `true` on success; `false` if the system clock is unset or formatting failed.
  [[nodiscard]] static bool getUtcFileStamp(char* buf, size_t bufSize);

  /// @brief Writes the current local time as an ISO 8601 string with UTC offset ("2026-06-26T14:30:00+0200").
  /// The offset reflects the active DST state of the POSIX TZ rule set at NTP sync; no manual offset handling.
  /// @param buf Destination buffer (>= 25 bytes: "2026-06-26T14:30:00+0200" + null terminator).
  /// @param bufSize Size of the destination buffer.
  /// @return `true` on success; `false` if the system clock is unset or formatting failed.
  [[nodiscard]] static bool getLocalString(char* buf, size_t bufSize);

  /// @brief Copies the current local-time components into `out` (per the configured POSIX TZ, DST included).
  /// @param out Destination `tm`, filled only on success (e.g. for wall-clock scheduling on `tm_hour`/`tm_min`).
  /// @return `true` on success; `false` if the system clock is unset.
  [[nodiscard]] static bool getLocalTm(tm& out);
#endif

  Time() = delete;                                   // Delete constructor.
  ~Time() = delete;                                  // Delete destructor.
  Time(const Time&) = delete;                       // Define copy constructor.
  Time& operator=(const Time&) = delete;            // Define copy assignment operator.
  Time(Time&&) = delete;                            // Define move constructor.
  Time& operator=(Time&&) = delete;                 // Define move assignment operator.
};

/// @brief Utility class for configuring and managing analog input settings.
class Analog final {
public:
#ifdef __AVR_ATmega328P__
  /// @brief Configures the analog input settings.
  /// @details Takes the reference from the supply and shortens the conversion: the prescaler set
  /// below runs the ADC faster than the clock range the part specifies for its full resolution.
  /// Every reading on these nodes is either filtered over many samples or compared against a
  /// threshold, so the accuracy traded away does not show; a reading that needed the last bit
  /// would have to say so and slow the prescaler back down.
  static void config() {
    analogReference(DEFAULT);
    ADCSRA |= static_cast<uint8_t>(1U << ADPS2);
    ADCSRA |= static_cast<uint8_t>(1U << ADPS1);
    ADCSRA &= static_cast<uint8_t>(~(1U << ADPS0));
  }
#endif

  /// @brief Applies a complementary filter to smooth sensor values.
  /// @tparam alpha Weight for the new value (0-255).
  /// @param newValue The latest sensor value.
  /// @param oldValue The previous smoothed value.
  /// @return The updated smoothed value.
  template<uint8_t alpha>
  static constexpr uint16_t complementaryFilter(uint16_t newValue, uint16_t oldValue) {
    return static_cast<uint16_t>((static_cast<uint32_t>(alpha) * newValue + static_cast<uint32_t>(255U - alpha) * oldValue) / 255U);
  }

  /// @brief Applies a complementary filter with a fixed alpha of ~10%.
  /// @param newValue The latest sensor value.
  /// @param oldValue The previous smoothed value.
  /// @return The updated smoothed value.
  static constexpr uint16_t complementaryFilter10(uint16_t newValue, uint16_t oldValue) {
    return complementaryFilter<25U>(newValue, oldValue);  // Alpha ~10% (25/255).
  }

  Analog() = delete;                                   // Delete constructor.
  ~Analog() = delete;                                  // Delete destructor.
  Analog(const Analog&) = delete;                       // Define copy constructor.
  Analog& operator=(const Analog&) = delete;            // Define copy assignment operator.
  Analog(Analog&&) = delete;                            // Define move constructor.
  Analog& operator=(Analog&&) = delete;                 // Define move assignment operator.
};

/// @brief Provides common string constants for status messages and formatting.
class Str final {
public:
  /// @brief Retrieves the "OK" status string.
  /// @return Constant string `"[OK]"`.
  static constexpr const char* getOkStr() { return okStr; }

  /// @brief Retrieves the "Error" status string.
  /// @return Constant string `"[ERR]"`.
  static constexpr const char* getErrStr() { return errStr; }

#ifdef __AVR_ATmega328P__
  /// @brief Retrieves the spacer string.
  /// @return Constant string `"|"`.
  static constexpr const char* getSpacerStr() { return spacerStr; }
#endif

  /// @brief Retrieves a status string based on a boolean state.
  /// @param state Boolean value where `true` represents "OK" and `false` represents "Error".
  /// @return `"[OK]"` if `state` is `true`, otherwise `"[ERR]"`.
  static constexpr const char* getStateStr(bool state) { return state ? getOkStr() : getErrStr(); }

#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
  /// @brief Retrieves the section separator string.
  /// @return Constant string used to separate sections in logs or messages, stored in program memory.
  static constexpr const char* getSectionSeparator() { return sectionSeparator; }
  /// @brief Retrieves "ONLINE" or "OFFLINE" based on the given state.
  static constexpr const char* getOnlineStateStr(bool online) { return online ? onlineStr : offlineStr; }
  /// @brief Retrieves the indented error-code printf format string `"  Code: %hu\r\n"`.
  static constexpr const char* getErrCodeFmt() { return errCodeFmt; }
#endif

  Str() = delete;                                   // Delete constructor.
  ~Str() = delete;                                  // Delete destructor.
  Str(const Str&) = delete;                       // Define copy constructor.
  Str& operator=(const Str&) = delete;            // Define copy assignment operator.
  Str(Str&&) = delete;                            // Define move constructor.
  Str& operator=(Str&&) = delete;                 // Define move assignment operator.

private:
#ifdef __AVR_ATmega328P__
  // clang-format off
  static constexpr const char* okStr            = "[OK]";     // Status string for "OK" on AVR platforms.
  static constexpr const char* errStr           = "[ERR]";    // Status string for "Error" on AVR platforms.
  static constexpr const char* spacerStr        = "|";        // A string used as a spacer in formatting.
  // clang-format on
#elif defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
  // PROGMEM is real on ESP and a no-op in the native pgmspace shim, so the test build shares this branch.
  // clang-format off
  static constexpr const char PROGMEM okStr[]             = "[OK]";  // Status string for "OK" stored in program memory for ESP platforms.
  static constexpr const char PROGMEM errStr[]            = "[ERR]"; // Status string for "Error" stored in program memory for ESP platforms.
  static constexpr const char PROGMEM sectionSeparator[]  = "*************************************************"; // Section separator string.
  static constexpr const char PROGMEM onlineStr[]         = "ONLINE";
  static constexpr const char PROGMEM offlineStr[]        = "OFFLINE";
  static constexpr const char PROGMEM errCodeFmt[]        = "  Code: %hu\r\n";
  // clang-format on
#else
  // clang-format off
  static constexpr const char* okStr  = "[OK]";               // Status string for "OK" on native/test platforms.
  static constexpr const char* errStr = "[ERR]";              // Status string for "Error" on native/test platforms.
  // clang-format on
#endif
};

/// @brief Class to provide build-time metadata and configuration information.
class Build final {
public:
  /// @brief Gets the firmware version.
  /// @return Firmware version derived from `GIT_COMMIT_COUNT`.
  static constexpr uint16_t getFwVersion() { return fwVersion; }

  /// @brief Gets the Git commit hash.
  /// @return Git commit hash (`GIT_COMMIT_HASH`).
  static constexpr uint32_t getGitHash() { return gitHash; }

  /// @brief Checks if the repository has uncommitted changes.
  /// @return `1` if dirty, `0` if clean (`GIT_DIRTY`).
  static constexpr uint8_t getGitDirty() { return gitDirty; }

  /// @brief Gets the earliest time a correct clock can show while this firmware runs.
  /// @return Seconds since 1970: a day before the commit (`GIT_COMMIT_TIME`), or 0 when that is unknown.
  static constexpr uint32_t getEarliestTime() { return (commitTime > clockTolerance) ? (commitTime - clockTolerance) : 0U; }

  /// @brief Gets the C++ standard version used for compilation.
  /// @return Value of the `__cplusplus` macro.
  static constexpr uint32_t getCppVersion() { return cppVersion; }

  /// @brief Gets the PlatformIO environment name used during the build.
  /// @return A constant string containing the PlatformIO environment name (`BUILD_ENV_NAME`).
  static constexpr const char* getPioEnv() { return pioEnv; }

  /// @brief Gets the length of the PlatformIO environment name string.
  /// @return Length of the `pioEnv` string excluding the null terminator.
  static constexpr uint32_t getPioEnvLength() { return sizeof(pioEnv) - 1U; }

#ifdef __AVR_ATmega328P__
  /// @brief Gets the PlatformIO environment name as a flash string.
  /// @details The same name getPioEnv() returns, in the form this part can print: a 2 KB device
  /// has no room to keep it in RAM as well.
  /// @return The environment name, to be printed rather than compared.
  static const __FlashStringHelper* getPioEnvFlash() { return F(BUILD_ENV_NAME); }
#endif

  /// @brief Retrieves the PlatformIO environment information in JSON format.
  /// @return A constant string in JSON format with the environment name.
  static constexpr const char* getPioEnvJson() { return pioEnvJson; }

  /// @brief Retrieves the length of the JSON-formatted PlatformIO environment information.
  /// @return Length of the `pioEnvJson` string excluding the null terminator.
  static constexpr uint32_t getPioEnvJsonLength() { return sizeof(pioEnvJson) - 1U; }

  /// @brief Prints build metadata and configuration to a serial interface.
  static void printBuildInfo();

  Build() = delete;                                   // Delete constructor.
  ~Build() = delete;                                  // Delete destructor.
  Build(const Build&) = delete;                       // Define copy constructor.
  Build& operator=(const Build&) = delete;            // Define copy assignment operator.
  Build(Build&&) = delete;                            // Define move constructor.
  Build& operator=(Build&&) = delete;                 // Define move assignment operator.

private:
  static constexpr uint16_t fwVersion = static_cast<uint16_t>(GIT_COMMIT_COUNT);      // Firmware version derived from commit count.
  static constexpr uint32_t gitHash = static_cast<uint32_t>(GIT_COMMIT_HASH);         // Git commit hash of the build.
  static constexpr uint32_t commitTime = static_cast<uint32_t>(GIT_COMMIT_TIME);      // When the build's commit was made.
  static constexpr uint32_t clockTolerance = 86400U;                                  // How far the committing machine's clock may run ahead.
  static constexpr uint8_t gitDirty = static_cast<uint8_t>(GIT_DIRTY);                // Repository state indicating uncommitted changes.
  static constexpr uint32_t cppVersion = static_cast<uint32_t>(__cplusplus);          // C++ standard version used for compilation.
  static constexpr const char pioEnv[] = BUILD_ENV_NAME;                              // Name of the PlatformIO environment used for the build.
  static constexpr const char pioEnvJson[] = R"({"Env":")" BUILD_ENV_NAME R"("})";   // JSON-formatted string containing the PlatformIO environment name.
};

/// @brief Utility class for managing predefined file names in the file system.
class FileName final {
public:
#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
  /// @brief Retrieves the temporary file location.
  /// @return Constant string representing the path to the temporary file.
  static constexpr const char* getTempFileLocation() { return tempFileLocation; }

  /// @brief Retrieves the OTA firmware file location.
  /// @return Constant string representing the path to the OTA firmware file.
  static constexpr const char* getOtaFwLocation() { return otaFwLocation; }

  /// @brief Retrieves the external device OTA firmware file location.
  /// @return Constant string representing the path to the external device OTA firmware file.
  static constexpr const char* getCanAlertFwLocation() { return canAlertFwLocation; }

  /// @brief Retrieves the MQTT server certificate file location.
  /// @return Constant string representing the path to the MQTT server certificate file.
  static constexpr const char* getMqttServerCertLocation() { return mqttServerCertLocation; }

  /// @brief Retrieves the MQTT server credentials file location.
  /// @return Constant string representing the path to the MQTT server credentials file.
  static constexpr const char* getMqttServerCredentialsLocation() { return mqttServerCredLocation; }

  /// @brief Retrieves the radiation tube configuration file location.
  /// @return Constant string representing the path to the tube config file.
  static constexpr const char* getTubeConfigLocation() { return tubeConfigLocation; }

  /// @brief Checks if a given file name is accepted by this device.
  /// @param fileName The file name to validate (must not be nullptr).
  /// @return True if the file name is in the list of accepted locations, false otherwise.
  static bool isValidFileName(const char* fileName);

  /// @brief Whether a file name names this device's own firmware image.
  /// @details What is written decides what happens when the transfer ends - the image is handed
  /// to the updater and the device reboots into it - so both the acceptance of the message and
  /// the handling of the transfer have to read the name the same way.
  /// @param fileName The file name to test (must not be nullptr).
  /// @return True when a transfer under this name replaces the running firmware.
  static bool isOwnFirmwareFileName(const char* fileName);
#endif

  FileName() = delete;                                   // Delete constructor.
  ~FileName() = delete;                                  // Delete destructor.
  FileName(const FileName&) = delete;                       // Define copy constructor.
  FileName& operator=(const FileName&) = delete;            // Define copy assignment operator.
  FileName(FileName&&) = delete;                            // Define move constructor.
  FileName& operator=(FileName&&) = delete;                 // Define move assignment operator.

private:
#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
  // clang-format off
  static constexpr const char PROGMEM tempFileLocation[]       = "/temp.tmp";             // Temporary file name used during file transfer.
  static constexpr const char PROGMEM otaFwLocation[]          = "espFirmware";           // File location for the OTA firmware.
  static constexpr const char PROGMEM canAlertFwLocation[]     = "/canAlertFw.bin";       // File location for CAN alert device OTA firmware.
  static constexpr const char PROGMEM mqttServerCertLocation[] = "/config/mosq-ca.crt";   // File location for the MQTT server certificate.
  static constexpr const char PROGMEM mqttServerCredLocation[] = "/config/server.json";   // File location for the MQTT server credentials.
  static constexpr const char PROGMEM tubeConfigLocation[]     = "/config/tube.json";     // File location for the radiation tube type configuration.
  // clang-format on
#endif
};

/// @brief Template class to manage error states using a bitmask.
/// @tparam Enum An enumeration type representing individual error states.
/// @tparam StorageType An integral type used to store the bitmask. Must be large enough to hold all Enum values.
template<typename Enum, typename StorageType>
class ErrorState final {
  // The storage has to be the enum's own underlying type; >= would let a uint8_t hold a uint16_t
  // enum's values. std::underlying_type_t would say it directly, but AVR ships no <type_traits>.
  static_assert(sizeof(StorageType) == sizeof(Enum), "StorageType must match the enum's underlying type!");

public:
  /// @brief Constructs an `ErrorState` object with all error states cleared.
  ErrorState() :
    errorState(0U) {}

  /// @brief Default destructor.
  ~ErrorState() = default;

  /// @brief Sets a specific error state.
  /// @param error The error to set.
  void setError(Enum error) {
    errorState |= static_cast<StorageType>(error);
  }

  /// @brief Checks if a specific error state is set.
  /// @param error The error to check.
  /// @return `true` if the error is set, otherwise `false`.
  [[nodiscard]] bool hasError(Enum error) const {
    return (errorState & static_cast<StorageType>(error)) != 0U;
  }

  /// @brief Clears a specific error state.
  /// @param error The error to clear.
  void clearError(Enum error) {
    errorState &= ~static_cast<StorageType>(error);
  }

  /// @brief Clears all error states.
  void clearAllErrors() {
    errorState = 0U;
  }

  /// @brief Retrieves the raw bitmask representing all error states.
  /// @return The raw error state as a value of type `StorageType`.
  [[nodiscard]] StorageType getRawErrorState() const {
    return errorState;
  }

  /// @brief Checks if any error state is set.
  /// @return `true` if any error is set, otherwise `false`.
  [[nodiscard]] bool hasAnyError() const {
    return errorState != 0U;
  }

  ErrorState(const ErrorState&) = delete;                       // Define copy constructor.
  ErrorState& operator=(const ErrorState&) = delete;            // Define copy assignment operator.
  ErrorState(ErrorState&&) = delete;                            // Define move constructor.
  ErrorState& operator=(ErrorState&&) = delete;                 // Define move assignment operator.

private:
  StorageType errorState;                           // Stores the current error state as a bitmask.
};

/// @brief A static logger for logging via a hardware serial interface.
class Logger final {
private:
  /// @brief Default constructor. Prevents instantiation of the class.
  Logger() = default;

  /// @brief Default destructor.
  ~Logger() = default;

public:
  /// @brief RAII proxy returned by `get()`: forwards member access to the underlying
  /// HardwareSerial via `operator->`. On ESP32 it also holds the logger mutex for the duration of
  /// one full statement, so each `Logger::get()->...` call is atomic with respect to other tasks
  /// (mirroring how Connectivity guards the PubSubClient). On single-threaded platforms
  /// (AVR / ESP8266 / native) there is no mutex member at all, so the proxy is a bare serial
  /// pointer that the optimizer collapses to the original reference — zero flash and RAM cost.
  class LockedSerial final {
  public:
#ifdef ESP32
    LockedSerial(HardwareSerial& serialPort, RecursiveMutex& mutex) noexcept :
      serial(&serialPort),
      guard(mutex) {}
#else
    explicit LockedSerial(HardwareSerial& serialPort) noexcept :
      serial(&serialPort) {}
#endif

    /// @brief Forwards `Logger::get()->...` to the underlying serial while the lock is held.
    HardwareSerial* operator->() const noexcept { return serial; }

    LockedSerial(const LockedSerial&) = delete;            // Define copy constructor.
    LockedSerial& operator=(const LockedSerial&) = delete; // Define copy assignment operator.
    LockedSerial(LockedSerial&&) = delete;                 // Define move constructor.
    LockedSerial& operator=(LockedSerial&&) = delete;      // Define move assignment operator.

  private:
    HardwareSerial* serial;   // Underlying hardware serial (not owned).
#ifdef ESP32
    LockGuard guard;          // Holds the logger mutex for the proxy's lifetime (ESP32 only).
#endif
  };

  /// @brief Initialize the logger with a hardware serial instance.
  /// @param serialPort The hardware serial instance (e.g., `Serial`, `Serial1`).
  static void begin(HardwareSerial& serialPort) noexcept {
    serial = &serialPort;
  }

  /// @brief Get a locked handle to the current hardware serial instance.
  /// @details Use as `Logger::get()->print(...)`. On ESP32 the logger mutex is held for the full
  /// statement, so a single log call cannot interleave with another task's output; off ESP32 the
  /// proxy is optimized away to the bare serial pointer.
  /// @return RAII proxy forwarding to HardwareSerial via `operator->` (holds the logger lock on ESP32).
  static LockedSerial get() noexcept {
#ifdef ESP32
    return { *serial, mutex };
#else
    return LockedSerial(*serial);   // the single-argument constructor is explicit
#endif
  }

  Logger(const Logger&) = delete;                       // Define copy constructor.
  Logger& operator=(const Logger&) = delete;            // Define copy assignment operator.
  Logger(Logger&&) = delete;                            // Define move constructor.
  Logger& operator=(Logger&&) = delete;                 // Define move assignment operator.

private:
  static inline HardwareSerial* serial = &Serial;   // Pointer to the hardware serial instance, defaults to `Serial`.
#ifdef ESP32
  static inline RecursiveMutex mutex;               // Serializes log output across concurrent tasks (ESP32 only).
#endif
};

/// @brief Returns the number of elements in a fixed-size array.
/// @tparam T Element type of the array.
/// @tparam N Number of elements in the array.
/// @param arr Reference to the fixed-size array.
/// @return Number of elements as a compile-time constant.
template<typename T, size_t N>
constexpr uint8_t arraySize(T (&arr)[N]) {
  static_assert(N <= UINT8_MAX, "arraySize() returns a uint8_t; a larger array needs a wider count!");
  (void)arr;
  return static_cast<uint8_t>(N);
}
