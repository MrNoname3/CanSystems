#include "BDDTest.h"
#include "esp8266PhyState.hpp"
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

bool test_at_channel() {
  IT("finds a channel's value between the four it was measured on, by their distance in MHz");
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(1U, 10, 20, 40, 84), 10);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(3U, 10, 20, 40, 84), 14);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(6U, 10, 20, 40, 84), 20);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(9U, 10, 20, 40, 84), 32);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(11U, 10, 20, 40, 84), 40);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(12U, 10, 20, 40, 84), 50);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(13U, 10, 20, 40, 84), 60);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(14U, 10, 20, 40, 84), 84);
  END_IT
}

bool test_at_channel_falling() {
  IT("rounds a falling value towards the lower channel's");
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(2U, 10, 7, 7, 7), 10);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(3U, 10, 7, 7, 7), 9);
  IS_EQUAL(Esp8266Phy::atChannel<int8_t>(12U, 0, 0, 0, -10), -2);
  END_IT
}

bool test_limited() {
  IT("limits a value to a range");
  IS_EQUAL(Esp8266Phy::limited(-393, -392, -340), -392);
  IS_EQUAL(Esp8266Phy::limited(-392, -392, -340), -392);
  IS_EQUAL(Esp8266Phy::limited(-350, -392, -340), -350);
  IS_EQUAL(Esp8266Phy::limited(0, -392, -340), -340);
  END_IT
}

bool test_channel_frequency() {
  IT("knows the channels' frequencies, 14's apart from the others");
  IS_EQUAL(Esp8266Phy::channelFrequency(1U), 2412U);
  IS_EQUAL(Esp8266Phy::channelFrequency(13U), 2472U);
  IS_EQUAL(Esp8266Phy::channelFrequency(14U), 2484U);
  IS_EQUAL(Esp8266Phy::channelFrequency(0U), 2484U);
  END_IT
}

bool test_pll_divider() {
  IT("divides 4/3 of the frequency by the crystal's, less 32, in 16 fractional bits");
  IS_EQUAL(Esp8266Phy::pllDivider(2412U, 0, 0U), 0x306666U);
  IS_EQUAL(Esp8266Phy::pllDivider(2437U, 0, 1U), 0x5cf96fU);
  IS_EQUAL(Esp8266Phy::pllDivider(2447U, 0, 1U), 0x5d7cb7U);
  IS_EQUAL(Esp8266Phy::pllDivider(2484U, 0, 1U), 0x5f6276U);
  IS_EQUAL(Esp8266Phy::pllDivider(2412U, 0, 2U), 0x660000U);
  IS_EQUAL(Esp8266Phy::pllDivider(2412U, 1024, 1U), Esp8266Phy::pllDivider(2413U, 0, 1U));
  IS_EQUAL(Esp8266Phy::pllDivider(2412U, -300, 2U), 0x660000U - 1067U);
  END_IT
}

bool test_carrier_ratio() {
  IT("gives the carrier's ratio, rounded but for channel 14");
  IS_EQUAL(Esp8266Phy::carrierRatio(1U), 21737U);
  IS_EQUAL(Esp8266Phy::carrierRatio(7U), 21470U);
  IS_EQUAL(Esp8266Phy::carrierRatio(13U), 21209U);
  IS_EQUAL(Esp8266Phy::carrierRatio(14U), 21106U);
  END_IT
}

int main() {
  test_to_cycles();
  test_to_cycles_large();
  test_to_microseconds();
  test_at_channel();
  test_at_channel_falling();
  test_limited();
  test_channel_frequency();
  test_pll_divider();
  test_carrier_ratio();
  FINISH
}
