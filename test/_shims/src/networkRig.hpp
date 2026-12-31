#pragma once
// What the suites of the real networkHandler.cpp share: the clock, the configuration file and the
// log. Included after networkHandler.cpp, once per suite.
#include <algorithm>
#include <string>
#include <vector>
#include <LittleFS.h>
#include "BDDTest.h"

namespace {
  using Interface = NetworkHandler::Interface;
  using Calls = std::vector<std::string>;

  constexpr uint32_t startMs = 0xFFFFF000U;                         // The waits begin shortly before millis() starts over.
  uint32_t uptime = 0U;                                             // What millis() answers.
  void (*whileWaiting)() = nullptr;                                 // Called in every yield().

  void resetRig() {
    LittleFS.reset();
    LittleFS.setFile(FileName::getMqttServerCredentialsLocation(), R"({"ssid":"net","password":"secret-word"})");
    NetworkModel::reset();
    uptime = startMs;
    setFakeMillis(uptime);
    whileWaiting = nullptr;
    BootProgress::set(BootStage::Banner);
  }

  uint32_t waitedMs() { return uptime - startMs; }

  /// @brief The error state with one error in it.
  uint16_t error(uint8_t bit) { return static_cast<uint16_t>(1U << bit); }

  [[maybe_unused]] bool wasTold(const std::string& call) {
    return std::find(NetworkModel::calls.begin(), NetworkModel::calls.end(), call) != NetworkModel::calls.end();
  }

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
}  // namespace

// What yield() does in networkHandler.cpp.
static void passTime() {
  uptime += 10U;
  setFakeMillis(uptime);
  if(whileWaiting != nullptr) { whileWaiting(); }
}
