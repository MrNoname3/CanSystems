// The real Connectivity as the ESP8266 builds it, on a scripted broker: what it takes to connect at
// all, what it connects with, and what reaches a handler. The libraries' headers come first, so that
// only the TLS side is the ESP8266's.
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

bool test_connects_with_a_checked_certificate() {
  IT("connects to the configured broker, judged by the stored certificate");
  resetRig();
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_TRUE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 1U);
  IS_TRUE(ScriptedBroker::wasSent(mqttPassword));
  IS_TRUE(ScriptedBroker::lastHost == "broker.test");
  IS_EQUAL(ScriptedBroker::lastPort, 8883U);
  IS_TRUE(WiFiClientSecure::atConnect.anchors == caText);
  IS_FALSE(WiFiClientSecure::atConnect.insecure);
  IS_EQUAL(WiFiClientSecure::atConnect.handshakeTimeout, 15U);
  END_IT
}

bool test_offers_only_the_strong_suites() {
  IT("offers TLS 1.3 and 1.2 with forward-secret AEAD suites and nothing else");
  resetRig();
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_TRUE(connectivity.init());
  const TlsSetup& client = WiFiClientSecure::atConnect;
  IS_TRUE(client.tls13);
  IS_EQUAL(client.lowest, static_cast<uint32_t>(BR_TLS12));
  IS_EQUAL(client.highest, static_cast<uint32_t>(BR_TLS12));
  const std::vector<uint16_t> allowed = {
    BR_TLS13_CHACHA20_POLY1305_SHA256,
    BR_TLS13_AES_128_GCM_SHA256,
    BR_TLS13_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
  };
  IS_TRUE(client.suites == allowed);
  END_IT
}

bool test_no_connection_without_a_certificate() {
  IT("does not connect without a certificate to judge the broker by");
  resetRig();
  LittleFS.remove(FileName::getMqttServerCertLocation());
  NetworkHandler network;
  Connectivity missing(network, nullptr, armWatchdog);
  IS_FALSE(missing.init());
  LittleFS.setFile(FileName::getMqttServerCertLocation(), "");
  Connectivity empty(network, nullptr, armWatchdog);
  IS_FALSE(empty.init());
  LittleFS.setFile(FileName::getMqttServerCertLocation(), "damaged");
  Connectivity damaged(network, nullptr, armWatchdog);
  IS_FALSE(damaged.init());
  IS_TRUE(BootProgress::getCurrent() == BootStage::Certificate);
  IS_EQUAL(ScriptedBroker::connects, 0U);
  END_IT
}

bool test_no_connection_without_the_suite_list() {
  IT("does not connect when the list of suites could not be set");
  resetRig();
  WiFiClientSecure::ciphersFail = true;
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_FALSE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 0U);
  END_IT
}

bool test_failed_start_climbs_the_ladder() {
  IT("a failed start stores a longer wait for the next one");
  resetRig();
  ScriptedBroker::reachable = false;
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_FALSE(connectivity.init());
  uint8_t step = 0U;
  IS_TRUE(RtcStore::read(RtcStore::Slot::BackoffStep, step));
  IS_EQUAL(step, 1U);
  IS_TRUE(ScriptedBroker::sent.empty());
  END_IT
}

bool test_commands_reach_their_handler_unless_retained() {
  IT("a command reaches its handler, a retained one does not");
  resetRig();
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  Recorder probe(connectivity);
  IS_TRUE(connectivity.init());
  ScriptedBroker broker;
  broker.publish("iot/stod/aabbccddeeff/probe", R"({"cmd":"old"})", true);
  broker.publish("iot/stod/aabbccddeeff/probe", R"({"cmd":"new"})", false);
  runFor(connectivity, 5U);
  IS_EQUAL(probe.commands.size(), 1U);
  IS_TRUE(probe.commands[0] == "new");
  END_IT
}

bool test_no_password_in_the_log() {
  IT("prints no password, on a start that works or on one that fails");
  resetRig();
  std::string log;
  HardwareSerial::printed = &log;
  NetworkHandler network;
  Connectivity works(network, nullptr, armWatchdog);
  const bool started = works.init();
  runFor(works, 5U);
  ScriptedBroker::reachable = false;
  Connectivity fails(network, nullptr, armWatchdog);
  const bool startedAgain = fails.init();
  HardwareSerial::printed = nullptr;
  IS_TRUE(started);
  IS_FALSE(startedAgain);
  IS_TRUE(log.find("broker.test") != std::string::npos);
  IS_TRUE(log.find(mqttPassword) == std::string::npos);
  IS_TRUE(log.find(wifiPassword) == std::string::npos);
  END_IT
}

bool test_start_waits_for_a_plausible_clock() {
  IT("does not start with a clock from before the firmware");
  resetRig();
  fakeNow = buildTime - (2 * oneDay);
  NetworkHandler network;
  Connectivity early(network, nullptr, armWatchdog);
  IS_FALSE(early.init());
  IS_TRUE(BootProgress::getCurrent() == BootStage::ClockSync);
  IS_EQUAL(ScriptedBroker::connects, 0U);
  // A commit made with a clock that runs a little ahead still starts.
  fakeNow = buildTime - (oneDay / 2);
  Connectivity ahead(network, nullptr, armWatchdog);
  IS_TRUE(ahead.init());
  END_IT
}

bool test_reconnect_needs_a_plausible_clock() {
  IT("does not reconnect while the clock is set back, and does once it is right again");
  resetRig();
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_TRUE(connectivity.init());
  fakeNow = buildTime - (400 * oneDay);
  ScriptedBroker::up = false;
  runFor(connectivity, 600U);
  IS_EQUAL(ScriptedBroker::connects, 1U);
  fakeNow = buildTime + oneDay;
  runFor(connectivity, 600U);
  IS_EQUAL(ScriptedBroker::connects, 2U);
  IS_TRUE(ScriptedBroker::up);
  END_IT
}

bool test_the_limits_come_before_the_watchdog() {
  IT("a broker that lets every step run out is given up before the watchdog bites, at start and later");
  resetRig();
  NetworkHandler network;
  ScriptedBroker::reachable = false;
  ScriptedBroker::duringConnect = takeEveryLimit;
  Connectivity fails(network, nullptr, armWatchdog);
  IS_FALSE(fails.init());
  IS_FALSE(watchdogBit);
  IS_EQUAL(watchdogMs, WdtHandler::defaultTimeMs);

  resetRig();
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_TRUE(connectivity.init());
  IS_EQUAL(watchdogMs, WdtHandler::defaultTimeMs);
  ScriptedBroker::up = false;
  ScriptedBroker::reachable = false;
  ScriptedBroker::duringConnect = takeEveryLimit;
  setUptime(fakeUptime + 60000U);
  armWatchdog(WdtHandler::defaultTimeMs);
  (void)connectivity.run();
  (void)connectivity.run();
  setUptime(fakeUptime + 60000U);
  armWatchdog(WdtHandler::defaultTimeMs);
  (void)connectivity.run();
  IS_EQUAL(ScriptedBroker::connects, 3U);
  IS_FALSE(watchdogBit);
  IS_EQUAL(watchdogMs, WdtHandler::defaultTimeMs);
  END_IT
}

static bool failsWithTheUsualWatchdog(void (*breakStep)(NetworkHandler& network)) {
  resetRig();
  NetworkHandler network;
  breakStep(network);
  Connectivity connectivity(network, nullptr, armWatchdog);
  return !connectivity.init() && (watchdogMs == WdtHandler::defaultTimeMs);
}

// The tasks after this one still start before the restart that follows.
bool test_a_failed_start_leaves_no_long_watchdog() {
  IT("a start that fails at any step leaves the watchdog at its usual time");
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler& network) -> void { network.available = false; }));
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler&) -> void { fakeNow = buildTime - (2 * oneDay); }));
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler&) -> void { LittleFS.remove(FileName::getMqttServerCredentialsLocation()); }));
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler& network) -> void { network.hasMac = false; }));
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler&) -> void { LittleFS.remove(FileName::getMqttServerCertLocation()); }));
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler&) -> void { WiFiClientSecure::ciphersFail = true; }));
  IS_TRUE(failsWithTheUsualWatchdog([](NetworkHandler&) -> void { ScriptedBroker::reachable = false; }));
  END_IT
}

bool test_waits_before_connecting_outlast_no_watchdog() {
  IT("neither the longest wait after failures nor a clock that never comes reaches the watchdog");
  resetRig();
  RtcStore::write(RtcStore::Slot::BackoffStep, 6U);
  NetworkHandler network;
  Connectivity waits(network, nullptr, armWatchdog);
  armWatchdog(WdtHandler::defaultTimeMs);                           // As the startup leaves it.
  const uint32_t startMs = fakeUptime;
  IS_TRUE(waits.init());
  IS_TRUE((fakeUptime - startMs) >= 300000U);
  IS_FALSE(watchdogBit);
  resetRig();
  fakeNow = buildTime - (2 * oneDay);
  Connectivity unanswered(network, nullptr, armWatchdog);
  IS_FALSE(unanswered.init());
  IS_FALSE(watchdogBit);
  END_IT
}

int main() {
  SUITE("Connectivity (ESP8266)");
  test_connects_with_a_checked_certificate();
  test_offers_only_the_strong_suites();
  test_no_connection_without_a_certificate();
  test_no_connection_without_the_suite_list();
  test_failed_start_climbs_the_ladder();
  test_commands_reach_their_handler_unless_retained();
  test_no_password_in_the_log();
  test_start_waits_for_a_plausible_clock();
  test_reconnect_needs_a_plausible_clock();
  test_the_limits_come_before_the_watchdog();
  test_a_failed_start_leaves_no_long_watchdog();
  test_waits_before_connecting_outlast_no_watchdog();
  FINISH
}
