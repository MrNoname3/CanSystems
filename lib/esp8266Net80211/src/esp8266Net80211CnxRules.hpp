#pragma once

#include <stddef.h>
#include <stdint.h>

// The decisions of the SDK's connection manager (libnet80211 wl_cnx.o) that need no platform:
// how a candidate access point is weighed, chosen and evicted, how its signal and state metrics
// move, and what the candidate keeps of the beacon. esp8266Net80211Cnx.cpp is the glue.
namespace Esp8266Net80211::CnxRules {

  /// @brief The candidates the connection manager keeps at most.
  constexpr size_t candidateSlots = 3U;

  /// @brief Weights of utility(): the state metric, the signal, a moving signal, a boost.
  constexpr uint8_t weighState = 1U;
  constexpr uint8_t weighSignal = 2U;
  constexpr uint8_t weighTrend = 4U;
  constexpr uint8_t weighBoost = 8U;
  constexpr uint8_t weighAll = 0x0fU;

  /// @brief What a candidate is worth, compared unsigned: the state metric times the (negative)
  ///        signal, so of two candidates the one nearer zero, the stronger one, is worth more.
  uint32_t utility(uint8_t weights, int32_t rssi, int32_t trend, int32_t state, uint8_t boost);

  /// @brief The candidate to connect to: the one with the configured BSSID when there is one,
  ///        else the one worth most, never one worth 0.
  /// @return its index in the list, or -1.
  int32_t choose(const uint32_t* utilities, const bool* bssidMatches, size_t count);

  /// @brief The slot for a new candidate: the first free one, else the one worth least that is
  ///        not the current one.
  /// @return its index, or -1 when every slot is the current one or worth the most there is.
  int32_t evict(const bool* free, const bool* current, const uint32_t* utilities, size_t count);

  /// @brief Where a new candidate goes in the list: at its end while there is room for two more,
  ///        else right after the first one on its channel.
  /// @return its position, or -1 when the list is full.
  int32_t insertPosition(const void* const* channels, size_t count, const void* channel);

  /// @brief Moves a candidate's smoothed signal and its trend on a new reading.
  /// @param average whether the reading is averaged in or taken as it is.
  void updateRssi(int8_t& smoothed, int8_t& trend, int32_t rssi, bool average);

  /// @brief The noise floor signal strengths are counted from, in dBm.
  constexpr int32_t noiseFloor = -96;

  /// @brief A signal in dBm as the dB over the noise floor that rate control starts a peer from, 0
  ///        for one at or below it.
  constexpr uint32_t signalOverNoise(int32_t dbm) { return dbm > noiseFloor ? static_cast<uint32_t>(dbm - noiseFloor) : 0U; }

  /// @brief Modes of nextStateMetric() and nextAge().
  constexpr int32_t metricSet = 0;
  constexpr int32_t metricAdd = 1;

  /// @brief A candidate's state metric after a change, kept in 0..10, the current one's in 0..15.
  int8_t nextStateMetric(int8_t state, int32_t delta, int32_t mode, bool current);

  /// @brief A candidate's age after a change.
  int8_t nextAge(int8_t age, int32_t delta, int32_t mode);

  /// @brief The field a candidate keeps a WPA or RSN element in.
  constexpr size_t elementSize = 32U;

  /// @brief How much of a WPA or RSN element the candidate keeps: all of it, or nothing when it
  ///        does not fit.
  uint8_t elementLength(const uint8_t* ie);

} // namespace Esp8266Net80211::CnxRules
