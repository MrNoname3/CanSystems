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
#include "sync.hpp"
#include "taskHandler.hpp"
#include "wdtHandler.hpp"
#include <Arduino.h>
#include <PubSubClient.h>
#include <memory>

inline void configTzTime(const char* /*zone*/, const char* /*first*/, const char* /*second*/, const char* /*third*/) {}

#ifdef WORLD_OF_THE_ESP32    // test_connectivityWorldEsp32 builds the same world for that part.
#define ESP32
#else
#define ESP8266
#endif
#define f_str c_str      // ArduinoJson has the flash strings on the parts only.
#undef delay
#define delay(ms) passTime(ms)
static void passTime(uint32_t ms);
#include "../../lib/connectivity/src/connectivity.cpp"
#include "connectivityRig.hpp"
#include <deque>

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
    uint32_t lostAt = 0U;                                           // The pass that lost the last session, which may have waited from there.
    uint32_t upSince = 0U;
    uint32_t lastUp = 0U;
    uint32_t attempts = 0U;                                         // In this pass: connections opened,
    uint32_t tries = 0U;                                            // and those not even opened, for want of a clock, too.
    uint32_t wentOff = 0U;
    uint32_t wentOn = 0U;
    bool starting = false;                                          // In init(), which waits by itself.
    uint32_t sessions = 0U;                                         // All along: that the world let anything happen.
    uint32_t outages = 0U;
    uint32_t restarts = 0U;
    uint32_t cleared = 0U;
    uint32_t delivered = 0U;
    uint32_t held = 0U;                                             // Of those, how many waited for a publish to end.

    void rule(bool kept, const char* name) {
      if(!kept && (broken == nullptr)) { broken = name; }
    }
  };
  Observer seen;

  uint32_t connectTakesMs = 0U;

  /// @brief A command on its way to the device.
  struct Command {
    uint16_t id;
    std::string handler;                                            // Who it is for,
    std::string repliedOn;                                          // and where its answer belongs.
  };
  std::deque<Command> underWay;
  uint16_t nextId = 0U;
  bool inRun = false;
  bool publishing = false;

  /// @brief Answers every command, and now and then publishes something else first.
  class Worker final : public MqttBase {
  public:
    Worker(Connectivity& connectivity, const char* subtopic) :
      MqttBase(connectivity, subtopic),
      name(subtopic) {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override {
      publishing = true;
      (void)sendMessage(R"({"t":1})");
      publishing = false;
      return true;
    }
    void messageArrivedCallback(JsonVariant message) override {
      const uint16_t id = message["id"] | static_cast<uint16_t>(0U);
      seen.rule(inRun && !publishing, "a command comes in run(), and never inside a publish");
      seen.rule(!underWay.empty() && (underWay.front().id == id), "every command comes in order and once, a retained one never");
      if(underWay.empty()) { return; }
      const Command command = underWay.front();
      underWay.pop_front();
      seen.rule(command.handler == name, "a command reaches the handler it is for");
      if(onceIn(3U)) { (void)sendRetainedSubtopic("probe/state", R"({"state":"on"})"); }
      if(sendResponse(Response::ACK, id)) {
        const std::string answer = "iot/dtos/aabbccddeeff/" + command.repliedOn + R"({"type":1,"cmd":)" + std::to_string(id) + ",";
        seen.rule(ScriptedBroker::sent.back().find(answer) != std::string::npos, "an answer goes where the command came from");
      }
      seen.delivered++;
    }

  private:
    std::string name;
  };

  void sendCommand() {
    ScriptedBroker broker;
    const std::string in = "iot/stod/aabbccddeeff/";
    const std::string shared = MqttTopics::getCommonSubtopic();
    const std::string handler = onceIn(2U) ? "probe" : "other";
    if(onceIn(5U)) { broker.publish(in + handler, R"({"id":0})", true); }
    const uint16_t id = ++nextId;
    const std::string body = R"({"id":)" + std::to_string(id) + "}";
    const bool routed = onceIn(2U);
    if(routed) {
      broker.publish(in + shared, R"({"to":")" + handler + R"(","msg":)" + body + "}", false);
    } else {
      broker.publish(in + handler, body, false);
    }
    underWay.push_back({ id, handler, routed ? shared : handler });
  }

  /// @brief Somebody sends the device commands, and some have arrived only in part.
  void sendCommands() {
    while(onceIn(4U)) { sendCommand(); }
    if(!ScriptedBroker::toClient.empty() && onceIn(2U)) { ScriptedBroker::arrived = random32() % ScriptedBroker::toClient.size(); }
  }

  /// @brief Somebody sends commands the moment the subscription is there, before it is confirmed.
  void sendEarly() {
    for(uint8_t i = 0U; (i < 2U) && onceIn(3U); i++) { sendCommand(); }
  }

  void onConnect() {
    seen.attempts++;
    underWay.clear();                                               // They went with the session they were sent in.
    seen.rule(seen.networkUp, "no attempt without a network");
    seen.rule(fakeNow >= buildTime - oneDay, "no attempt with a clock from before the firmware");
    seen.rule(seen.starting || ((fakeUptime - seen.waitFrom) > waitsMs[seen.rung]), "an attempt owes the whole wait");
    passTime(connectTakesMs);
  }

  /// @brief Every attempt begins with the longer time.
  void onArm(uint32_t timeMs) {
    if(timeMs == ConnectionLimits::connectWatchdogMs) { seen.tries++; }
    armWatchdog(timeMs);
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

  /// @brief The device: the connection and the two that use it.
  struct Device {
    explicit Device(NetworkHandler& network) :
      connectivity(network, onLed, onArm),
      probe(connectivity, "probe"),
      other(connectivity, "other") {}
    Connectivity connectivity;
    Worker probe;
    Worker other;
  };

  /// @brief Starts the device until a start succeeds, as the restart after a failed one does.
  std::unique_ptr<Device> boot(NetworkHandler& network) {
    for(;;) {
      setUptime(0U);
      armWatchdog(WdtHandler::defaultTimeMs);
      std::unique_ptr<Device> device = std::make_unique<Device>(network);
      underWay.clear();
      seen.starting = true;
      const bool started = device->connectivity.init();
      seen.starting = false;
      if(!started || !ScriptedBroker::up) { climb(); }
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
    // A session that goes while the outage before it is reported has been shown, and ends in the next pass.
    const bool up = ScriptedBroker::up || (seen.wentOn != 0U);
    const bool stalls = ScriptedBroker::stallsAfter != SIZE_MAX;
    seen.rule(!watchdogBit, "a pass never meets the watchdog");
    seen.rule(watchdogMs == WdtHandler::defaultTimeMs, "the watchdog's time is back after a pass");
    seen.rule(seen.attempts <= 1U, "one attempt in a pass");
    seen.rule(!up || seen.networkUp, "no session outlives the network");
    const bool lost = seen.wasUp && (dropped || !up || (seen.attempts != 0U));
    seen.rule(seen.wentOff == (lost ? 1U : 0U), "every outage shows, once");
    seen.rule(seen.wentOn == ((up && (lost || !seen.wasUp)) ? 1U : 0U), "every return shows, once");
    seen.rule(stalls || ((countDiag() - diagBefore) == seen.wentOn), "every return reports the outage before it");
    if(lost) {
      seen.outages++;
      seen.lostAt = passStart;
    }
    const bool due = !(seen.wasUp && !lost) && seen.networkUp && ((passStart - seen.waitFrom) > waitsMs[seen.rung]) &&
                     ((passStart - seen.lostAt) > waitsMs[seen.rung]);
    const bool tried = seen.tries != 0U;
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
#ifdef ESP32
    brokerCertificate.valid_from = { 2000, 1, 1, 0, 0, 0 };
    brokerCertificate.valid_to = { 2099, 1, 1, 0, 0, 0 };
#endif
    const Observer before = seen;
    seen = {};
    seen.sessions = before.sessions;
    seen.outages = before.outages;
    seen.restarts = before.restarts;
    seen.cleared = before.cleared;
    seen.delivered = before.delivered;
    seen.held = before.held;
    connectTakesMs = 0U;
    ScriptedBroker::duringConnect = onConnect;
    ScriptedBroker::duringSubscribe = sendEarly;
    ScriptedBroker::duringStall = []() -> void { passTime(ConnectionLimits::sendMs); };
    ScriptedBroker::whileSilent = []() -> void {
      if(!ScriptedBroker::answers || (ScriptedBroker::arrived != SIZE_MAX)) { passTime(20U); }
    };
    NetworkHandler network;
    std::unique_ptr<Device> device = boot(network);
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
      seen.attempts = seen.tries = seen.wentOff = seen.wentOn = 0U;
      const int32_t restartsBefore = ResetHandler::restartCount;
      const uint32_t passStart = fakeUptime;
      const uint32_t diagBefore = countDiag();
      if(upBefore && !dropped) { sendCommands(); }
      inRun = true;
      (void)device->connectivity.run();
      inRun = false;
      judgePass(passStart, dropped, diagBefore);
      seen.rule(!ScriptedBroker::up || (seen.attempts != 0U) || !ScriptedBroker::toClient.empty() || underWay.empty(), "no command is lost in a session");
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
      armWatchdog(WdtHandler::defaultTimeMs);
      const size_t before = ScriptedBroker::toClient.size();
      const bool inPart = ScriptedBroker::arrived == 0U;
      ScriptedBroker::arrived = SIZE_MAX;
      if(onceIn(2U)) {
        (void)device->probe.run();
        if(inPart && ScriptedBroker::up && (ScriptedBroker::toClient.size() < before)) { seen.held++; }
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
  IS_TRUE(seen.cleared > 50U);
  IS_TRUE(seen.restarts > 5U);
  IS_TRUE(seen.delivered > 10000U);
  IS_TRUE(seen.held > 1000U);
  END_IT
}

int main() {
  SUITE("Connectivity: any world");
  test_keeps_the_rules_in_any_world();
  FINISH
}
