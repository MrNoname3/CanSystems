#include "BDDTest.h"
#include "esp8266PhyTime.hpp"

namespace {

  constexpr uint32_t halfPast5 = (5U << 12U) + 2048U;       // a period of 5.5 microseconds

} // namespace

bool test_to_cycles() {
  IT("turns microseconds into RTC cycles, 5 microseconds each without a calibration");
  IS_EQUAL(pm_usec2rtc(1000U, 0U), 200U);
  IS_EQUAL(pm_usec2rtc(5500U, halfPast5), 1000U);
  IS_TRUE(pm_usec2rtc_64(1000U, 0U) == 200U);
  IS_TRUE(pm_usec2rtc_64(5500U, halfPast5) == 1000U);
  IS_TRUE(pm_usec2rtc_64(5500000000ULL, halfPast5) == 1000000000ULL);
  END_IT
}

bool test_to_cycles_large() {
  IT("keeps to a time too long to shift up first, a little less precisely");
  IS_EQUAL(pm_usec2rtc(0xfffffU, halfPast5), 190650U);
  IS_EQUAL(pm_usec2rtc(0x100000U, halfPast5), (0x100000U / halfPast5) << 12U);
  constexpr uint64_t large = 1ULL << 52U;
  IS_TRUE(pm_usec2rtc_64(large - 1U, halfPast5) == ((large - 1U) << 12U) / halfPast5);
  IS_TRUE(pm_usec2rtc_64(large, halfPast5) == (large / halfPast5) << 12U);
  END_IT
}

bool test_to_microseconds() {
  IT("turns RTC cycles into microseconds, for a sleep of over a second too");
  IS_EQUAL(pm_rtc2usec(1000U, halfPast5), 5500U);
  IS_EQUAL(pm_rtc2usec(190000U, halfPast5), 1045000U);
  IS_EQUAL(pm_rtc2usec(10000000U, halfPast5), 55000000U);
  END_IT
}

int main() {
  test_to_cycles();
  test_to_cycles_large();
  test_to_microseconds();
  FINISH
}
