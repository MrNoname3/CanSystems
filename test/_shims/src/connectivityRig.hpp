#pragma once
// What the suites of the real connectivity.cpp share: the clock, the configuration files and one
// message handler. Included after connectivity.cpp, once per suite.
#include <stdlib.h>
#include <string>
#include <vector>
#include <LittleFS.h>
#include "BDDTest.h"

namespace {
  constexpr time_t buildTime = GIT_COMMIT_TIME;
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

  // The watchdog as Connectivity arms it, on the fake clock.
  uint32_t watchdogMs = 0U;                                         // 0 until it is armed.
  uint32_t watchdogArmedAt = 0U;
  bool watchdogBit = false;

  void armWatchdog(uint32_t timeMs) {
    watchdogMs = timeMs;
    watchdogArmedAt = fakeUptime;
  }

  void writeConfig() {
    const std::string config = std::string(R"({"ssid":"net","password":")") + wifiPassword + R"(","mqttUserName":")" + userName +
                               R"(","mqttPassword":")" + mqttPassword + R"(","mqttServerUrl":"broker.test","mqttServerPort":8883})";
    LittleFS.setFile(FileName::getMqttServerCredentialsLocation(), config);
    LittleFS.setFile(FileName::getMqttServerCertLocation(), caText);
  }

  void (*whileWaiting)() = nullptr;                                 // Called in every delay().

  /// @brief Collects what is logged while it lives.
  class LogReader final {
  public:
    LogReader() { HardwareSerial::printed = &text; }
    ~LogReader() { HardwareSerial::printed = nullptr; }
    [[nodiscard]] bool has(const std::string& part) const { return text.find(part) != std::string::npos; }
    void clear() { text.clear(); }

    LogReader(const LogReader&) = delete;
    LogReader& operator=(const LogReader&) = delete;
    LogReader(LogReader&&) = delete;
    LogReader& operator=(LogReader&&) = delete;

  private:
    std::string text;
  };

  /// @param restarted Whether there was a run before this one; after a power-up nothing is stored.
  void resetRig(bool restarted = true) {
    LittleFS.reset();
    writeConfig();
    WiFiClientSecure::resetState();
    ResetHandler::resetState();
    if(restarted) { RtcStore::write(RtcStore::Slot::BackoffStep, 0U); }
    whileWaiting = nullptr;
    fakeNow = buildTime + (30 * oneDay);
    setUptime(1000U);
    watchdogMs = 0U;
    watchdogBit = false;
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

  /// @brief What every step of an attempt takes at most, together.
  [[maybe_unused]] void takeEveryLimit() {
    passTime(ConnectionLimits::nameLookupMs + ConnectionLimits::tcpConnectMs + ConnectionLimits::tlsHandshakeMs +
             ConnectionLimits::sendMs + ConnectionLimits::brokerAnswersMs);
  }

  /// @brief Runs the connection for a while, a second at a time.
  [[maybe_unused]] void runFor(Connectivity& connectivity, uint32_t seconds) {
    for(uint32_t i = 0U; i < seconds; i++) {
      setUptime(fakeUptime + 1000U);
      (void)connectivity.run();
    }
  }
}  // namespace

// What delay() does in connectivity.cpp: time passes, and a watchdog that is not fed bites.
static void passTime(uint32_t ms) {
  setUptime(fakeUptime + ms);
  if(whileWaiting != nullptr) { whileWaiting(); }
  if((watchdogMs != 0U) && ((fakeUptime - watchdogArmedAt) >= watchdogMs)) { watchdogBit = true; }
}

// The definitions below take the place of the C library's and the core's.
extern "C" time_t time(time_t* out) {
  if(out != nullptr) { *out = fakeNow; }
  return fakeNow;
}
