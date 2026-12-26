#pragma once

#include <stdint.h>

/// @brief The arithmetic of the rate control in esp8266PpTrc.cpp, on plain values: when a peer's
/// schedule moves up or down and where a new peer starts. Everything is inlined, so that callers in
/// IRAM do not reach into flash.

namespace Esp8266Pp::RateRules {

  constexpr int8_t noRssi = 127;

  // clang-format off
  // The RSSI a rate needs before its margin counts; 0xff for the rates without one.
  inline constexpr uint8_t marginFloor[32] = {
    0xffU, 10U, 11U, 14U, 0xffU, 10U, 11U, 14U, 26U, 16U, 11U, 8U, 29U, 21U, 13U, 9U,
    8U, 11U, 13U, 16U, 21U, 26U, 29U, 33U, 8U, 11U, 13U, 16U, 21U, 26U, 29U, 33U,
  };
  // clang-format on

  /// @brief The ticks from then to now, across a wrap of the clock too.
  inline __attribute__((always_inline)) uint32_t since(uint32_t now, uint32_t then) { return now - then; }

  /// @brief An RSSI sample folded a quarter into the running average; the first one starts it.
  inline __attribute__((always_inline)) int8_t smoothed(int8_t average, int8_t sample) {
    if(average == noRssi) { return sample; }
    const int32_t sum = (static_cast<int32_t>(sample) + (3 * static_cast<int32_t>(average))) * 4;
    return static_cast<int8_t>(sum / 16);
  }

  /// @brief Half the RSSI above the rate's floor, scaled by three, at most 32.
  inline __attribute__((always_inline)) uint32_t rssiMargin(uint32_t rssi, uint32_t rate) {
    uint32_t margin = rssi;
    if(rate < 32U && marginFloor[rate] != 0xffU) {
      const uint32_t floor = marginFloor[rate];
      margin = (rssi <= floor || rssi == 0xffU) ? 0U : (((rssi - floor) >> 1U) * 3U) & 0xffU;
    }
    return margin > 32U ? 32U : margin;
  }

  /// @brief Whether the averaged success (of 128) clears what a schedule with this threshold needs
  /// to move up.
  inline __attribute__((always_inline)) bool clearsRaise(uint32_t average, uint32_t threshold, uint32_t margin) {
    if(threshold == 0U) { return 90U - margin < average; }
    if(threshold <= 64U) { return 100U - margin < average; }
    return 110U - margin < average && threshold - margin + 2U < average;
  }

  /// @brief Whether a success share (of 128) is less than a schedule with this threshold needs to
  /// stay.
  inline __attribute__((always_inline)) bool fallsShort(uint32_t success, uint32_t threshold, uint32_t margin) {
    return static_cast<int32_t>(success) < static_cast<int32_t>(threshold) - static_cast<int32_t>(margin);
  }

  constexpr uint32_t initialProbeInterval = 500000U;
  constexpr uint32_t longestProbeInterval = 4000000U;
  constexpr uint32_t probeHold = 2000000U;

  /// @brief The microseconds to wait before the next move up, after a move down: twice as long when a
  /// move up did not last probeHold, the initial interval after any other.
  /// @param raised whether the last move before was up.
  /// @param held how long ago it was.
  inline __attribute__((always_inline)) uint32_t intervalAfterLowering(uint32_t interval, bool raised, uint32_t held) {
    if(!raised || held >= probeHold) { return initialProbeInterval; }
    return interval * 2U < longestProbeInterval ? interval * 2U : longestProbeInterval;
  }

  /// @brief The success average a schedule starts with, from its threshold and first measurement.
  inline __attribute__((always_inline)) uint8_t firstAverage(uint32_t threshold, uint32_t success) {
    const uint32_t start = ((threshold * 3U + 128U) >> 2U) & 0xffU;
    return static_cast<uint8_t>(start < success ? (success + start) >> 1U : start);
  }

  /// @brief The place a new peer starts at: further down the table the weaker its margin.
  constexpr uint32_t startIndex(uint32_t margin, uint32_t ht) {
    const int32_t signedMargin = static_cast<int32_t>(margin);
    uint32_t index = 0U;
    if(signedMargin < 12) {
      index = 10U;
    } else if(signedMargin <= 16) {
      index = 5U;
    } else if(signedMargin <= 21) {
      index = 3U;
    } else if(signedMargin < 30) {
      index = 2U;
    }
    if(ht != 0U && index >= 8U) { index = 7U; }
    return index;
  }

}  // namespace Esp8266Pp::RateRules
