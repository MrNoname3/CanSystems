#include "esp8266PhyApi.hpp"
#include "esp8266PhyTime.hpp"

namespace {

  constexpr uint32_t fractionBits = 12U;
  constexpr uint32_t defaultPeriod = 5U;

  // Shifts first where the shift fits, for the better precision.
  template<typename T>
  T toCycles(T microseconds, uint32_t calibration) {
    if(calibration == 0U) { return microseconds / defaultPeriod; }
    if(microseconds > (static_cast<T>(~static_cast<T>(0U)) >> fractionBits)) { return (microseconds / calibration) << fractionBits; }
    return (microseconds << fractionBits) / calibration;
  }

}  // namespace

extern "C" {

uint32_t pm_usec2rtc(uint32_t microseconds, uint32_t calibration) { return toCycles<uint32_t>(microseconds, calibration); }

uint64_t pm_usec2rtc_64(uint64_t microseconds, uint32_t calibration) { return toCycles<uint64_t>(microseconds, calibration); }

uint32_t pm_rtc2usec(uint32_t ticks, uint32_t calibration) { return static_cast<uint32_t>((static_cast<uint64_t>(ticks) * calibration) >> fractionBits); }

}  // extern "C"
