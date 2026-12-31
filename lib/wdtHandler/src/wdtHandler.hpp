#pragma once

#include <stdint.h>                                                 /// Standard fixed-width integer types.
#ifdef __AVR_ATmega328P__
#include <avr/wdt.h>                                                /// Watchdog timer library for AVR.
#elif defined(ESP8266)
#include <Esp.h>                                                    /// ESP8266 watchdog timer functions.
extern "C" void system_hw_wdt_set_timeout(uint32_t ms);             /// Sets the hardware watchdog's time (esp8266Pp), 0: as at boot.
#elif defined(ESP32)
#include <esp_task_wdt.h>                                           /// ESP32 task watchdog timer functions.
#include <esp_err.h>                                                /// ESP32 error codes.
#include <freertos/task.h>                                          /// FreeRTOS task-related functions.
#endif

/// @brief A platform-agnostic utility class for managing Watchdog Timers (WDT).
class WdtHandler final {
public:
#ifdef __AVR_ATmega328P__
  /// @brief Enumeration for Watchdog Timer (WDT) timeout intervals on AVR platforms.
  enum class WDT : uint8_t {
    T_15MS = WDTO_15MS,                                             // Timeout interval: 15 milliseconds.
    T_30MS = WDTO_30MS,                                             // Timeout interval: 30 milliseconds.
    T_60MS = WDTO_60MS,                                             // Timeout interval: 60 milliseconds.
    T_120MS = WDTO_120MS,                                           // Timeout interval: 120 milliseconds.
    T_250MS = WDTO_250MS,                                           // Timeout interval: 250 milliseconds.
    T_500MS = WDTO_500MS,                                           // Timeout interval: 500 milliseconds.
    T_1S = WDTO_1S,                                                 // Timeout interval: 1 second.
    T_2S = WDTO_2S,                                                 // Timeout interval: 2 seconds.
    T_4S = WDTO_4S,                                                 // Timeout interval: 4 seconds.
    T_8S = WDTO_8S,                                                 // Timeout interval: 8 seconds.
  };

  /// @brief Constructs a `WdtHandler` object and enables the watchdog timer with the specified timeout.
  /// @param wdtTime The timeout interval for the watchdog timer, specified as a value from the `WDT` enumeration.
  explicit WdtHandler(WDT wdtTime) {
    enableWatchdog(wdtTime);
  }

  /// @brief Destructor that disables the watchdog timer.
  ~WdtHandler() {
    disableWatchdog();
  }

  /// @brief Enables the watchdog timer on AVR platforms.
  /// @param wdtTime The timeout interval for the watchdog timer, specified as a value from the `WDT` enumeration.
  static void enableWatchdog(WDT wdtTime) {
    wdt_enable(static_cast<uint8_t>(wdtTime));
  }

  /// @brief Disables the watchdog timer on AVR platforms.
  static void disableWatchdog() {
    wdt_disable();
  }

  /// @brief Resets the watchdog timer to prevent a system reset.
  /// @note This function must be called periodically within the configured timeout interval.
  static void resetWatchdog() {
    wdt_reset();
  }
#elif defined(ESP8266)
  static constexpr uint32_t defaultTimeMs = 10000U;                 // The ESP32's default.

  /// @brief Constructs a `WdtHandler` object and enables the watchdog timer.
  /// @param wdtTimeMs Timeout of the hardware watchdog in milliseconds.
  explicit WdtHandler(uint32_t wdtTimeMs = defaultTimeMs) {
    enableWatchdog(wdtTimeMs);
  }

  /// @brief Destructor that disables the watchdog timer.
  ~WdtHandler() {
    disableWatchdog();
  }

  /// @brief Sets the hardware watchdog's timeout and makes it the only one.
  /// @details Counter-intuitively calls wdt_disable(): it turns OFF the short (~3.2 s) software
  /// WDT, which long operations like the TLS handshake would run into.
  /// @param wdtTimeMs Timeout in milliseconds, met to 7 ms; at least 100, at most an hour. With
  /// the interrupts locked the reset comes sooner, after a quarter of it or more (3.4 s of 10 s).
  static void enableWatchdog(uint32_t wdtTimeMs = defaultTimeMs) {
    wdt_disable();
    system_hw_wdt_set_timeout(wdtTimeMs);
  }

  /// @brief Restores the watchdogs the chip starts with: the short (~3.2 s) software WDT and the
  /// hardware WDT, which cannot be turned off.
  static void disableWatchdog() {
    system_hw_wdt_set_timeout(0U);
    wdt_enable(0U);
  }

  /// @brief Resets the watchdog timer to prevent a system reset.
  /// @note This function must be called periodically within the configured timeout interval.
  static void resetWatchdog() {
    wdt_reset();
  }
#elif defined(ESP32)
  // The idle tasks the core's own configuration has the watchdog watch; enabling keeps them watched.
  static constexpr uint32_t idleCoreMask = 0U
#ifdef CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
                                           | (static_cast<uint32_t>(1) << 0U)
#endif
#ifdef CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
                                           | (static_cast<uint32_t>(1) << 1U)
#endif
      ;

  /// @brief Deleted constructor to prevent instantiation of `WdtHandler` on ESP32.
  WdtHandler() = delete;

  /// @brief Deleted destructor to prevent instantiation of `WdtHandler` on ESP32.
  ~WdtHandler() = delete;

  /// @brief Enables the watchdog timer on ESP32.
  /// @param wdtTimeSec Timeout interval in seconds for the watchdog timer (default is `10s`).
  /// @param handle The task handle to be monitored by the watchdog (default is `nullptr`, which monitors the current task).
  /// @return `true` if the watchdog timer is successfully enabled, otherwise `false`.
  [[nodiscard]] static bool enableWatchdog(uint32_t wdtTimeSec = 10U, TaskHandle_t handle = nullptr) {
    esp_task_wdt_config_t wdtConfig{};
    wdtConfig.timeout_ms = wdtTimeSec * 1000U;
    wdtConfig.idle_core_mask = idleCoreMask;
    wdtConfig.trigger_panic = true;                                 // Enable panic too, so ESP32 restarts.
    // The core starts the watchdog before setup(), so this normally retunes the running one.
    esp_err_t wdtInit = esp_task_wdt_reconfigure(&wdtConfig);
    if(wdtInit == ESP_ERR_INVALID_STATE) { wdtInit = esp_task_wdt_init(&wdtConfig); }
    const esp_err_t wdtAdded = esp_task_wdt_add(handle);
    return ((wdtInit == ESP_OK) && (wdtAdded == ESP_OK));
  }

  /// @brief Disables the watchdog timer on ESP32.
  /// @param handle The task handle to be removed from watchdog monitoring (default is `nullptr`, which removes the current task).
  /// @return `true` if the watchdog timer is successfully disabled, otherwise `false`.
  [[nodiscard]] static bool disableWatchdog(TaskHandle_t handle = nullptr) {
    const esp_err_t wdtDeleted = esp_task_wdt_delete(handle);
    const esp_err_t wdtDeinit = esp_task_wdt_deinit();
    return ((wdtDeinit == ESP_OK) && (wdtDeleted == ESP_OK));
  }

  /// @brief Resets the watchdog timer to prevent a system reset.
  /// @return `true` if the watchdog timer is successfully reset, otherwise `false`.
  [[nodiscard]] static bool resetWatchdog() {
    return (esp_task_wdt_reset() == ESP_OK);
  }
#endif

  WdtHandler(const WdtHandler&) = delete;                       // Define copy constructor.
  WdtHandler& operator=(const WdtHandler&) = delete;            // Define copy assignment operator.
  WdtHandler(WdtHandler&&) = delete;                            // Define move constructor.
  WdtHandler& operator=(WdtHandler&&) = delete;                 // Define move assignment operator.
};
