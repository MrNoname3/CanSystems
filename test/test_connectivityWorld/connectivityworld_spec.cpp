// The real Connectivity in a world that goes wrong at random: the network, the broker, the clock and
// the loop fail in every combination for simulated days. An observer that sees only what a person
// beside the device would - connections, the LED, the packets, restarts - holds it to the rules.
// Every run is the same: a failure names the seed and the step it is reached at.
#include "bootProgress.hpp"
#include "common.hpp"
#include "configHandler.hpp"
#include "haDiscovery.hpp"
#include "messageRoute.hpp"
#include "mqttTopics.hpp"
#include "networkHandler.hpp"
#include "resetHandler.hpp"
#include "rtcStore.hpp"
#include "taskHandler.hpp"
#include "wdtHandler.hpp"
#include <Arduino.h>
#include <PubSubClient.h>
#include <memory>

inline void configTzTime(const char* /*zone*/, const char* /*first*/, const char* /*second*/, const char* /*third*/) {}

#define ESP8266
#define f_str c_str      // ArduinoJson has the flash strings on the parts only.
#undef delay
#define delay(ms) passTime(ms)
static void passTime(uint32_t ms);
#include "../../lib/connectivity/src/connectivity.cpp"
#include "connectivityRig.hpp"

namespace {
  constexpr uint32_t waitsMs[] = { 5000U, 10000U, 20000U, 40000U, 80000U, 160000U, 300000U };
  constexpr uint8_t topRung = 6U;
  constexpr uint32_t settleMs = 300000U;
  constexpr uint32_t restartMs = 10800000U;
  constexpr uint32_t slackMs = 15000U;                              // What reports on a slow link may take after an attempt.

  uint32_t state = 1U;
  uint32_t random32() {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return state;
  }
  /// @brief Whether something that happens once in so many steps happens in this one.
  bool onceIn(uint32_t steps) { return (random32() % steps) == 0U; }

  /// @brief What the observer has seen.
  struct Observer {
    const char* broken = nullptr;                                   // The first rule found broken.
    bool networkUp = true;
    bool wasUp = false;                                             // A session at the end of the last pass.
    uint8_t rung = 0U;
    uint32_t waitFrom = 0U;                                         // The next attempt is owed a wait from here on.
    uint32_t upSince = 0U;
    uint32_t lastUp = 0U;
    uint32_t attempts = 0U;                                         // In this pass.
    uint32_t wentOff = 0U;
    uint32_t wentOn = 0U;
    bool starting = false;                                          // In init(), which waits by itself.
    uint32_t sessions = 0U;                                         // All along: that the world let anything happen.
    uint32_t outages = 0U;
    uint32_t restarts = 0U;
    uint32_t cleared = 0U;

    void rule(bool kept, const char* name) {
      if(!kept && (broken == nullptr)) { broken = name; }
    }
  };
  Observer seen;

  uint32_t connectTakesMs = 0U;

  void onConnect() {
    seen.attempts++;
    seen.rule(seen.networkUp, "no attempt without a network");
    seen.rule(fakeNow >= buildTime - oneDay, "no attempt with a clock from before the firmware");
    seen.rule(seen.starting || ((fakeUptime - seen.waitFrom) > waitsMs[seen.rung]), "an attempt owes the whole wait");
    passTime(connectTakesMs);
  }

  void onLed(bool online) {
    if(online) {
      seen.wentOn++;
      seen.waitFrom = fakeUptime;
      seen.upSince = fakeUptime;
    } else {
      seen.wentOff++;
    }
  }

  void setWorld(NetworkHandler& network) {
    if(onceIn(network.available ? 300U : 12U)) { network.available = !network.available; }
    if(onceIn(ScriptedBroker::reachable ? 250U : 25U)) { ScriptedBroker::reachable = !ScriptedBroker::reachable; }
    if(onceIn(ScriptedBroker::answers ? 300U : 12U)) { ScriptedBroker::answers = !ScriptedBroker::answers; }
    if(onceIn((ScriptedBroker::connAck == 0U) ? 300U : 15U)) { ScriptedBroker::connAck = (ScriptedBroker::connAck == 0U) ? 5U : 0U; }
    if(onceIn((ScriptedBroker::subAck == 1U) ? 300U : 15U)) { ScriptedBroker::subAck = (ScriptedBroker::subAck == 1U) ? 0x80U : 1U; }
    if(onceIn(50U)) { connectTakesMs = onceIn(3U) ? (random32() % (ConnectionLimits::nameLookupMs + ConnectionLimits::tcpConnectMs + ConnectionLimits::tlsHandshakeMs)) : 1500U; }
    const bool clockWrong = fakeNow < buildTime;
    if(onceIn(clockWrong ? 15U : 600U)) { fakeNow = clockWrong ? (buildTime + (30 * oneDay)) : (buildTime - (9 * oneDay)); }
    if(onceIn(80U)) { ScriptedBroker::up = false; }
    const bool stalls = ScriptedBroker::stallsAfter != SIZE_MAX;
    if(onceIn(stalls ? 8U : 200U)) { ScriptedBroker::stallsAfter = stalls ? SIZE_MAX : (ScriptedBroker::sent.size() + (random32() % 6U)); }
    seen.networkUp = network.available;
  }

  uint32_t countDiag() {
    return static_cast<uint32_t>(std::count_if(ScriptedBroker::sent.begin(), ScriptedBroker::sent.end(),
                                               [](const std::string& one) -> bool { return one.find("aabbccddeeff/diag") != std::string::npos; }));
  }

  uint8_t storedRung() {
    uint8_t step = 0xFFU;
    (void)RtcStore::read(RtcStore::Slot::BackoffStep, step);
    return step;
  }

  void climb() {
    if(seen.rung < topRung) { seen.rung++; }
  }

  /// @brief Starts the device until a start succeeds, as the restart after a failed one does.
  std::unique_ptr<Connectivity> boot(NetworkHandler& network) {
    for(;;) {
      setUptime(0U);
      armWatchdog(WdtHandler::defaultTimeMs);
      std::unique_ptr<Connectivity> device = std::make_unique<Connectivity>(network, onLed, armWatchdog);
      seen.starting = true;
      const bool started = device->init();
      seen.starting = false;
      if(!started) { climb(); }
      seen.rule(storedRung() == seen.rung, "a start keeps the rung, one more when it fails");
      seen.rule(watchdogMs == WdtHandler::defaultTimeMs, "the watchdog's time is back after a start");
      seen.rule(!watchdogBit, "a start never meets the watchdog");
      if(started || (seen.broken != nullptr)) {
        seen.sessions++;
        seen.wasUp = true;
        seen.waitFrom = seen.upSince = fakeUptime;
        seen.lastUp = fakeUptime;
        return device;
      }
      setWorld(network);
    }
  }

  void judgePass(uint32_t passStart, bool dropped, uint32_t diagBefore) {
    const bool up = ScriptedBroker::up;
    const bool stalls = ScriptedBroker::stallsAfter != SIZE_MAX;
    seen.rule(!watchdogBit, "a pass never meets the watchdog");
    seen.rule(watchdogMs == WdtHandler::defaultTimeMs, "the watchdog's time is back after a pass");
    seen.rule(seen.attempts <= 1U, "one attempt in a pass");
    seen.rule(!up || seen.networkUp, "no session outlives the network");
    const bool lost = seen.wasUp && (dropped || !up || (seen.attempts != 0U));
    seen.rule(seen.wentOff == (lost ? 1U : 0U), "every outage shows, once");
    seen.rule(seen.wentOn == ((up && (lost || !seen.wasUp)) ? 1U : 0U), "every return shows, once");
    seen.rule(stalls || ((countDiag() - diagBefore) == seen.wentOn), "every return reports the outage before it");
    if(lost) { seen.outages++; }
    const bool due = !(seen.wasUp && !lost) && seen.networkUp && ((passStart - seen.waitFrom) > waitsMs[seen.rung]);
    const bool tried = (seen.attempts != 0U) || (due && (fakeNow < (buildTime - oneDay)) && !up);
    if(seen.wentOn == 0U) { seen.rule(!due || tried, "an attempt that is due is made"); }
    if(up) {
      if(seen.wentOn != 0U) { seen.sessions++; }
      seen.lastUp = passStart;
      if(seen.wentOn == 0U) { seen.waitFrom = passStart; }
      const uint32_t heldMs = fakeUptime - seen.upSince;
      if((storedRung() == 0U) && (seen.rung != 0U)) {
        seen.rule(heldMs > settleMs, "only a link that held clears the ladder");
        seen.rung = 0U;
        seen.cleared++;
      }
      seen.rule((heldMs <= (settleMs + slackMs)) || (seen.rung == 0U), "a link that held does clear it");
    } else if(tried) {
      climb();
      seen.waitFrom = fakeUptime;
    }
    seen.rule(storedRung() == seen.rung, "every failure costs a rung, and nothing else does");
    seen.wasUp = up;
  }

  /// @brief Lives through one world.
  /// @return The rule broken, or `nullptr`.
  const char* live(uint32_t seed, uint32_t steps) {
    state = seed * 2654435761U + 1U;
    resetRig();
    const Observer before = seen;
    seen = {};
    seen.sessions = before.sessions;
    seen.outages = before.outages;
    seen.restarts = before.restarts;
    seen.cleared = before.cleared;
    connectTakesMs = 0U;
    ScriptedBroker::duringConnect = onConnect;
    ScriptedBroker::duringStall = []() -> void { passTime(ConnectionLimits::sendMs); };
    ScriptedBroker::whileSilent = []() -> void {
      if(!ScriptedBroker::answers) { passTime(20U); }
    };
    NetworkHandler network;
    std::unique_ptr<Connectivity> device = boot(network);
    for(uint32_t step = 0U; (step < steps) && (seen.broken == nullptr); step++) {
      const bool upBefore = ScriptedBroker::up;
      setWorld(network);
      const bool dropped = upBefore && !ScriptedBroker::up;
      // Mostly short passes; now and then another task holds the loop up, or the world stands still.
      uint32_t pause = 1U + (random32() % (onceIn(2U) ? 100U : 5000U));
      if(onceIn(60U)) { pause = random32() % 15000U; }
      setUptime(fakeUptime + pause);
      if(onceIn(500U)) { setUptime(fakeUptime + (random32() % (restartMs + (restartMs / 2U)))); }
      armWatchdog(WdtHandler::defaultTimeMs);
      if(ScriptedBroker::sent.size() > 200U) {
        const size_t gone = ScriptedBroker::sent.size();
        ScriptedBroker::sent.clear();
        if(ScriptedBroker::stallsAfter != SIZE_MAX) { ScriptedBroker::stallsAfter -= std::min(ScriptedBroker::stallsAfter, gone); }
      }
      seen.attempts = seen.wentOff = seen.wentOn = 0U;
      const int32_t restartsBefore = ResetHandler::restartCount;
      const uint32_t passStart = fakeUptime;
      const uint32_t diagBefore = countDiag();
      (void)device->run();
      judgePass(passStart, dropped, diagBefore);
      const bool tooLong = (passStart - seen.lastUp) > restartMs;
      const bool restarted = ResetHandler::restartCount != restartsBefore;
      seen.rule(restarted == (tooLong && !ScriptedBroker::up), "restarts after three hours offline, and only then");
      if(seen.broken != nullptr) {
        printf("\n   seed %u, step %u: %s\n", seed, step, seen.broken);
      } else if(restarted) {
        seen.restarts++;
        ScriptedBroker::up = false;
        device = boot(network);
      }
    }
    return seen.broken;
  }
}  // namespace

bool test_keeps_the_rules_in_any_world() {
  IT("keeps every rule through simulated days of random failures");
  for(uint32_t seed = 1U; seed <= 12U; seed++) {
    const char* const broken = live(seed, 20000U);
    IS_TRUE(broken == nullptr);
  }
  IS_TRUE(seen.sessions > 1000U);
  IS_TRUE(seen.outages > 1000U);
  IS_TRUE(seen.cleared > 100U);
  IS_TRUE(seen.restarts > 5U);
  END_IT
}

int main() {
  SUITE("Connectivity: any world");
  test_keeps_the_rules_in_any_world();
  FINISH
}
