// The 433 MHz node as a whole: RfHandler on the real RCSwitch driver, with commands coming in over
// MQTT and remotes, noise and collisions on the air. Every other suite gives the handler the
// shim's driver, so this one renames that shim out of the way first.
#define RCSwitch ShimRCSwitch
#include "RCSwitch.h"
#undef RCSwitch
#include "../../lib/RCSwitch/src/RCSwitch.cpp"    // NOLINT(bugprone-suspicious-include)
#include "../../lib/rfHandler/src/rfHandler.cpp"  // NOLINT(bugprone-suspicious-include)
#include "Arduino.h"
#include "BDDTest.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <random>
#include <string>
#include <vector>

namespace {
  constexpr uint8_t rxPin = 4U;
  constexpr uint8_t txPin = 5U;

  /// @brief Microseconds the transmitter pin was held since the recording began.
  uint64_t airTime() {
    uint64_t sum = 0U;
    for(uint32_t i = 0U; i < recordedPulseCount(); i++) { sum += recordedPulses()[i].microseconds; }
    return sum;
  }

  /// @brief Time the carrier is on, in microseconds from the start of the scene.
  struct Burst {
    uint64_t from;
    uint64_t to;
  };

  /// @brief What is on the air, and the receiver listening to it.
  class Air {
  public:
    explicit Air(uint32_t seed) :
      random(seed) {}

    uint32_t between(uint32_t low, uint32_t high) { return std::uniform_int_distribution<uint32_t>(low, high)(random); }

    /// @brief One press of a remote's button: its code `repeats` times over, each pulse off by up to `jitter` percent.
    void press(uint64_t at, uint32_t code, uint32_t pulse, uint32_t repeats, uint32_t jitter) {
      const auto hold = [&](uint32_t parts) -> uint64_t {
        const uint32_t length = pulse * parts;
        const uint32_t off = (length * jitter) / 100U;
        return between(length - off, length + off);
      };
      for(uint32_t k = 0U; k < repeats; k++) {
        bursts.push_back({ at, at + pulse });
        at += pulse + hold(31U);
        for(uint32_t i = 24U; i-- > 0U;) {
          const bool one = ((code >> i) & 1U) != 0U;
          const uint64_t on = hold(one ? 3U : 1U);
          bursts.push_back({ at, at + on });
          at += on + hold(one ? 1U : 3U);
        }
      }
      bursts.push_back({ at, at + pulse });
    }

    /// @brief The random pulses a receiver puts out while it hears nobody, from `from` to `to`.
    void noise(uint64_t from, uint64_t to, uint32_t shortest, uint32_t longest) {
      while(from < to) {
        const uint64_t on = between(shortest, longest);
        bursts.push_back({ from, from + on });
        from += on + between(shortest, longest);
      }
    }

    /// @brief Plays the scene to the receiver, with the main loop coming by every `loopMs`.
    void play(Task& task, uint32_t loopMs) {
      std::sort(bursts.begin(), bursts.end(), [](const Burst& a, const Burst& b) -> bool { return a.from < b.from; });
      uint64_t nextLoop = clock + loopMs * 1000ULL;
      const auto edge = [&](uint64_t at) -> void {
        while(nextLoop <= at) {
          setFakeMillis(static_cast<uint32_t>(nextLoop / 1000U));
          (void)task.run();
          nextLoop += loopMs * 1000ULL;
        }
        setFakeMicros(static_cast<uint32_t>(at));
        triggerInterrupt(rxPin);
      };
      for(size_t i = 0U; i < bursts.size();) {      // Carriers that overlap are one to the receiver.
        uint64_t end = bursts[i].to;
        const uint64_t start = bursts[i].from;
        for(i++; (i < bursts.size()) && (bursts[i].from <= end); i++) { end = std::max(end, bursts[i].to); }
        edge(clock + start);
        edge(clock + end);
        last = clock + end;
      }
      edge(last + 500000U);
      for(uint8_t i = 0U; i < 3U; i++) { (void)task.run(); }
      clock = last + 1000000U;
      bursts.clear();
    }

  private:
    std::mt19937 random;
    std::vector<Burst> bursts;
    uint64_t clock = 0U;
    uint64_t last = 0U;
  };

  /// @brief A node with its receiver on the air; the receiver's state is shared, so there is one.
  struct Node {
    Connectivity connectivity;
    RfHandler handler{ connectivity, "rf433", rxPin, txPin };
  };

  bool isReportOf(const std::string& message, uint32_t code) {
    return message.find("\"Data\":" + std::to_string(code) + ",\"Bits\":24,") != std::string::npos;
  }

  void sendCommand(RfHandler& handler, uint64_t data, uint32_t bits, uint32_t protocol, uint32_t pulse) {
    JsonDocument command;
    command["Data"] = data;
    command["Bits"] = bits;
    command["Protocol"] = protocol;
    command["Pulse"] = pulse;
    handler.messageArrivedCallback(command.as<JsonVariant>());
  }
}  // namespace

bool test_a_press_is_reported_once_and_at_once() {
  IT("one press of a button is one report, and the silence or noise behind it brings no other");
  Node node;
  Air air(1U);
  bool once = true;
  for(uint32_t n = 0U; once && (n < 400U); n++) {
    MqttBase::resetState();
    const uint32_t code = air.between(1U, 0xFFFFFFU);
    if((n & 1U) != 0U) { air.noise(0U, 100000U, 30U, 2000U); }
    air.press(101000U, code, air.between(250U, 450U), 8U, n & 1U);
    air.play(node.handler, air.between(1U, 30U));
    once = (MqttBase::messageCount == 1) && isReportOf(MqttBase::lastMessage, code);
    air.noise(0U, 200000U, 30U, 2000U);             // Something else is heard, over a second later.
    air.play(node.handler, 5U);
    once = once && (MqttBase::messageCount == 1);
  }
  IS_TRUE(once);
  END_IT
}

bool test_noise_is_no_code() {
  IT("an hour of a receiver's own noise is not taken for a code");
  Node node;
  Air air(2U);
  MqttBase::resetState();
  for(uint32_t minute = 0U; minute < 60U; minute++) {
    air.noise(0U, 60000000U, 30U + 70U * (minute % 3U), 1000U << (minute % 4U));
    air.play(node.handler, 5U);
  }
  IS_EQUAL(MqttBase::messageCount, 0);
  END_IT
}

bool test_colliding_remotes_do_not_flood() {
  IT("two remotes on top of each other are heard as soon as one is alone, and cost few reports");
  Node node;
  Air air(3U);
  uint32_t heard = 0U;
  int32_t most = 0;
  for(uint32_t n = 0U; n < 200U; n++) {
    MqttBase::resetState();
    const uint32_t second = air.between(1U, 0xFFFFFFU);
    air.press(1000U, air.between(1U, 0xFFFFFFU), 350U, 8U, 1U);
    air.press(200000U, second, 350U, 10U, 1U);      // The first one stops halfway through this.
    air.play(node.handler, 5U);
    if(isReportOf(MqttBase::lastMessage, second)) { heard++; }
    most = std::max(most, static_cast<int32_t>(MqttBase::messageCount));
  }
  IS_TRUE(heard >= 190U);
  IS_TRUE(most <= 3);
  END_IT
}

bool test_no_command_holds_the_loop_longer_than_the_longest_frame() {
  IT("no command, whatever came before it, keeps the transmitter on longer than the longest frame takes");
  constexpr uint32_t values[] = { 0U, 1U, 2U, 24U, 49U, 50U, 64U, 65U, 350U, 1000U, 1001U, 65535U, 65536U, 0x7FFFFFFFU, 0x80000000U, 0xFFFFFFFFU };
  // The header, 32 pulse lengths, and 64 bits of four each, at the longest pulse, five times over.
  constexpr uint64_t longest = 5U * (32U + (64U * 4U)) * 1000U;
  Node node;
  uint64_t worst = 0U;
  for(const uint32_t before : values) {
    for(const uint32_t bits : values) {
      for(const uint32_t protocol : values) {
        for(const uint32_t pulse : values) {
          sendCommand(node.handler, 1U, 0U, 0U, before);   // Leaves its pulse length behind.
          sendCommand(node.handler, UINT64_MAX, bits, protocol, pulse);
          (void)node.handler.run();
          recordPulsesOn(txPin);
          (void)node.handler.run();
          worst = std::max(worst, airTime());
          stopRecordingPulses();
        }
      }
    }
  }
  IS_EQUAL(worst, longest);
  END_IT
}

bool test_a_flood_of_commands_sends_one_a_pass() {
  IT("a flood of commands sends one frame a pass, and the queue's worth at the end");
  Node node;
  recordPulsesOn(txPin);
  for(uint32_t pass = 0U; pass < 10U; pass++) {
    for(uint32_t i = 0U; i < 50U; i++) { sendCommand(node.handler, i + 1U, 24U, 1U, 350U); }
    (void)node.handler.run();
  }
  constexpr uint64_t frame = 5U * (32U + (24U * 4U)) * 350U;
  const uint64_t duringFlood = airTime();
  for(uint32_t pass = 0U; pass < 10U; pass++) { (void)node.handler.run(); }
  const uint64_t inAll = airTime();
  stopRecordingPulses();
  IS_EQUAL(duringFlood, 10U * frame);
  IS_EQUAL(inAll, 13U * frame);
  END_IT
}

int main() {
  SUITE("433 MHz node");
  test_a_press_is_reported_once_and_at_once();
  test_noise_is_no_code();
  test_colliding_remotes_do_not_flood();
  test_no_command_holds_the_loop_longer_than_the_longest_frame();
  test_a_flood_of_commands_sends_one_a_pass();
  FINISH
}
