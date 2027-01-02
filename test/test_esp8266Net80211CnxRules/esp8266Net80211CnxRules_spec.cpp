#include <vector>

#include "BDDTest.h"
#include "esp8266Net80211CnxRules.hpp"

namespace {

  namespace Cnx = Esp8266Net80211::CnxRules;
  using Bytes = std::vector<uint8_t>;

  Bytes element(uint8_t id, const Bytes& body) {
    Bytes b = { id, static_cast<uint8_t>(body.size()) };
    b.insert(b.end(), body.begin(), body.end());
    return b;
  }

  uint32_t asUnsigned(int32_t value) { return static_cast<uint32_t>(value); }

} // namespace

bool test_utility() {
  IT("weighs a candidate by its state metric times its signal, with the trend and the boost");
  IS_EQUAL(Cnx::utility(Cnx::weighAll, -60, 0, 10, 0), asUnsigned(-600));
  IS_TRUE(Cnx::utility(Cnx::weighAll, -40, 0, 10, 0) > Cnx::utility(Cnx::weighAll, -60, 0, 10, 0));
  IS_EQUAL(Cnx::utility(Cnx::weighAll, -60, 3, 10, 0), asUnsigned(-598));
  IS_EQUAL(Cnx::utility(Cnx::weighAll, -60, 0, 10, 1), asUnsigned(-1200));
  IS_EQUAL(Cnx::utility(Cnx::weighState, -60, 0, 10, 0), 10U);
  IS_EQUAL(Cnx::utility(Cnx::weighSignal, -60, 0, 10, 0), asUnsigned(-60));
  IS_EQUAL(Cnx::utility(0U, -60, 3, 10, 1), 0U);
  IS_EQUAL(Cnx::utility(Cnx::weighAll, -60, 3, 0, 0), 0U);
  END_IT
}

bool test_choose() {
  IT("chooses the candidate with the configured BSSID, else the one worth most, never one worth 0");
  const uint32_t utilities[3] = { asUnsigned(-800), asUnsigned(-400), 0U };
  const bool none[3] = { false, false, false };
  IS_EQUAL(Cnx::choose(utilities, none, 3U), 1);
  const bool third[3] = { false, false, true };
  IS_EQUAL(Cnx::choose(utilities, third, 3U), 2);
  const uint32_t zeros[2] = { 0U, 0U };
  IS_EQUAL(Cnx::choose(zeros, none, 2U), -1);
  IS_EQUAL(Cnx::choose(utilities, none, 0U), -1);
  END_IT
}

bool test_evict() {
  IT("takes a free slot first, else the one worth least that is not current, else none");
  const uint32_t utilities[3] = { 50U, 20U, 10U };
  const bool secondFree[3] = { false, true, false };
  const bool noneCurrent[3] = { false, false, false };
  IS_EQUAL(Cnx::evict(secondFree, noneCurrent, utilities, 3U), 1);
  const bool noneFree[3] = { false, false, false };
  IS_EQUAL(Cnx::evict(noneFree, noneCurrent, utilities, 3U), 2);
  const bool thirdCurrent[3] = { false, false, true };
  IS_EQUAL(Cnx::evict(noneFree, thirdCurrent, utilities, 3U), 1);
  const uint32_t most[3] = { UINT32_MAX, UINT32_MAX, 10U };
  IS_EQUAL(Cnx::evict(noneFree, thirdCurrent, most, 3U), -1);
  END_IT
}

bool test_insert_position() {
  IT("appends a candidate while there is room, then puts it after the first one on its channel");
  const int32_t a = 0;
  const int32_t b = 0;
  const int32_t c = 0;
  const void* channels[3] = { &a, &b, nullptr };
  IS_EQUAL(Cnx::insertPosition(channels, 0U, &c), 0);
  IS_EQUAL(Cnx::insertPosition(channels, 1U, &c), 1);
  IS_EQUAL(Cnx::insertPosition(channels, 2U, &a), 1);
  IS_EQUAL(Cnx::insertPosition(channels, 2U, &b), 2);
  IS_EQUAL(Cnx::insertPosition(channels, 2U, &c), 2);
  IS_EQUAL(Cnx::insertPosition(channels, 3U, &c), -1);
  END_IT
}

bool test_rssi() {
  IT("smooths a candidate's signal and follows its trend");
  int8_t smoothed = 0;
  int8_t trend = 0;
  Cnx::updateRssi(smoothed, trend, -60, true);
  IS_EQUAL(smoothed, -60);
  IS_EQUAL(trend, 0);
  Cnx::updateRssi(smoothed, trend, -40, true);
  IS_EQUAL(smoothed, -56);
  IS_EQUAL(trend, 4);
  Cnx::updateRssi(smoothed, trend, -40, true);
  IS_EQUAL(smoothed, -53);
  IS_EQUAL(trend, 3);
  Cnx::updateRssi(smoothed, trend, -70, false);
  IS_EQUAL(smoothed, -70);
  IS_EQUAL(trend, -4);
  END_IT
}

bool test_signal_over_noise() {
  IT("counts a signal from the noise floor, never below it");
  IS_EQUAL(Cnx::signalOverNoise(-46), 50U);
  IS_EQUAL(Cnx::signalOverNoise(-95), 1U);
  IS_EQUAL(Cnx::signalOverNoise(-96), 0U);
  IS_EQUAL(Cnx::signalOverNoise(-128), 0U);
  IS_EQUAL(Cnx::signalOverNoise(0), 96U);
  END_IT
}

bool test_state_metric() {
  IT("keeps the state metric in 0..10, the current candidate's in 0..15");
  IS_EQUAL(Cnx::nextStateMetric(5, 12, Cnx::metricSet, false), 10);
  IS_EQUAL(Cnx::nextStateMetric(5, 12, Cnx::metricSet, true), 12);
  IS_EQUAL(Cnx::nextStateMetric(14, 3, Cnx::metricAdd, true), 15);
  IS_EQUAL(Cnx::nextStateMetric(2, -3, Cnx::metricAdd, false), 0);
  IS_EQUAL(Cnx::nextStateMetric(7, -3, Cnx::metricAdd, false), 4);
  IS_EQUAL(Cnx::nextStateMetric(12, 3, 2, false), 10);
  IS_EQUAL(Cnx::nextAge(4, 5, Cnx::metricSet), 5);
  IS_EQUAL(Cnx::nextAge(4, -4, Cnx::metricAdd), 0);
  IS_EQUAL(Cnx::nextAge(4, 9, 2), 4);
  END_IT
}

bool test_element_length() {
  IT("keeps a WPA or RSN element only when it fits the candidate's 32 bytes");
  IS_EQUAL(Cnx::elementLength(element(48, Bytes(0, 0)).data()), 2U);
  IS_EQUAL(Cnx::elementLength(element(48, Bytes(30, 0)).data()), 32U);
  IS_EQUAL(Cnx::elementLength(element(48, Bytes(31, 0)).data()), 0U);
  IS_EQUAL(Cnx::elementLength(element(48, Bytes(255, 0)).data()), 0U);
  END_IT
}

bool test_weights() {
  IT("counts a trend and a boost only when they are weighed");
  IS_EQUAL(Cnx::utility(Cnx::weighState, -60, 3, 10, 1), 10U);
  END_IT
}

bool test_insert_first() {
  IT("appends the second candidate although it shares the first one's channel");
  const int32_t a = 0;
  const int32_t b = 0;
  const void* channels[3] = { &a, &b, nullptr };
  IS_EQUAL(Cnx::insertPosition(channels, 1U, &a), 1);
  IS_EQUAL(Cnx::insertPosition(channels, 0U, &a), 0);
  IS_EQUAL(Cnx::nextAge(3, 2, Cnx::metricAdd), 5);
  END_IT
}

int main() {
  test_utility();
  test_choose();
  test_evict();
  test_insert_position();
  test_rssi();
  test_signal_over_noise();
  test_state_metric();
  test_element_length();
  test_weights();
  test_insert_first();
  FINISH
}
