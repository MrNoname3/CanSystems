#pragma once

#include <stdint.h>

/// @brief The time arithmetic of esp8266MainTimer.cpp. FRC2 counts at 5 MHz, or at 312.5 kHz when
/// the slow clock is chosen. Everything is inlined, so that callers in IRAM do not reach into flash.

namespace Esp8266Main::TimerRules {

  // The longest times whose ticks stay below 2^31, half of FRC2's range, and the slow clock's.
  constexpr uint32_t maxMs = 428496U;
  constexpr uint32_t maxUs = 428496729U;
  constexpr uint32_t maxMsSlow = 6870947U;

  /// @brief Whether a tick count that wraps around has been reached.
  inline __attribute__((always_inline)) bool due(uint32_t expire, uint32_t now) { return static_cast<int32_t>(expire - now) < 1; }

  /// @brief FRC2 ticks of at most maxUs microseconds.
  inline __attribute__((always_inline)) uint32_t ticksOfUs(uint32_t us) { return us * 5U; }

  /// @brief Slow FRC2 ticks of at most maxMsSlow milliseconds, rounded down.
  inline __attribute__((always_inline)) uint32_t slowTicksOfMs(uint32_t ms) { return (ms * 625U) / 2U; }

}  // namespace Esp8266Main::TimerRules
