#include "BDDTest.h"
#include "esp8266PpRateRules.hpp"

namespace Rate = Esp8266Pp::RateRules;

bool test_since_wraps() {
  IT("measures time across a wrap of the clock");
  IS_EQUAL(Rate::since(150U, 100U), 50U);
  IS_EQUAL(Rate::since(20U, 0xfffffff0U), 36U);
  IS_EQUAL(Rate::since(0U, 0xffffffffU), 1U);
  IS_EQUAL(Rate::since(7U, 7U), 0U);
  END_IT
}

bool test_smoothed() {
  IT("starts the RSSI average at the first sample and folds later ones in by a quarter");
  IS_EQUAL(static_cast<int32_t>(Rate::smoothed(Rate::noRssi, 40)), 40);
  IS_EQUAL(static_cast<int32_t>(Rate::smoothed(40, 20)), 35);
  IS_EQUAL(static_cast<int32_t>(Rate::smoothed(-40, -20)), -35);
  int8_t average = 10;
  for(int32_t i = 0; i < 40; i++) { average = Rate::smoothed(average, 60); }
  IS_TRUE(average > 55 && average <= 60);
  END_IT
}

bool test_margin() {
  IT("gives a rate no margin at its floor, a growing one above, and never more than 32");
  for(uint32_t rate = 0U; rate < 32U; rate++) {
    const uint32_t floor = Rate::marginFloor[rate];
    if(floor == 0xffU) { continue; }
    IS_EQUAL(Rate::rssiMargin(floor, rate), 0U);
    IS_EQUAL(Rate::rssiMargin(floor + 2U, rate), 3U);
    uint32_t last = 0U;
    for(uint32_t rssi = 0U; rssi < 120U; rssi++) {
      const uint32_t margin = Rate::rssiMargin(rssi, rate);
      IS_TRUE(margin >= last && margin <= 32U);
      last = margin;
    }
    IS_EQUAL(last, 32U);
  }
  IS_EQUAL(Rate::rssiMargin(0xffU, 11U), 0U);                 // no sample
  IS_EQUAL(Rate::rssiMargin(20U, 0U), 20U);                   // 1 Mbit/s has no floor
  IS_EQUAL(Rate::rssiMargin(200U, 40U), 32U);
  END_IT
}

bool test_raise() {
  IT("asks a success average above the threshold's bar to move up, less with a margin");
  IS_FALSE(Rate::clearsRaise(90U, 0U, 0U));
  IS_TRUE(Rate::clearsRaise(91U, 0U, 0U));
  IS_TRUE(Rate::clearsRaise(75U, 0U, 16U));
  IS_FALSE(Rate::clearsRaise(100U, 0x40U, 0U));
  IS_TRUE(Rate::clearsRaise(101U, 0x40U, 0U));
  IS_FALSE(Rate::clearsRaise(110U, 0x65U, 0U));
  IS_TRUE(Rate::clearsRaise(111U, 0x65U, 0U));
  IS_FALSE(Rate::clearsRaise(116U, 0x72U, 0U));               // the threshold itself is higher here
  IS_TRUE(Rate::clearsRaise(117U, 0x72U, 0U));
  END_IT
}

bool test_falls_short() {
  IT("lets a schedule stay from its threshold up, and lower by the margin");
  IS_TRUE(Rate::fallsShort(0x71U, 0x72U, 0U));
  IS_FALSE(Rate::fallsShort(0x72U, 0x72U, 0U));
  IS_TRUE(Rate::fallsShort(0x61U, 0x72U, 16U));
  IS_FALSE(Rate::fallsShort(0x62U, 0x72U, 16U));
  IS_FALSE(Rate::fallsShort(0U, 0U, 0U));                     // the slowest place has no threshold
  IS_FALSE(Rate::fallsShort(0U, 8U, 16U));                    // a margin past the threshold
  END_IT
}

bool test_interval_after_lowering() {
  IT("waits longer after each move up that does not last, up to a bound, and starts over after one that did");
  uint32_t interval = Rate::initialProbeInterval;
  interval = Rate::intervalAfterLowering(interval, true, 100000U);
  IS_EQUAL(interval, 2U * Rate::initialProbeInterval);
  interval = Rate::intervalAfterLowering(interval, true, Rate::probeHold - 1U);
  IS_EQUAL(interval, 4U * Rate::initialProbeInterval);
  for(int32_t i = 0; i < 5; i++) { interval = Rate::intervalAfterLowering(interval, true, 100000U); }
  IS_EQUAL(interval, Rate::longestProbeInterval);
  IS_EQUAL(Rate::intervalAfterLowering(interval, true, Rate::probeHold), Rate::initialProbeInterval);
  IS_EQUAL(Rate::intervalAfterLowering(interval, false, 100000U), Rate::initialProbeInterval);
  END_IT
}

bool test_first_average() {
  IT("starts the average at the threshold's share, or halfway to a better measurement");
  IS_EQUAL(static_cast<int32_t>(Rate::firstAverage(0x40U, 0U)), 80);
  IS_EQUAL(static_cast<int32_t>(Rate::firstAverage(0x40U, 128U)), 104);
  IS_EQUAL(static_cast<int32_t>(Rate::firstAverage(0U, 128U)), 80);
  IS_EQUAL(static_cast<int32_t>(Rate::firstAverage(0x72U, 128U)), 122);
  END_IT
}

bool test_start_index() {
  IT("starts a weaker peer slower, inside its table");
  for(uint32_t ht = 0U; ht < 2U; ht++) {
    uint32_t last = 11U;
    for(uint32_t margin = 0U; margin < 60U; margin++) {
      const uint32_t index = Rate::startIndex(margin, ht);
      IS_TRUE(index <= last && index <= (ht != 0U ? 7U : 10U));
      last = index;
    }
    IS_EQUAL(last, 0U);
  }
  IS_EQUAL(Rate::startIndex(11U, 0U), 10U);
  IS_EQUAL(Rate::startIndex(11U, 1U), 7U);
  END_IT
}

bool test_start_index_borders() {
  IT("starts a peer further down the rate table the weaker its margin, never below the HT rates' end");
  const uint32_t margins[] = { static_cast<uint32_t>(-5), 11U, 12U, 16U, 17U, 21U, 22U, 29U, 30U, 60U };
  const uint32_t places[] = { 10U, 10U, 5U, 5U, 3U, 3U, 2U, 2U, 0U, 0U };
  for(uint32_t i = 0U; i < 10U; i++) {
    IS_EQUAL(Esp8266Pp::RateRules::startIndex(margins[i], 0U), places[i]);
    IS_EQUAL(Esp8266Pp::RateRules::startIndex(margins[i], 1U), places[i] == 10U ? 7U : places[i]);
  }
  END_IT
}

int main() {
  SUITE("RateRules");
  test_since_wraps();
  test_smoothed();
  test_margin();
  test_raise();
  test_falls_short();
  test_interval_after_lowering();
  test_first_average();
  test_start_index();
  test_start_index_borders();
  FINISH
}
