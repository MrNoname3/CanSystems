#include "wifiSecurityNet80211Cnx.hpp"

#include <string.h>

namespace WifiSecurity::Net80211Cnx {

  uint32_t utility(uint8_t weights, int rssi, int trend, int state, uint8_t boost) {
    int32_t value = 0;
    if((weights & weighState) != 0U) {
      value = state;
      if((weights & weighSignal) != 0U) { value *= rssi; }
    } else if((weights & weighSignal) != 0U) {
      value = rssi;
    }
    if((weights & weighTrend) != 0U && value != 0 && trend != 0) { value += 2; }
    if((weights & weighBoost) != 0U && boost != 0U) { value = static_cast<int32_t>(static_cast<uint32_t>(value) << 1U); }
    return static_cast<uint32_t>(value);
  }

  int choose(const uint32_t* utilities, const bool* bssidMatches, size_t count) {
    int best = -1;
    uint32_t bestUtility = 0U;
    for(size_t i = 0U; i < count; i++) {
      if(bssidMatches[i]) { return static_cast<int>(i); }
      if(utilities[i] > bestUtility) {
        bestUtility = utilities[i];
        best = static_cast<int>(i);
      }
    }
    return best;
  }

  int evict(const bool* free, const bool* current, const uint32_t* utilities, size_t count) {
    int slot = -1;
    uint32_t least = UINT32_MAX;
    for(size_t i = 0U; i < count; i++) {
      if(free[i]) { return static_cast<int>(i); }
      if(!current[i] && utilities[i] < least) {
        least = utilities[i];
        slot = static_cast<int>(i);
      }
    }
    return slot;
  }

  int insertPosition(const void* const* channels, size_t count, const void* channel) {
    if(count >= candidateSlots) { return -1; }
    if(count + 1U < candidateSlots) { return static_cast<int>(count); }
    for(size_t i = 0U; i < count; i++) {
      if(channels[i] == channel) { return static_cast<int>(i + 1U); }
    }
    return static_cast<int>(count);
  }

  void updateRssi(int8_t& smoothed, int8_t& trend, int rssi, bool average) {
    int value = rssi;
    // Divisions by 16 round toward zero, as the SDK's do.
    if(average && smoothed != 0) { value = (rssi * 3 + smoothed * 13) / 16; }
    if(smoothed != 0) {
      const int8_t step = static_cast<int8_t>(static_cast<int8_t>(value) - smoothed);
      trend = (trend != 0) ? static_cast<int8_t>((trend * 10 + (value - smoothed) * 6) / 16) : step;
    }
    smoothed = static_cast<int8_t>(value);
  }

  int8_t nextStateMetric(int8_t state, int delta, int mode, bool current) {
    int8_t value = state;
    if(mode == metricAdd) {
      value = static_cast<int8_t>(delta + state);
    } else if(mode == metricSet) {
      value = static_cast<int8_t>(delta);
    }
    const int8_t ceiling = current ? 15 : 10;
    if(value < 0) { return 0; }
    return (value > ceiling) ? ceiling : value;
  }

  int8_t nextAge(int8_t age, int delta, int mode) {
    if(mode == metricAdd) { return static_cast<int8_t>(delta + age); }
    if(mode == metricSet) { return static_cast<int8_t>(delta); }
    return age;
  }

  uint8_t elementLength(const uint8_t* ie) {
    const size_t length = ie[1] + 2U;
    return (length <= elementSize) ? static_cast<uint8_t>(length) : 0U;
  }

  bool stationElementsFit(const uint8_t* elements, size_t length) {
    constexpr uint8_t ieRsn = 48U;
    constexpr uint8_t ieVendor = 221U;
    constexpr uint8_t wpaType[4] = { 0x00U, 0x50U, 0xf2U, 0x01U };
    size_t at = 0U;
    while(at + 2U <= length) {
      const uint8_t* const ie = elements + at;
      const size_t size = ie[1] + 2U;
      if(at + size > length) { return true; }
      const bool wpa = ie[0] == ieVendor && ie[1] > 3U && memcmp(ie + 2, wpaType, sizeof(wpaType)) == 0;
      if((ie[0] == ieRsn || wpa) && size > stationElementMax) { return false; }
      at += size;
    }
    return true;
  }

  bool takenFor11b(const uint8_t* rates) {
    constexpr uint8_t rates11b[] = { 2U, 4U, 11U, 22U };
    const size_t count = rates[0];
    if(count > 4U) { return false; }
    for(size_t i = 0U; i < count; i++) {
      bool found = false;
      for(const uint8_t rate : rates11b) {
        // cppcheck-suppress useStlAlgorithm ; the loop is shorter than std::any_of here
        if((rates[1U + i] & 0x7fU) == rate) { found = true; }
      }
      if(!found) { return false; }
    }
    return true;
  }

} // namespace WifiSecurity::Net80211Cnx
