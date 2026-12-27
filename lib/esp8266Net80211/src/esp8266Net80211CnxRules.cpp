#include "esp8266Net80211CnxRules.hpp"

namespace Esp8266Net80211::CnxRules {

  uint32_t utility(uint8_t weights, int32_t rssi, int32_t trend, int32_t state, uint8_t boost) {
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

  int32_t choose(const uint32_t* utilities, const bool* bssidMatches, size_t count) {
    int32_t best = -1;
    uint32_t bestUtility = 0U;
    for(size_t i = 0U; i < count; i++) {
      if(bssidMatches[i]) { return static_cast<int32_t>(i); }
      if(utilities[i] > bestUtility) {
        bestUtility = utilities[i];
        best = static_cast<int32_t>(i);
      }
    }
    return best;
  }

  int32_t evict(const bool* free, const bool* current, const uint32_t* utilities, size_t count) {
    int32_t slot = -1;
    uint32_t least = UINT32_MAX;
    for(size_t i = 0U; i < count; i++) {
      if(free[i]) { return static_cast<int32_t>(i); }
      if(!current[i] && utilities[i] < least) {
        least = utilities[i];
        slot = static_cast<int32_t>(i);
      }
    }
    return slot;
  }

  int32_t insertPosition(const void* const* channels, size_t count, const void* channel) {
    if(count >= candidateSlots) { return -1; }
    if(count + 1U < candidateSlots) { return static_cast<int32_t>(count); }
    for(size_t i = 0U; i < count; i++) {
      if(channels[i] == channel) { return static_cast<int32_t>(i + 1U); }
    }
    return static_cast<int32_t>(count);
  }

  void updateRssi(int8_t& smoothed, int8_t& trend, int32_t rssi, bool average) {
    int32_t value = rssi;
    // Divisions by 16 round toward zero, as the SDK's do.
    if(average && smoothed != 0) { value = (rssi * 3 + smoothed * 13) / 16; }
    if(smoothed != 0) {
      const int8_t step = static_cast<int8_t>(static_cast<int8_t>(value) - smoothed);
      trend = (trend != 0) ? static_cast<int8_t>((trend * 10 + (value - smoothed) * 6) / 16) : step;
    }
    smoothed = static_cast<int8_t>(value);
  }

  int8_t nextStateMetric(int8_t state, int32_t delta, int32_t mode, bool current) {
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

  int8_t nextAge(int8_t age, int32_t delta, int32_t mode) {
    if(mode == metricAdd) { return static_cast<int8_t>(delta + age); }
    if(mode == metricSet) { return static_cast<int8_t>(delta); }
    return age;
  }

  uint8_t elementLength(const uint8_t* ie) {
    const size_t length = ie[1] + 2U;
    return (length <= elementSize) ? static_cast<uint8_t>(length) : 0U;
  }

} // namespace Esp8266Net80211::CnxRules
