#pragma once
// What the suites of the real connectivity.cpp share: the clock, the configuration files and one
// message handler. Included after connectivity.cpp, once per suite.
#include <stdlib.h>
#include <string>
#include <vector>
#include <LittleFS.h>
#include "BDDTest.h"

namespace {
  constexpr time_t buildTime = 1767225600;                          // 2026-01-01 00:00 UTC.
  constexpr time_t oneDay = 86400;
  const char* const userName = "test-user";
  const char* const mqttPassword = "mqtt-test-password";
  const char* const wifiPassword = "wifi-test-password";
  const char* const caText = "test certificate";

  time_t fakeNow = 0;                                               // What time() answers.
  uint32_t fakeUptime = 0U;                                         // What millis() answers.

  void setUptime(uint32_t ms) {
    fakeUptime = ms;
    setFakeMillis(ms);
  }

  /// @brief Lets a wait on the clock run out: the watchdog is fed on every turn of one.
  void feedWatchdog() { setUptime(fakeUptime + 1000U); }

  void writeConfig() {
    const std::string config = std::string(R"({"ssid":"net","password":")") + wifiPassword + R"(","mqttUserName":")" + userName +
                               R"(","mqttPassword":")" + mqttPassword + R"(","mqttServerUrl":"broker.test","mqttServerPort":8883})";
    LittleFS.setFile(FileName::getMqttServerCredentialsLocation(), config);
    LittleFS.setFile(FileName::getMqttServerCertLocation(), caText);
  }

  void resetRig() {
    LittleFS.reset();
    writeConfig();
    WiFiClientSecure::resetState();
    ResetHandler::resetState();
    RtcStore::write(RtcStore::Slot::BackoffStep, 0U);
    fakeNow = buildTime + (30 * oneDay);
    setUptime(1000U);
  }

  /// @brief Remembers what reaches it.
  class Recorder final : public MqttBase {
  public:
    explicit Recorder(Connectivity& connectivity) :
      MqttBase(connectivity, "probe") {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override { return true; }
    void messageArrivedCallback(JsonVariant message) override { commands.emplace_back(message["cmd"] | ""); }

    std::vector<std::string> commands;
  };

  /// @brief Runs the connection for a while, a second at a time.
  [[maybe_unused]] void runFor(Connectivity& connectivity, uint32_t seconds) {
    for(uint32_t i = 0U; i < seconds; i++) {
      setUptime(fakeUptime + 1000U);
      (void)connectivity.run();
    }
  }
}  // namespace

// The definitions below take the place of the C library's and the core's.
extern "C" time_t time(time_t* out) {
  if(out != nullptr) { *out = fakeNow; }
  return fakeNow;
}
