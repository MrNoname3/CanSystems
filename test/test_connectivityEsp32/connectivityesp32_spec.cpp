// The real Connectivity as the ESP32 builds it, on a scripted broker. What both parts share is
// tested in test_connectivity; here is what the ESP32 does its own way: the clock's first setting,
// the suites and the dates of the broker's certificate.
#define ESP32
#include "sync.hpp"          // With the real mutex, unlike the other suites.
#undef ESP32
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

#define ESP32
#define f_str c_str      // ArduinoJson has the flash strings on the parts only.
#undef delay
#define delay(ms) passTime(ms)
static void passTime(uint32_t ms);
#include "../../lib/connectivity/src/connectivity.cpp"
#include "connectivityRig.hpp"

static void resetEsp32() {
  resetRig();
  fakeSntpStatus = SNTP_SYNC_STATUS_COMPLETED;
  brokerCertificate = {};
  brokerCertificate.valid_from = { 2025, 12, 1, 0, 0, 0 };
  brokerCertificate.valid_to = { 2026, 3, 1, 0, 0, 0 };
}

bool test_connects_with_a_checked_certificate() {
  IT("connects with the stored certificate, the strong suites and the date check in place");
  resetEsp32();
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_TRUE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 1U);
  IS_TRUE(WiFiClientSecure::atConnect.anchors == caText);
  IS_FALSE(WiFiClientSecure::atConnect.insecure);
  IS_EQUAL(WiFiClientSecure::atConnect.handshakeTimeout, 15U);
  IS_EQUAL(WiFiClientSecure::atConnect.connectionTimeout, ConnectionLimits::tcpConnectMs);
  IS_EQUAL(WiFiClientSecure::handshakesWithoutHook, 0U);
  const std::vector<int32_t> allowed = {
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
  };
  IS_TRUE(WiFiClientSecure::atConnect.suites == allowed);
  END_IT
}

bool test_expired_certificate_gets_no_credentials() {
  IT("sends nothing to a broker whose certificate has expired");
  resetEsp32();
  fakeNow = buildTime + (90 * oneDay);
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_FALSE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 1U);
  IS_TRUE(ScriptedBroker::sent.empty());
  END_IT
}

bool test_start_waits_for_the_clock() {
  IT("does not start before NTP has answered, nor with a clock from before the firmware");
  resetEsp32();
  fakeSntpStatus = SNTP_SYNC_STATUS_RESET;
  NetworkHandler network;
  Connectivity unanswered(network, nullptr, armWatchdog);
  IS_FALSE(unanswered.init());
  fakeSntpStatus = SNTP_SYNC_STATUS_COMPLETED;
  fakeNow = buildTime - (2 * oneDay);
  Connectivity early(network, nullptr, armWatchdog);
  IS_FALSE(early.init());
  IS_TRUE(BootProgress::getCurrent() == BootStage::ClockSync);
  IS_EQUAL(ScriptedBroker::connects, 0U);
  END_IT
}

bool test_the_limits_come_before_the_watchdog() {
  IT("a broker that lets every step run out is given up before the watchdog bites");
  resetEsp32();
  NetworkHandler network;
  ScriptedBroker::reachable = false;
  ScriptedBroker::duringConnect = takeEveryLimit;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_FALSE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 1U);
  IS_FALSE(watchdogBit);
  IS_EQUAL(watchdogMs, WdtHandler::defaultTimeMs);
  END_IT
}

bool test_the_client_is_touched_under_the_lock_only() {
  IT("everything another task may call holds the lock while it uses the client, and gives it back");
  resetEsp32();
  static uint32_t unguarded = 0U;
  static uint32_t touched = 0U;
  unguarded = touched = 0U;
  const auto touch = []() -> void {
    touched++;
    if(ShimSemaphorePool::recursiveHeld == 0U) { unguarded++; }
  };
  ScriptedBroker::takesWrite = []() -> bool {
    touched++;
    if(ShimSemaphorePool::recursiveHeld == 0U) { unguarded++; }
    return true;
  };
  ScriptedBroker::whileSilent = touch;
  ScriptedBroker::duringConnect = touch;
  class Talker final : public MqttBase {
  public:
    explicit Talker(Connectivity& connectivity) :
      MqttBase(connectivity, "probe") {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override {
      return sendMessage("{}") && sendReply("{}") && sendResponse(Response::ACK) && sendRetainedSubtopic("probe/state", "{}") &&
             doPublishEntityDiscovery(HADiscovery::EntityConfig::sensor("probe", "{{ value_json.t }}"));
    }
    void messageArrivedCallback(JsonVariant /*message*/) override { (void)sendResponse(Response::ACK); }
  };
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  Talker talker(connectivity);
  IS_TRUE(connectivity.init());
  IS_EQUAL(ShimSemaphorePool::recursiveHeld, 0U);
  ScriptedBroker broker;
  broker.publish("iot/stod/aabbccddeeff/probe", "{}", false);
  runFor(connectivity, 60U);                                        // Long enough for a ping.
  touched = 0U;
  IS_TRUE(talker.run());
  IS_EQUAL(touched, 5U);
  IS_TRUE(connectivity.publishRaw("topic", "{}", false));
  connectivity.shutdownMqtt();
  IS_EQUAL(touched, 8U);                                            // One publish, a goodbye and the DISCONNECT.
  IS_EQUAL(unguarded, 0U);
  IS_EQUAL(ShimSemaphorePool::recursiveHeld, 0U);
  END_IT
}

bool test_an_entity_is_built_under_the_lock() {
  IT("the shared buffer an entity is built in belongs to one task until the entity has gone out");
  resetEsp32();
  NetworkHandler network;
  Connectivity connectivity(network, nullptr, armWatchdog);
  IS_TRUE(connectivity.init());
  static uint32_t depth = 0U;
  ScriptedBroker::takesWrite = []() -> bool {
    depth = ShimSemaphorePool::recursiveHeld;
    return true;
  };
  const HADiscovery::EntityConfig config = HADiscovery::EntityConfig::sensor("probe", "{{ value_json.t }}");
  IS_TRUE(connectivity.publishEntityDiscovery("probe", config));
  IS_EQUAL(depth, 2U);                                              // Taken around the building, and again around the publish.
  depth = 0U;
  IS_TRUE(connectivity.publishSubDeviceEntityDiscovery("probe", config, { "id", "name", "1", "topic", "probe", "hw", false }));
  IS_EQUAL(depth, 2U);
  END_IT
}

bool test_no_start_without_a_lock() {
  IT("does not start when there was no memory for the lock");
  resetEsp32();
  NetworkHandler network;
  ShimSemaphorePool::createFails = true;
  Connectivity connectivity(network, nullptr, armWatchdog);
  ShimSemaphorePool::createFails = false;
  IS_FALSE(connectivity.init());
  IS_EQUAL(ScriptedBroker::connects, 0U);
  END_IT
}

int main() {
  SUITE("Connectivity (ESP32)");
  test_connects_with_a_checked_certificate();
  test_expired_certificate_gets_no_credentials();
  test_start_waits_for_the_clock();
  test_the_limits_come_before_the_watchdog();
  test_the_client_is_touched_under_the_lock_only();
  test_an_entity_is_built_under_the_lock();
  test_no_start_without_a_lock();
  FINISH
}
