// The real Connectivity, as the ESP8266 builds it, once it has a broker: what a session consists of,
// how one that ends is replaced, what is reported of the outage, and where a message goes. What it
// takes to connect at all is in test_connectivity.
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

inline void configTzTime(const char* /*zone*/, const char* /*first*/, const char* /*second*/, const char* /*third*/) {}

#define ESP8266
#define f_str c_str      // ArduinoJson has the flash strings on the parts only.
#undef delay
#define delay(ms) passTime(ms)
static void passTime(uint32_t ms);
#include "../../lib/connectivity/src/connectivity.cpp"
#include "connectivityRig.hpp"

namespace {
  const char* const availability = "iot/dtos/aabbccddeeff/availability";
  const char* const diagnostics = "iot/dtos/aabbccddeeff/diag";
  constexpr uint32_t secondsOffline = 3U * 60U * 60U;               // How long until the restart.
  constexpr uint32_t firstWaitMs = 6000U;                           // What a start owes that finds a stored rung, in whole seconds.

  std::vector<bool> ledStates;
  void showState(bool online) { ledStates.push_back(online); }

  uint32_t writes = 0U;                                             // Counted by the hooks that need it.

  void resetSession() {
    resetRig();
    writes = 0U;
    ledStates.clear();
  }

  uint32_t countSent(const std::string& text) {
    return static_cast<uint32_t>(std::count_if(ScriptedBroker::sent.begin(), ScriptedBroker::sent.end(),
                                               [&text](const std::string& one) -> bool { return one.find(text) != std::string::npos; }));
  }

  uint8_t storedStep() {
    uint8_t step = 0xFFU;
    (void)RtcStore::read(RtcStore::Slot::BackoffStep, step);
    return step;
  }

  void setNetwork(NetworkHandler& network, bool available) { network.available = available; }

  void dropLink() { ScriptedBroker::up = false; }

  /// @brief Runs the connection until the next attempt, a second at a time.
  /// @return The seconds waited; the attempt comes with the first one past them.
  uint32_t secondsToNextAttempt(Connectivity& connectivity) {
    const uint32_t before = ScriptedBroker::connects;
    uint32_t seconds = 0U;
    // cppcheck-suppress knownConditionTrueFalse ; the broker counts them
    while((ScriptedBroker::connects == before) && (seconds < 1000U)) {
      runFor(connectivity, 1U);
      seconds++;
    }
    return seconds - 1U;
  }

  /// @brief Answers every command on the subtopic it came on, and has a number of entities.
  class Answerer final : public MqttBase {
  public:
    Answerer(Connectivity& connectivity, const char* subtopic, uint8_t entities = 0U) :
      MqttBase(connectivity, subtopic),
      entities(entities) {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override { return true; }
    void messageArrivedCallback(JsonVariant message) override {
      commands.emplace_back(message["cmd"] | "");
      (void)sendResponse(Response::ACK, 7U);
    }
    void sessionStarted() override { sessions++; }
    bool publishDiscovery() override {
      bool all = true;
      for(uint8_t i = 0U; i < entities; i++) {
        all = doPublishEntityDiscovery(HADiscovery::EntityConfig::sensor("probe", "{{ value_json.t }}")) && all;
      }
      return all;
    }

    std::vector<std::string> commands;
    uint32_t sessions = 0U;

  private:
    uint8_t entities;
  };
}  // namespace

// Has to be the first test of the suite: what is stored stays until the program ends.
bool test_a_power_up_waits_for_nothing() {
  IT("a power-up connects at once, a restart waits first");
  resetRig(false);
  NetworkHandler network;
  Connectivity poweredUp(network, showState, armWatchdog);
  uint32_t startMs = fakeUptime;
  IS_TRUE(poweredUp.init());
  IS_TRUE((fakeUptime - startMs) < 1000U);
  resetSession();
  Connectivity restarted(network, showState, armWatchdog);
  startMs = fakeUptime;
  IS_TRUE(restarted.init());
  IS_TRUE((fakeUptime - startMs) >= firstWaitMs);
  END_IT
}

bool test_a_start_without_a_file_system() {
  IT("a start without a file system goes no further");
  resetSession();
  LittleFS.setBeginResult(false);
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_FALSE(connectivity.init());
  IS_TRUE(BootProgress::getCurrent() == BootStage::FileSystem);
  IS_EQUAL(ScriptedBroker::connects, 0U);
  END_IT
}

bool test_a_clock_that_comes_late() {
  IT("a clock set only after a while is waited for");
  resetSession();
  const time_t rightTime = fakeNow;
  fakeNow = 0;
  static time_t comes;
  comes = rightTime;
  whileWaiting = []() -> void {
    if(fakeUptime >= (1000U + firstWaitMs + (ConnectionLimits::clockSyncMs / 2U))) { fakeNow = comes; }
  };
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 1U);
  END_IT
}

bool test_the_log_says_why() {
  IT("the log says which step of a start failed and with what code, and a good start has no code");
  struct Failure {
    void (*cause)(NetworkHandler& network);
    BootStage reached;
    const char* text;
    bool hasCode;
  };
  static constexpr Failure failures[] = {
    { [](NetworkHandler& network) -> void { network.available = false; }, BootStage::BackoffWait, "[NETWORK] Connection: [ERR]", true },
    { [](NetworkHandler&) -> void { LittleFS.remove(FileName::getMqttServerCredentialsLocation()); }, BootStage::Credentials, "[MQTT] Server credentials: [ERR]", true },
    { [](NetworkHandler&) -> void { LittleFS.remove(FileName::getMqttServerCertLocation()); }, BootStage::Certificate, "[TCP] Server certificate setup: [ERR]", true },
    { [](NetworkHandler&) -> void { ScriptedBroker::connAck = 5U; }, BootStage::BrokerConnect, "SSL error", false },
    { [](NetworkHandler&) -> void {}, BootStage::Announce, "TLS: 1.3", false },
  };
  // cppcheck-suppress useStlAlgorithm ; each step checks several things
  for(const Failure& failure : failures) {
    resetSession();
    const LogReader log;
    NetworkHandler network;
    failure.cause(network);
    Connectivity connectivity(network, showState, armWatchdog);
    IS_EQUAL(connectivity.init(), failure.reached == BootStage::Announce);
    IS_TRUE(BootProgress::getCurrent() == failure.reached);
    IS_TRUE(log.has(failure.text));
    IS_EQUAL(log.has("  Code: "), failure.hasCode);
  }
  END_IT
}

bool test_a_session_is_announced() {
  IT("subscribes before it says it is online, and leaves the broker a last will");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  IS_TRUE(ScriptedBroker::sent.size() >= 3U);
  const std::string& connect = ScriptedBroker::sent[0];
  IS_TRUE(connect.find(availability) != std::string::npos);
  IS_TRUE(connect.find(MqttTopics::getAvailOfflinePayload()) != std::string::npos);
  IS_TRUE((static_cast<uint8_t>(connect[9]) & 0x3CU) == 0x2CU);     // A will, at QoS 1, retained.
  IS_TRUE(ScriptedBroker::sent[1].find("iot/stod/aabbccddeeff/#") != std::string::npos);
  IS_EQUAL(static_cast<uint8_t>(ScriptedBroker::sent[2][0]), 0x31U);
  IS_TRUE(ScriptedBroker::sent[2].find(availability) != std::string::npos);
  IS_TRUE(ScriptedBroker::sent[2].find(MqttTopics::getAvailOnlinePayload()) != std::string::npos);
  IS_EQUAL(countSent("iot/dtos/aabbccddeeff/info"), 1U);
  END_IT
}

bool test_a_broker_that_refuses_gets_no_announcement() {
  IT("a broker that refuses the login or the subscription, or says nothing, is left in good time");
  NetworkHandler network;
  resetSession();
  ScriptedBroker::connAck = 5U;
  Connectivity unauthorized(network, showState, armWatchdog);
  IS_FALSE(unauthorized.init());
  IS_EQUAL(ScriptedBroker::sent.size(), 1U);
  IS_FALSE(ScriptedBroker::up);

  resetSession();
  ScriptedBroker::subAck = 0x80U;
  Connectivity unsubscribed(network, showState, armWatchdog);
  IS_FALSE(unsubscribed.init());
  IS_FALSE(ScriptedBroker::wasSent(MqttTopics::getAvailOnlinePayload()));
  IS_FALSE(ScriptedBroker::up);

  resetSession();
  ScriptedBroker::stallsAfter = 2U;                                 // CONNECT and SUBSCRIBE.
  Connectivity unannounced(network, showState, armWatchdog);
  IS_FALSE(unannounced.init());
  IS_FALSE(ScriptedBroker::up);

  resetSession();
  ScriptedBroker::answers = false;
  ScriptedBroker::whileSilent = []() -> void { passTime(10U); };
  Connectivity unanswered(network, showState, armWatchdog);
  const uint32_t startMs = fakeUptime;
  IS_FALSE(unanswered.init());
  IS_TRUE((fakeUptime - startMs) <= (firstWaitMs + ConnectionLimits::brokerAnswersMs));
  IS_FALSE(ScriptedBroker::up);
  END_IT
}

bool test_the_waits_grow_and_stay() {
  IT("the waits between failing attempts grow to five minutes and stay there, across a restart too");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 1U);
  dropLink();
  ScriptedBroker::reachable = false;
  const uint32_t waits[] = { 5U, 10U, 20U, 40U, 80U, 160U, 300U, 300U };
  uint8_t rung = 0U;
  for(const uint32_t wait : waits) {
    IS_EQUAL(secondsToNextAttempt(connectivity), wait);
    if(rung < 6U) { rung++; }
    IS_EQUAL(storedStep(), rung);
  }
  const uint32_t startMs = fakeUptime;
  ScriptedBroker::reachable = true;
  Connectivity restarted(network, showState, armWatchdog);
  IS_TRUE(restarted.init());
  IS_TRUE((fakeUptime - startMs) >= 300000U);
  IS_EQUAL(storedStep(), 6U);
  END_IT
}

bool test_a_watchdog_reset_costs_a_rung() {
  IT("a start after a watchdog reset waits a rung longer");
  resetSession();
  ResetHandler::wdtReset = true;
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  const uint32_t startMs = fakeUptime;
  IS_TRUE(connectivity.init());
  IS_EQUAL(storedStep(), 1U);
  IS_TRUE((fakeUptime - startMs) >= 10000U);
  IS_TRUE((fakeUptime - startMs) < 20000U);
  END_IT
}

bool test_only_a_link_that_holds_clears_the_ladder() {
  IT("a link that drops again within five minutes keeps climbing, one that holds starts over");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 1U);
  dropLink();
  ScriptedBroker::reachable = false;
  (void)secondsToNextAttempt(connectivity);
  (void)secondsToNextAttempt(connectivity);
  ScriptedBroker::reachable = true;
  IS_EQUAL(secondsToNextAttempt(connectivity), 20U);
  runFor(connectivity, 290U);
  IS_EQUAL(storedStep(), 2U);
  dropLink();
  IS_EQUAL(secondsToNextAttempt(connectivity), 20U);
  runFor(connectivity, 301U);
  IS_EQUAL(storedStep(), 0U);
  dropLink();
  IS_EQUAL(secondsToNextAttempt(connectivity), 5U);
  END_IT
}

bool test_the_link_before_does_not_count_as_holding() {
  IT("a new link has to hold itself, however long the one before did");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 3600U);
  dropLink();
  ScriptedBroker::reachable = false;
  (void)secondsToNextAttempt(connectivity);
  (void)secondsToNextAttempt(connectivity);
  ScriptedBroker::reachable = true;
  IS_EQUAL(secondsToNextAttempt(connectivity), 20U);
  IS_EQUAL(storedStep(), 2U);
  dropLink();
  IS_EQUAL(secondsToNextAttempt(connectivity), 20U);
  END_IT
}

bool test_connecting_does_not_count_as_holding() {
  IT("the time an attempt took does not count towards the link holding");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 1U);
  dropLink();
  ScriptedBroker::reachable = false;
  (void)secondsToNextAttempt(connectivity);
  ScriptedBroker::reachable = true;
  ScriptedBroker::duringConnect = []() -> void { passTime(40000U); };
  (void)secondsToNextAttempt(connectivity);
  runFor(connectivity, 280U);
  IS_EQUAL(storedStep(), 1U);
  runFor(connectivity, 25U);
  IS_EQUAL(storedStep(), 0U);
  END_IT
}

bool test_an_outage_is_reported_once() {
  IT("an outage is reported once, with its cause and length, and never at the first start");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 10U);
  IS_EQUAL(countSent(diagnostics), 0U);
  IS_TRUE(ledStates.empty());
  dropLink();
  runFor(connectivity, 60U);
  IS_EQUAL(countSent(diagnostics), 1U);
  IS_TRUE(ScriptedBroker::wasSent(R"("cause":"MQTT_CONNECTION_LOST")"));
  IS_TRUE(ScriptedBroker::wasSent(R"("at":"2026-01-31T00:00:00Z")"));
  IS_TRUE(ScriptedBroker::wasSent(R"("downSec":5,)"));
  IS_TRUE((ledStates == std::vector<bool>{ false, true }));
  IS_EQUAL(countSent("iot/dtos/aabbccddeeff/info"), 1U);
  dropLink();
  runFor(connectivity, 60U);
  IS_EQUAL(countSent(diagnostics), 2U);
  IS_TRUE(ScriptedBroker::wasSent(R"("n":2,)"));
  END_IT
}

bool test_every_session_is_told_to_the_handlers() {
  IT("every handler hears of every session, the first one included");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  const Answerer one(connectivity, "one");
  const Answerer two(connectivity, "two");
  IS_TRUE(connectivity.init());
  IS_EQUAL(one.sessions, 1U);
  dropLink();
  runFor(connectivity, 60U);
  IS_EQUAL(one.sessions, 2U);
  IS_EQUAL(two.sessions, 2U);
  END_IT
}

bool test_an_outage_without_a_clock() {
  IT("an outage that began without a clock is reported without its time");
  resetSession();
  const time_t rightTime = fakeNow;
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  fakeNow = -1;
  dropLink();
  runFor(connectivity, 1U);
  fakeNow = rightTime;
  LogReader log;
  runFor(connectivity, 60U);
  IS_TRUE(ScriptedBroker::wasSent(R"("at":"",)"));
  IS_TRUE(log.has("MQTT_CONNECTION_LOST -> MQTT_CONNECTED"));
  log.clear();
  runFor(connectivity, 60U);
  IS_FALSE(log.has("Status changed"));
  END_IT
}

bool test_an_outage_within_one_pass_is_reported() {
  IT("a link lost and replaced within one pass is an outage like any other");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 10U);
  dropLink();
  setUptime(fakeUptime + 6000U);                                    // Another task kept this one waiting.
  (void)connectivity.run();
  runFor(connectivity, 10U);
  IS_EQUAL(ScriptedBroker::connects, 2U);
  IS_EQUAL(countSent(diagnostics), 1U);
  IS_TRUE((ledStates == std::vector<bool>{ false, true }));
  END_IT
}

bool test_no_attempt_without_a_network() {
  IT("says goodbye when the network goes, tries nothing without it, and owes the wait when it is back");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 10U);
  setNetwork(network, false);
  runFor(connectivity, 1U);
  IS_FALSE(ScriptedBroker::up);
  IS_EQUAL(countSent(MqttTopics::getAvailOfflinePayload()), 2U);    // The will and the goodbye.
  runFor(connectivity, 3U);
  setNetwork(network, true);
  runFor(connectivity, 1U);
  IS_EQUAL(ScriptedBroker::connects, 1U);
  runFor(connectivity, 1U);
  IS_EQUAL(ScriptedBroker::connects, 2U);
  IS_TRUE(ScriptedBroker::wasSent(R"("cause":"NETWORK_LOST")"));
  setNetwork(network, false);
  runFor(connectivity, 3600U);
  IS_EQUAL(ScriptedBroker::connects, 2U);
  IS_EQUAL(ResetHandler::restartCount, 0);
  END_IT
}

bool test_restarts_after_hours_offline() {
  IT("restarts after three hours offline and not before, even as millis() starts over");
  resetSession();
  setUptime(UINT32_MAX - 3600000U);                                 // It does an hour into the outage.
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  runFor(connectivity, 10U);
  dropLink();
  ScriptedBroker::reachable = false;
  runFor(connectivity, secondsOffline);
  IS_EQUAL(ResetHandler::restartCount, 0);
  runFor(connectivity, 1U);
  IS_EQUAL(ResetHandler::restartCount, 1);

  resetSession();
  Connectivity online(network, showState, armWatchdog);
  IS_TRUE(online.init());
  runFor(online, 2U * secondsOffline);
  IS_EQUAL(ResetHandler::restartCount, 0);
  IS_EQUAL(ScriptedBroker::connects, 1U);
  END_IT
}

bool test_a_stalled_link_does_not_hold_up_the_rest() {
  IT("a link that stalls while the entities are announced costs one wait, not one for each");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  Answerer first(connectivity, "first", 8U);
  Answerer second(connectivity, "second", 8U);
  ScriptedBroker::stallsAfter = 4U;                                 // CONNECT, SUBSCRIBE, online and one entity.
  ScriptedBroker::duringStall = []() -> void { passTime(ConnectionLimits::sendMs); };
  const uint32_t startMs = fakeUptime;
  (void)connectivity.init();
  IS_FALSE(watchdogBit);
  IS_TRUE((fakeUptime - startMs) < (firstWaitMs + (3U * ConnectionLimits::sendMs)));  // An entity and the info.
  END_IT
}

bool test_a_slow_link_gets_everything_announced() {
  IT("a link that takes its time over every entity, or drops one at once, still gets the others");
  resetSession();
  NetworkHandler network;
  Connectivity slow(network, showState, armWatchdog);
  const Answerer slowOne(slow, "slow", 1U);
  const Answerer slowTwo(slow, "slower", 1U);
  ScriptedBroker::takesWrite = []() -> bool {
    passTime(ConnectionLimits::sendMs / 2U);
    return true;
  };
  IS_TRUE(slow.init());
  IS_EQUAL(countSent("_slow/config"), 1U);
  IS_EQUAL(countSent("_slower/config"), 1U);

  resetSession();
  Connectivity dropping(network, showState, armWatchdog);
  const Answerer dropped(dropping, "dropped", 1U);
  const Answerer taken(dropping, "taken", 1U);
  ScriptedBroker::takesWrite = []() -> bool {
    writes++;
    return writes != 5U;                                            // After CONNECT, SUBSCRIBE, online and the device's own entity.
  };
  IS_TRUE(dropping.init());
  IS_EQUAL(countSent("_dropped/config"), 0U);
  IS_EQUAL(countSent("_taken/config"), 1U);
  END_IT
}

bool test_a_stall_later_on_is_over_when_it_is_over() {
  IT("a publish that stalled costs the round one wait, and the next round tries again");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  ScriptedBroker::takesWrite = []() -> bool {
    passTime(ConnectionLimits::sendMs);
    return false;
  };
  const uint32_t startMs = fakeUptime;
  for(uint8_t i = 0U; i < 5U; i++) { IS_FALSE(connectivity.publishRaw("topic", "{}", false)); }
  IS_EQUAL(fakeUptime - startMs, ConnectionLimits::sendMs);
  ScriptedBroker::takesWrite = nullptr;
  (void)connectivity.run();
  IS_TRUE(connectivity.publishRaw("topic", "{}", false));
  END_IT
}

bool test_a_link_lost_while_announcing_is_a_failure() {
  IT("a link that goes while the entities are announced costs a longer wait, at a start and later");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  ScriptedBroker::takesWrite = []() -> bool {
    writes++;
    if(writes == 4U) { dropLink(); }                                // After CONNECT, SUBSCRIBE and online.
    return true;
  };
  (void)connectivity.init();
  IS_EQUAL(storedStep(), 1U);
  writes = 0U;
  (void)secondsToNextAttempt(connectivity);
  IS_EQUAL(storedStep(), 2U);
  END_IT
}

bool test_the_info_missed_at_the_start_follows() {
  IT("the device info that could not go out at the start goes out with the next session, once");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  ScriptedBroker::takesWrite = []() -> bool {
    writes++;
    if(writes == 4U) { dropLink(); }                                // After CONNECT, SUBSCRIBE and online.
    return true;
  };
  (void)connectivity.init();
  const char* const info = "iot/dtos/aabbccddeeff/info";
  IS_EQUAL(countSent(info), 0U);
  runFor(connectivity, 60U);
  IS_EQUAL(countSent(info), 1U);
  dropLink();
  runFor(connectivity, 60U);
  IS_EQUAL(countSent(info), 1U);
  END_IT
}

bool test_an_entity_that_cannot_be_sent_stops_no_other() {
  IT("an entity that fails at once does not keep the others from being announced");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  class Failing final : public MqttBase {
  public:
    explicit Failing(Connectivity& owner) :
      MqttBase(owner, "failing") {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override { return true; }
    void messageArrivedCallback(JsonVariant /*message*/) override {}
    bool publishDiscovery() override { return false; }
  };
  Failing failing(connectivity);
  Answerer works(connectivity, "works", 1U);
  IS_TRUE(connectivity.init());
  IS_EQUAL(countSent("_works/config"), 1U);
  END_IT
}

bool test_an_envelope_reaches_its_handler() {
  IT("an envelope reaches the handler it names, which answers where it was sent");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  Answerer probe(connectivity, "probe");
  Answerer common(connectivity, MqttTopics::getCommonSubtopic());
  IS_TRUE(connectivity.init());
  const std::string in = "iot/stod/aabbccddeeff/";
  const std::string out = "iot/dtos/aabbccddeeff/";
  const std::string shared = MqttTopics::getCommonSubtopic();
  ScriptedBroker broker;
  broker.publish(in + shared, R"({"to":"probe","msg":{"cmd":"a"}})", false);
  runFor(connectivity, 3U);
  IS_TRUE((probe.commands == std::vector<std::string>{ "a" }));
  IS_TRUE(common.commands.empty());
  IS_EQUAL(countSent(out + shared + R"({"type":1,"cmd":7,"err":0})"), 1U);
  IS_EQUAL(countSent(out + "probe"), 0U);
  broker.publish(in + "probe", R"({"cmd":"b"})", false);
  runFor(connectivity, 3U);
  IS_EQUAL(countSent(out + R"(probe{"type":1,"cmd":7,"err":0})"), 1U);
  END_IT
}

bool test_every_answer_goes_where_the_command_came_from() {
  IT("a handler that answers and publishes more than once in a delivery gets every answer to the sender");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  class Talker final : public MqttBase {
  public:
    explicit Talker(Connectivity& connectivity) :
      MqttBase(connectivity, "probe") {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override { return true; }
    void messageArrivedCallback(JsonVariant /*message*/) override {
      (void)sendRetainedSubtopic("probe/availability", R"({"state":"online"})");
      (void)sendReply(R"({"part":1})");
      (void)sendResponse(Response::ACK, 7U);
    }
  };
  const Talker talker(connectivity);
  IS_TRUE(connectivity.init());
  const std::string shared = MqttTopics::getCommonSubtopic();
  ScriptedBroker broker;
  broker.publish("iot/stod/aabbccddeeff/" + shared, R"({"to":"probe","msg":{"cmd":"a"}})", false);
  runFor(connectivity, 3U);
  IS_EQUAL(countSent("iot/dtos/aabbccddeeff/" + shared + R"({"part":1})"), 1U);
  IS_EQUAL(countSent("iot/dtos/aabbccddeeff/" + shared + R"({"type":1,"cmd":7,"err":0})"), 1U);
  END_IT
}

bool test_a_command_waits_for_the_publish_it_came_during() {
  IT("a command whose end arrives while something is published is delivered after it, once");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  Answerer probe(connectivity, "probe");
  IS_TRUE(connectivity.init());
  ScriptedBroker broker;
  broker.publish("iot/stod/aabbccddeeff/probe", R"({"cmd":"a"})", false);
  const std::vector<uint8_t> rest(ScriptedBroker::toClient.end() - 5, ScriptedBroker::toClient.end());
  ScriptedBroker::toClient.resize(ScriptedBroker::toClient.size() - rest.size());
  runFor(connectivity, 1U);
  IS_TRUE(probe.commands.empty());
  ScriptedBroker::toClient.insert(ScriptedBroker::toClient.end(), rest.begin(), rest.end());
  IS_TRUE(connectivity.sendMqttMessage("other", R"({"t":1})"));
  IS_TRUE(probe.commands.empty());                                  // Its publisher may be in the middle of anything.
  IS_EQUAL(countSent(R"(other{"t":1})"), 1U);
  runFor(connectivity, 3U);
  IS_TRUE((probe.commands == std::vector<std::string>{ "a" }));
  IS_EQUAL(countSent(R"(iot/dtos/aabbccddeeff/probe{"type":1,"cmd":7,"err":0})"), 1U);
  END_IT
}

bool test_commands_wait_for_the_start_to_end() {
  IT("commands that come before the subscription is confirmed wait until every task has started");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  Answerer probe(connectivity, "probe");
  ScriptedBroker::duringSubscribe = []() -> void {
    ScriptedBroker broker;
    for(const char* const command : { R"({"cmd":"a"})", R"({"cmd":"b"})", R"({"cmd":"c"})" }) {
      broker.publish("iot/stod/aabbccddeeff/probe", command, false);
    }
  };
  const LogReader log;
  IS_TRUE(connectivity.init());
  IS_TRUE(probe.commands.empty());
  runFor(connectivity, 3U);
  IS_TRUE((probe.commands == std::vector<std::string>{ "a", "b" }));
  IS_TRUE(log.has("Dropped, too many at once: \"probe\""));
  END_IT
}

bool test_what_reaches_no_handler() {
  IT("an envelope to nobody is refused, a plain message to nobody and a broken one are ignored");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  Answerer probe(connectivity, "probe");
  IS_TRUE(connectivity.init());
  const std::string in = "iot/stod/aabbccddeeff/";
  const std::string shared = MqttTopics::getCommonSubtopic();
  const size_t before = ScriptedBroker::sent.size();
  ScriptedBroker broker;
  broker.publish(in + "nobody", R"({"cmd":"a"})", false);
  broker.publish(in + "probe", R"({"cmd":)", false);
  broker.publish(in + "probe", "", false);
  broker.publish(in, R"({"cmd":"a"})", false);
  broker.publish(in.substr(0U, in.size() - 1U), R"({"cmd":"a"})", false);
  broker.publish(in + std::string(MqttTopics::getSubtopicSize(), 'x'), R"({"to":"probe","msg":{"cmd":"a"}})", false);
  const LogReader log;
  for(uint8_t i = 0U; i < 6U; i++) { (void)connectivity.run(); }    // In no time: a ping would be in the way.
  IS_TRUE(ScriptedBroker::toClient.empty());
  IS_TRUE(log.has("Parsing failed for: \"probe\" -> IncompleteInput"));
  IS_FALSE(log.has("EmptyInput"));
  IS_TRUE(probe.commands.empty());
  IS_EQUAL(ScriptedBroker::sent.size(), before);
  broker.publish(in + shared, R"({"to":"nobody","msg":{"cmd":"a"}})", false);
  broker.publish(in + "probe", R"({"to":"probe","msg":{"cmd":"a"}})", false);
  runFor(connectivity, 3U);
  IS_TRUE(probe.commands.empty());
  IS_EQUAL(countSent(R"({"type":0,"cmd":0,"err":0})"), 2U);
  END_IT
}

bool test_a_handler_without_a_valid_subtopic_is_named() {
  IT("a handler whose subtopic is no good is counted in the log, and nothing is when all are");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  const Answerer good(connectivity, "good");
  LogReader log;
  IS_TRUE(connectivity.init());
  IS_TRUE(log.has("  0. good"));
  IS_FALSE(log.has("never registered"));
  const Answerer bad(connectivity, "");
  resetSession();
  log.clear();
  IS_TRUE(connectivity.init());
  IS_TRUE(log.has("  1 handler(s) never registered"));
  END_IT
}

bool test_refuses_a_topic_that_does_not_fit() {
  IT("publishes nothing on a topic cut short, nor without a topic or a payload");
  resetSession();
  NetworkHandler network;
  Connectivity connectivity(network, showState, armWatchdog);
  IS_TRUE(connectivity.init());
  const size_t before = ScriptedBroker::sent.size();
  const std::string tooLong(MqttTopics::getPublishTopicBufSize(), 'x');
  IS_FALSE(connectivity.sendMqttMessage(tooLong.c_str(), "{}"));
  IS_FALSE(connectivity.publishRetained(tooLong.c_str(), "{}"));
  IS_FALSE(connectivity.sendMqttMessage(nullptr, "{}"));
  IS_FALSE(connectivity.sendMqttMessage("probe", nullptr));
  IS_FALSE(connectivity.publishRetained(nullptr, "{}"));
  IS_FALSE(connectivity.publishRaw("topic", nullptr, false));
  IS_EQUAL(ScriptedBroker::sent.size(), before);
  IS_TRUE(connectivity.sendMqttMessage("probe", "{}"));
  IS_EQUAL(ScriptedBroker::sent.size(), before + 1U);
  END_IT
}

int main() {
  SUITE("Connectivity: sessions");
  test_a_power_up_waits_for_nothing();
  test_a_start_without_a_file_system();
  test_a_clock_that_comes_late();
  test_the_log_says_why();
  test_a_session_is_announced();
  test_a_broker_that_refuses_gets_no_announcement();
  test_the_waits_grow_and_stay();
  test_a_watchdog_reset_costs_a_rung();
  test_only_a_link_that_holds_clears_the_ladder();
  test_the_link_before_does_not_count_as_holding();
  test_connecting_does_not_count_as_holding();
  test_an_outage_is_reported_once();
  test_every_session_is_told_to_the_handlers();
  test_an_outage_without_a_clock();
  test_an_outage_within_one_pass_is_reported();
  test_no_attempt_without_a_network();
  test_restarts_after_hours_offline();
  test_a_stalled_link_does_not_hold_up_the_rest();
  test_a_slow_link_gets_everything_announced();
  test_a_stall_later_on_is_over_when_it_is_over();
  test_a_link_lost_while_announcing_is_a_failure();
  test_the_info_missed_at_the_start_follows();
  test_an_entity_that_cannot_be_sent_stops_no_other();
  test_an_envelope_reaches_its_handler();
  test_every_answer_goes_where_the_command_came_from();
  test_a_command_waits_for_the_publish_it_came_during();
  test_commands_wait_for_the_start_to_end();
  test_what_reaches_no_handler();
  test_a_handler_without_a_valid_subtopic_is_named();
  test_refuses_a_topic_that_does_not_fit();
  FINISH
}
