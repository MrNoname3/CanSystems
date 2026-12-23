#pragma once

#include <stddef.h>
#include <stdint.h>

// The decisions of the SDK's connection manager (libnet80211 wl_cnx.o) that need no platform:
// how a candidate access point is weighed, chosen and evicted, how its signal and state metrics
// move, and what the candidate keeps of the beacon. wifiSecurityCnx.cpp is the glue.
namespace WifiSecurity::Net80211Cnx {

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
  uint32_t utility(uint8_t weights, int rssi, int trend, int state, uint8_t boost);

  /// @brief The candidate to connect to: the one with the configured BSSID when there is one,
  ///        else the one worth most, never one worth 0.
  /// @return its index in the list, or -1.
  int choose(const uint32_t* utilities, const bool* bssidMatches, size_t count);

  /// @brief The slot for a new candidate: the first free one, else the one worth least that is
  ///        not the current one.
  /// @return its index, or -1 when every slot is the current one or worth the most there is.
  int evict(const bool* free, const bool* current, const uint32_t* utilities, size_t count);

  /// @brief Where a new candidate goes in the list: at its end while there is room for two more,
  ///        else right after the first one on its channel.
  /// @return its position, or -1 when the list is full.
  int insertPosition(const void* const* channels, size_t count, const void* channel);

  /// @brief Moves a candidate's smoothed signal and its trend on a new reading.
  /// @param average whether the reading is averaged in or taken as it is.
  void updateRssi(int8_t& smoothed, int8_t& trend, int rssi, bool average);

  /// @brief Modes of nextStateMetric() and nextAge().
  constexpr int metricSet = 0;
  constexpr int metricAdd = 1;

  /// @brief A candidate's state metric after a change, kept in 0..10, the current one's in 0..15.
  int8_t nextStateMetric(int8_t state, int delta, int mode, bool current);

  /// @brief A candidate's age after a change.
  int8_t nextAge(int8_t age, int delta, int mode);

  /// @brief The field a candidate keeps a WPA or RSN element in.
  constexpr size_t elementSize = 32U;

  /// @brief How much of a WPA or RSN element the candidate keeps: all of it, or nothing when it
  ///        does not fit.
  uint8_t elementLength(const uint8_t* ie);

  /// @brief The longest RSN or WPA element of a (re)association request the soft AP's copy into the
  ///        station's node holds before it reaches the node's pointers.
  constexpr size_t stationElementMax = 0x78U - 0x25U;

  /// @brief Whether every RSN and WPA element among a (re)association request's elements fits
  ///        stationElementMax; an element running past the frame is left to the request's parser.
  bool stationElementsFit(const uint8_t* elements, size_t length);

  /// @brief Whether the connection manager takes an access point for an 802.11b one, as the SDK
  ///        decides it: the rates element's ID read as the count of rates and its length byte as
  ///        the one rate, so a length of 2, 4, 11 or 22.
  bool takenFor11b(const uint8_t* rates);

} // namespace WifiSecurity::Net80211Cnx
