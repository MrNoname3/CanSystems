#include "BDDTest.h"
#include "esp8266PpWdtRules.hpp"

namespace Wdt = Esp8266Pp::WdtRules;

namespace {
  // The time the stages make, in nanoseconds, from the lengths rather than the code's own tick count.
  uint64_t lengthNs(const Wdt::Stages& stages) {
    const uint64_t first = static_cast<uint64_t>(1U) << stages.first;
    const uint64_t second = static_cast<uint64_t>(1U) << stages.second;
    return ((static_cast<uint64_t>(stages.extends) + 1U) * first + second) * 819200U;
  }

  bool meets(uint32_t ms) {
    const uint64_t wanted = static_cast<uint64_t>(ms) * 1000000U;
    const uint64_t made = lengthNs(Wdt::stagesFor(ms));
    return ((made > wanted) ? (made - wanted) : (wanted - made)) <= 7000000U;
  }
} // namespace

bool test_meets_every_time() {
  IT("meets every time from the shortest to the longest to 7 ms");
  for(uint32_t ms = Wdt::shortestMs; ms <= 70000U; ms++) { IS_TRUE(meets(ms)); }
  for(uint32_t ms = 70000U; ms <= Wdt::longestMs; ms += 997U) { IS_TRUE(meets(ms)); }
  IS_TRUE(meets(Wdt::longestMs));
  END_IT
}

bool test_keeps_the_limits() {
  IT("keeps a time outside the limits to the nearest one");
  IS_TRUE(lengthNs(Wdt::stagesFor(1U)) == lengthNs(Wdt::stagesFor(Wdt::shortestMs)));
  IS_TRUE(lengthNs(Wdt::stagesFor(0xffffffffU)) == lengthNs(Wdt::stagesFor(Wdt::longestMs)));
  END_IT
}

bool test_second_stage() {
  IT("gives the second stage a quarter to a half of the time, as far as the chip can");
  for(uint32_t ms = Wdt::shortestMs; ms <= 200000U; ms += 7U) {
    const Wdt::Stages stages = Wdt::stagesFor(ms);
    const uint32_t ticks = Wdt::ticksOfMs(ms);
    const uint32_t second = static_cast<uint32_t>(1U) << stages.second;
    IS_TRUE(stages.first <= Wdt::longestStage && stages.second <= Wdt::longestStage);
    IS_TRUE(second * 2U <= ticks);
    IS_TRUE(second * 4U > ticks || stages.second == Wdt::longestStage);
  }
  END_IT
}

bool test_boot_stages() {
  IT("takes 0 for the 8.39 s of the boot, which need no interrupt");
  const Wdt::Stages stages = Wdt::stagesFor(0U);
  IS_EQUAL(static_cast<uint32_t>(stages.first), 11U);
  IS_EQUAL(static_cast<uint32_t>(stages.second), 13U);
  IS_EQUAL(stages.extends, 0U);
  IS_TRUE(lengthNs(stages) == 8388608000U);
  END_IT
}

int main() {
  SUITE("WdtRules");
  test_meets_every_time();
  test_keeps_the_limits();
  test_second_stage();
  test_boot_stages();
  FINISH
}
