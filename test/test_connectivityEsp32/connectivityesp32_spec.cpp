// The real Connectivity as the ESP32 builds it, on a scripted broker. What both parts share is
// tested in test_connectivity; here is what the ESP32 does its own way: the clock's first setting,
// the suites and the dates of the broker's certificate.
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
#include "sync.hpp"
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

int main() {
  SUITE("Connectivity (ESP32)");
  test_connects_with_a_checked_certificate();
  test_expired_certificate_gets_no_credentials();
  test_start_waits_for_the_clock();
  test_the_limits_come_before_the_watchdog();
  FINISH
}
