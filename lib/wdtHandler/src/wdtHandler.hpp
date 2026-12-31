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
#elif defined(ESP8266) || defined(ESP32)
  static constexpr uint32_t defaultTimeMs = 10000U;                 // Longer than a TLS handshake takes.

  /// @brief Deleted: the functions are static, as they report whether they took.
  WdtHandler() = delete;
  ~WdtHandler() = delete;

  /// @brief Starts the watchdog, or gives the running one another timeout.
  /// @details ESP8266: this sets the hardware watchdog and turns the short (~3.2 s) software one off.
  /// The time is met to 7 ms and kept between 100 ms and an hour. With the interrupts locked the
  /// reset comes sooner, after a quarter of the time or more (3.4 s of 10 s).
  /// ESP32: this sets the task watchdog and has it watch the calling task.
  /// @param wdtTimeMs Timeout in milliseconds.
  /// @return `true` if the watchdog runs with that timeout; on the ESP8266 it always does.
  [[nodiscard]] static bool enableWatchdog(uint32_t wdtTimeMs = defaultTimeMs) {
#ifdef ESP8266
    wdt_disable();                                                  // Only the software watchdog.
    system_hw_wdt_set_timeout(wdtTimeMs);
    return true;
#else
    esp_task_wdt_config_t wdtConfig{};
    wdtConfig.timeout_ms = wdtTimeMs;
    wdtConfig.idle_core_mask = idleCoreMask;
    wdtConfig.trigger_panic = true;                                 // Enable panic too, so ESP32 restarts.
    // The core starts the watchdog before setup(), so this normally retunes the running one.
    esp_err_t wdtInit = esp_task_wdt_reconfigure(&wdtConfig);
    if(wdtInit == ESP_ERR_INVALID_STATE) { wdtInit = esp_task_wdt_init(&wdtConfig); }
    const bool watched = (esp_task_wdt_status(nullptr) == ESP_OK) || watchTask();
    return ((wdtInit == ESP_OK) && watched);
#endif
  }

  /// @brief Takes back what enableWatchdog() set.
  /// @details ESP8266: the software watchdog and the hardware one's boot timeout come back; the
  /// hardware one cannot be turned off. ESP32: the calling task is no longer watched and the task
  /// watchdog stops.
  /// @return `true` if that succeeded; on the ESP8266 it always does.
  [[nodiscard]] static bool disableWatchdog() {
#ifdef ESP8266
    system_hw_wdt_set_timeout(0U);
    wdt_enable(0U);
    return true;
#else
    const bool unwatched = unwatchTask();
    return ((esp_task_wdt_deinit() == ESP_OK) && unwatched);
#endif
  }

  /// @brief Resets the watchdog timer to prevent a system reset.
  /// @note This function must be called periodically within the configured timeout interval.
  /// @return `true` if the watchdog timer is successfully reset; on the ESP8266 it always is.
  [[nodiscard]] static bool resetWatchdog() {
#ifdef ESP8266
    wdt_reset();
    return true;
#else
    return (esp_task_wdt_reset() == ESP_OK);
#endif
  }

#ifdef ESP32
  /// @brief Has the task watchdog watch a task, which then has to call resetWatchdog() itself.
  /// @param handle The task (default is `nullptr`, the calling task).
  /// @return `true` if the task was added, otherwise `false`.
  [[nodiscard]] static bool watchTask(TaskHandle_t handle = nullptr) {
    return (esp_task_wdt_add(handle) == ESP_OK);
  }

  /// @brief Ends the watching of a task.
  /// @param handle The task (default is `nullptr`, the calling task).
  /// @return `true` if the task was removed, otherwise `false`.
  [[nodiscard]] static bool unwatchTask(TaskHandle_t handle = nullptr) {
    return (esp_task_wdt_delete(handle) == ESP_OK);
  }

  // The idle tasks the core's own configuration has the watchdog watch; enabling keeps them watched.
  static constexpr uint32_t idleCoreMask = 0U
#ifdef CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
                                           | (static_cast<uint32_t>(1) << 0U)
#endif
#ifdef CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
                                           | (static_cast<uint32_t>(1) << 1U)
#endif
      ;
#endif
#endif

  WdtHandler(const WdtHandler&) = delete;                       // Define copy constructor.
  WdtHandler& operator=(const WdtHandler&) = delete;            // Define copy assignment operator.
  WdtHandler(WdtHandler&&) = delete;                            // Define move constructor.
  WdtHandler& operator=(WdtHandler&&) = delete;                 // Define move assignment operator.
};
