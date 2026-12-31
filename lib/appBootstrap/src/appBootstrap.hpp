#pragma once
#if defined(ESP8266) || defined(ESP32)

#include <Arduino.h>                                                /// Arduino libraries header.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include "common.hpp"                                               /// Common definitions and functions.
#include "wdtHandler.hpp"                                           /// Handles the watchdog timer.
#include "resetHandler.hpp"                                         /// Handles MCU reset from the program.
#include "debugLedHandler.hpp"                                      /// Handles the debug LED.
#include "performance.hpp"                                          /// Performance measurement class.
#include "taskHandler.hpp"                                          /// Class for task scheduling.
#include "bootProgress.hpp"                                         /// Records how far startup got.

/// @brief The startup and loop body every ESP node shares.
/// @details A node's main supplies the objects it builds and its task list; everything around
/// that lives here - arming the watchdog, the banner, running initTasks() and restarting when it
/// reports a failure, and the loop's feed-and-run. Only the ESP32 yields to FreeRTOS at the end of
/// a pass.
///
/// The AVR nodes deliberately keep their own setup(): they print through println(F(...)) rather
/// than printf_P, which on a 32 KB part is a flash decision, and their startup drives node
/// hardware (LED strip, button, external sensor) before the task list exists.
namespace AppBootstrap {

  /// @brief Brings the node up: banner, task initialisation and the startup timing report.
  /// @param tasks Task handler holding the node's task list.
  /// @param startupLed Debug LED, blinked for the duration of the startup.
  /// @param roundTimer Round-time tracker, whose baseline is taken once the startup is done.
  /// @note Does not return when a watchdog or task initialisation fails: it restarts the MCU.
  template<uint8_t taskNumber, bool fullRoundRobin>
  [[gnu::always_inline]] inline void runSetup(TaskHandler<taskNumber, fullRoundRobin>& tasks, DebugLedHandler& startupLed, Performance& roundTimer) {
    const uint32_t initTime = millis();
    const bool wdtEnabled = WdtHandler::enableWatchdog();
    Serial.begin(MONITOR_BAUD);
    startupLed.startTicker(500U);
    delay(1U);
    Logger::get()->printf_P(PSTR("\r\n%s\r\nStarting...\r\n"), Str::getSectionSeparator());
    Build::printBuildInfo();
    BootProgress::begin();
    Logger::get()->printf_P(PSTR("Previous run reached: %s\r\n"), BootProgress::getName(BootProgress::getPrevious()));
    // cppcheck-suppress knownConditionTrueFalse ; only the ESP32 can fail to arm it
    if(!wdtEnabled) {
      Logger::get()->printf_P(PSTR("WDT enable failed!\r\n"));
      ResetHandler::restartMCU();
    }

    const uint32_t initResult = tasks.initTasks();
    const bool initSuccess = (initResult == 0U);
    Logger::get()->printf_P(PSTR("Init: %s\r\n"), Str::getStateStr(initSuccess));
    if(!initSuccess) {
      Logger::get()->printf_P(PSTR("  Code: "));
      Logger::get()->println(initResult, BIN);
      ResetHandler::restartMCU();
    }

    Logger::get()->printf_P(PSTR("Init time: %lums\r\n"), (millis() - initTime));
    Logger::get()->printf_P(PSTR("%s\r\nLoop starting...\r\n"), Str::getSectionSeparator());
    BootProgress::set(BootStage::Running);
    startupLed.stopTicker();
    roundTimer.resetTimer();
  }

  /// @brief One pass of the main loop: feed the watchdog, then run the tasks.
  /// @param tasks Task handler holding the node's task list.
  template<uint8_t taskNumber, bool fullRoundRobin>
  [[gnu::always_inline]] inline void runLoop(TaskHandler<taskNumber, fullRoundRobin>& tasks) {
    // cppcheck-suppress knownConditionTrueFalse ; only the ESP32 can fail to feed it
    if(!WdtHandler::resetWatchdog()) {
      Logger::get()->printf_P(PSTR("WDT reset failed!\r\n"));
    }
    (void)tasks.runTasks();
#ifdef ESP32
    taskYIELD();
#endif
  }
} // namespace AppBootstrap

#endif // ESP8266 || ESP32
