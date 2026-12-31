#pragma once
// How a time is made of the hardware watchdog's two stages. A stage lasts 2^n ticks, n at most 15; the
// first ends with an interrupt, the second, if nothing feeds until then, with the reset. The interrupt
// feeds a number of times itself, so that the time is a whole number of first stages and one second.

#include <stdint.h>

namespace Esp8266Pp::WdtRules {

  constexpr uint32_t longestStage = 15U;
  constexpr uint32_t shortestMs = 100U;
  constexpr uint32_t longestMs = 3600000U;

  struct Stages {
    uint8_t first;    // Exponents of the two stages' lengths.
    uint8_t second;
    uint32_t extends; // How many first stages the interrupt starts over.
  };

  /// @brief Milliseconds in ticks of 0.8192 ms: 2^16 cycles of the 80 MHz bus clock.
  constexpr uint32_t ticksOfMs(uint32_t ms) { return (ms * 625U + 256U) / 512U; }

  /// @brief What the chip starts with, 8.39 s, in which no interrupt has to feed.
  constexpr Stages bootStages = { 11U, 13U, 0U };

  /// @brief The stages for a time, which they meet to half a first stage, 7 ms. It is kept to
  /// [shortestMs, longestMs]; 0 stands for bootStages.
  constexpr Stages stagesFor(uint32_t ms) {
    if(ms == 0U) { return bootStages; }
    uint32_t kept = ms;
    if(kept < shortestMs) { kept = shortestMs; }
    if(kept > longestMs) { kept = longestMs; }
    const uint32_t ticks = ticksOfMs(kept);
    // With the interrupts locked only the second stage is left, so it is long: a quarter to a half of
    // the time. Not more, as it begins with recording the reset, which a late feed does not take back.
    uint8_t second = 0U;
    while((second < longestStage) && ((static_cast<uint32_t>(4U) << second) <= ticks)) { second++; }
    constexpr uint8_t first = 4U;
    const uint32_t half = static_cast<uint32_t>(1U) << (first - 1U);
    const uint32_t periods = (ticks - (static_cast<uint32_t>(1U) << second) + half) >> first;
    return { first, second, periods - 1U };
  }

} // namespace Esp8266Pp::WdtRules
