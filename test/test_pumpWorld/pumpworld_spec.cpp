// The real PumpControl through simulated days of random commands, flow and loop pauses. The observer
// sees what somebody beside the pump would: how long it ran at which power on which channel, and the
// errors reported. Every irrigation has a power of its own, which is what tells them apart.
// Every run is the same: a failure names the seed and the step it is reached at.
#include "pumpControl.hpp"
#include "Arduino.h"
#include "Wire.h"
#include "BDDTest.h"
#include <map>
#include <stdio.h>

namespace {
  constexpr uint8_t pwmPin = 5U;
  constexpr uint8_t flowPin = 3U;
  constexpr uint8_t currentPin = 7U;
  constexpr uint8_t errQueueFull = 1U << 6U;
  constexpr uint32_t minuteMs = 60000U;

  uint32_t state = 1U;
  uint32_t random32() {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return state;
  }
  bool onceIn(uint32_t steps) { return (random32() % steps) == 0U; }

  /// @brief One irrigation asked for, and what came of it.
  struct Asked {
    uint8_t channel = 0U;
    uint32_t owedMs = 0U;             // How long it is to run, all its rounds together.
    uint32_t rounds = 0U;
    uint32_t ranMs = 0U;
    bool given = true;                // Cleared when something said it need not finish.
  };

  std::map<uint8_t, Asked> asked;     // By power.
  uint32_t errors = 0U;               // Every code reported, together.

  void onError(uint8_t code) { errors |= code; }

  void ask(PumpControl& pump, uint8_t power) {
    Asked one;
    one.channel = static_cast<uint8_t>(random32() % 4U);
    const uint8_t minutes = static_cast<uint8_t>(random32() % 4U);
    one.rounds = 1U + (random32() % 3U);
    one.owedMs = minutes * minuteMs * one.rounds;
    asked[power] = one;
    pump.createIrrigation(one.channel, minutes, true, false, power, static_cast<uint8_t>(one.rounds - 1U));
  }

  /// @brief Lives through one world.
  /// @return The rule broken, or `nullptr`.
  const char* live(uint32_t seed, uint32_t steps, uint32_t& finished) {
    state = (seed * 2654435761U) + 1U;
    asked.clear();
    errors = 0U;
    Wire.reset();
    setAnalogReadValue(512U);
    uint32_t now = 0xFFFF0000U * (seed % 2U);                       // Every other world starts just before millis() wraps.
    setFakeMillis(now);
    PCF8574 pcf(5000U, 0x27U);
    (void)pcf.init();
    RgbLedWrapper led(1U, 6U);
    PumpControl pump(pcf, led, pwmPin, flowPin, currentPin, onError);
    (void)pump.init();
    for(const uint32_t started = now; (now - started) < 6000U; now += 10U) {   // The current sensor's zero point settles.
      setFakeMillis(now);
      (void)pump.run();
    }
    uint8_t nextPower = 1U;
    uint8_t before = 0U;
    uint32_t longestPass = 0U;
    const uint32_t commandRange = ((seed % 4U) < 2U) ? 10000U : 50000U;   // In every other pair the queue hardly ever fills.
    for(uint32_t step = 0U; step < (steps + 20000U); step++) {
      const bool quiet = step >= steps;                             // At the end nothing more is asked for, and all is to finish.
      const uint32_t pause = random32() % (onceIn(50U) ? 500U : 300U);
      longestPass = std::max(longestPass, pause);
      now += pause;
      setFakeMillis(now);
      if(before != 0U) {
        asked[before].ranMs += pause;
        triggerInterrupt(flowPin);                                  // Water flows while the pump runs.
      }
      // Several commands may come before the pump gets its turn.
      for(uint32_t commands = quiet ? 0U : (random32() % 3U); commands > 0U; commands--) {
        const uint32_t what = random32() % commandRange;
        if((what < 30U) && (nextPower < UINT8_MAX)) {
          ask(pump, nextPower++);
        } else if(what < 32U) {
          pump.skipActualIrrigation();
          if(before != 0U) { asked[before].given = false; }
        } else if(what < 34U) {
          pump.skipAllIrrigations();
          for(std::pair<const uint8_t, Asked>& one : asked) { one.second.given = false; }
          if(onceIn(2U) && (nextPower < UINT8_MAX)) { ask(pump, nextPower++); }   // Asked for after it, so not stopped by it.
        }
      }
      (void)pump.run();
      const uint8_t power = getDigitalWriteValue(pwmPin);
      if(power != 0U) {
        if(asked.count(power) == 0U) { return "runs only what was asked for"; }
        if((pcf.getRegisterValue() & 0x0FU) != (1U << asked[power].channel)) { return "runs on the channel asked for"; }
      }
      before = power;
    }
    if(before != 0U) { return "is off in the end"; }
    if((errors & ~static_cast<uint32_t>(errQueueFull)) != 0U) {
      printf("\n   seed %u: reported 0x%02x\n", seed, errors);
      return "reports nothing that did not happen";
    }
    for(const std::pair<const uint8_t, Asked>& one : asked) {
      const uint32_t slack = (one.second.rounds * 3U * longestPass);
      if(one.second.ranMs > (one.second.owedMs + slack)) { return "runs no longer than asked"; }
      const bool whole = one.second.ranMs >= one.second.owedMs;
      if(whole) { finished++; }
      // A full queue drops what does not fit, and says so.
      if(!whole && one.second.given && ((errors & errQueueFull) == 0U)) {
        printf("\n   seed %u: power %u ran %u of %u ms\n", seed, one.first, one.second.ranMs, one.second.owedMs);
        return "everything asked for runs to its end";
      }
    }
    return nullptr;
  }
}  // namespace

bool test_keeps_the_rules_in_any_world() {
  IT("runs what was asked for, for as long as asked, and says nothing that is not so");
  uint32_t finished = 0U;
  for(uint32_t seed = 1U; seed <= 40U; seed++) {
    const char* const broken = live(seed, 40000U, finished);
    if(broken != nullptr) { printf("\n   seed %u: %s\n", seed, broken); }
    IS_TRUE(broken == nullptr);
  }
  IS_TRUE(finished > 500U);
  clearFakeMillis();
  END_IT
}

int main() {
  SUITE("PumpControl: any world");
  test_keeps_the_rules_in_any_world();
  FINISH
}
