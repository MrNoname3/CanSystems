// The real gateway and the real CAN node on one simulated bus: CanMqttGateway over the ESP32's
// controller at one end, CanHandlerAtmega328P with its OTA and its flash driver over the MCP2515 at
// the other. Frames get lost, doubled and swapped, either end restarts at any time, and firmware is
// sent again and again. What counts is what is in the flash when the node starts from it, and what
// the gateway says became of it. Every run is the same: a failure names the seed and the step.
#include "canMqttGateway.hpp"
#include "testCan.hpp"
#include "debugLedHandler.hpp"
#include "resetHandler.hpp"
#include "crc16.hpp"
#include "Arduino.h"
#include "EEPROM.h"
#include "LittleFS.h"
#include "SPI.h"
#include "SPIFlash.h"
#include "BDDTest.h"
#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <vector>

// The node's sources as the AVR builds them, by other names: the gateway's half and the stand-ins
// for the flash driver and the reset are in this program too.
namespace {
  /// @brief The reset: what the node was doing ends here.
  class NodeReset {
  public:
    enum class RestartCause : uint8_t { Unspecified = 0U,
                                        InitFailed,
                                        CommandedOverCan,
                                        OtaComplete,
                                        CanIdChanged };
    static void restartMCU(RestartCause cause) { throw cause; }
    static uint8_t getResetReason() { return 0U; }
  };
}  // namespace
#define ARDUINO_ARCH_AVR
#define MASTER_CAN_ADDRESS 10U
#define SPIFlash NodeFlash
#define OTA NodeOta
#define CanHandler NodeCanHandler
#define ResetHandler NodeReset
#define __FlashStringHelper char
#define getSpacerStr getSectionSeparator                         // The one name only the AVR has.
#include "../../lib/SPIFlash/src/SPIFlash.h"
#include "../../lib/SPIFlash/src/SPIFlash.cpp"                  // NOLINT(bugprone-suspicious-include)
#include "../../lib/ota/src/ota.hpp"
#include "../../lib/ota/src/ota.cpp"                            // NOLINT(bugprone-suspicious-include)
#include "../../lib/canHandler/src/canHandlerAtmega328P.cpp"    // NOLINT(bugprone-suspicious-include)
#undef ResetHandler
#undef CanHandler
#undef OTA
#undef SPIFlash
#undef ARDUINO_ARCH_AVR

namespace {
  constexpr uint16_t masterId = 10U;
  constexpr uint16_t nodeId = 26U;
  constexpr uint8_t canCsPin = 10U;
  constexpr uint8_t canIntPin = 2U;
  constexpr uint8_t flashCsPin = 8U;
  constexpr uint32_t minuteMs = 60000U;
  using RestartCause = NodeReset::RestartCause;

  uint32_t state = 1U;
  uint32_t random32() {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return state;
  }
  /// @param steps 0 for never.
  bool onceIn(uint32_t steps) { return (steps != 0U) && ((random32() % steps) == 0U); }

  const char* broken = nullptr;                                     // The first rule found broken.
  void rule(bool kept, const char* name) {
    if(!kept && (broken == nullptr)) { broken = name; }
  }

  uint32_t now = 0U - (4U * 60000U);                                // millis() starts over soon after the first start.
  void pass(uint32_t ms) {
    now = millis() + ms;                                            // The models move the clock as well.
    setFakeMillis(now);
  }

  using Frame = Mcp2515Model::Frame;

  /// @brief One way over the bus, with what can become of a frame there.
  class Lane {
  public:
    void send(const Frame& frame, uint32_t faults) {
      if(onceIn(faults)) { return; }
      queue.push_back(frame);
      if(onceIn(faults)) { queue.push_back(frame); }
      if((queue.size() > 1U) && onceIn(faults)) { std::swap(queue.back(), queue[queue.size() - 2U]); }
    }
    std::deque<Frame> queue;
  };
  Lane toNode;
  Lane toGateway;

  /// @brief The node with its flash and its EEPROM, which outlive its restarts.
  class Node {
  public:
    Node() {
      digitalWrite(flashCsPin, HIGH);                               // The board's pull-up.
      flash.setJedecId(0xEF40U);
      flash.setDensityCode(16U);
      attachSpiFlash(&flash, flashCsPin);
      during([]() -> void {
        struct __attribute__((packed)) Ids {
          uint16_t master;
          uint16_t local;
        } ids{ masterId, nodeId };
        (void)EEPROMHandler<Ids, 0U>::save(&ids);
      });
    }

    void run() {
      if(!handler) {
        if((millis() - downSince) < 300U) {
          mcp2515.reset();
          return;
        }
        during([this]() -> void {
          handler = std::make_unique<CanHandlerAtmega328P>(led, canCsPin, canIntPin, flashCsPin);
          if(!handler->init()) { NodeReset::restartMCU(RestartCause::InitFailed); }
        });
      }
      const bool waiting = (mcp2515.reg(Mcp2515Model::regCanIntf) & 0x03U) != 0U;
      digitalWrite(canIntPin, waiting ? LOW : HIGH);
      during([this]() -> void {
        if(handler) { (void)handler->run(); }
      });
      const std::vector<Frame> frames = mcp2515.takeTransmitted();
      sent.insert(sent.end(), frames.begin(), frames.end());
    }

    /// @brief Ends whatever it was doing.
    void fall() {
      handler.reset();
      downSince = millis();
    }

    void receive(const Frame& frame) {
      const uint32_t filter = (static_cast<uint32_t>(mcp2515.reg(0x02U)) << 8U) | mcp2515.reg(0x03U);   // RXF0EID8, RXF0EID0
      if(!handler || ((frame.id & 0x3FFU) != filter)) { return; }
      const uint8_t flags = mcp2515.reg(Mcp2515Model::regCanIntf);
      if((flags & 0x01U) == 0U) {
        mcp2515.deliverExtendedFrame(0U, frame.id, frame.data, 8U);
      } else if((flags & 0x02U) == 0U) {
        mcp2515.deliverExtendedFrame(1U, frame.id, frame.data, 8U);
      } else {
        overflows++;
      }
    }

    [[nodiscard]] bool holds(const std::string& image) const {
      return flash.holds(0U, reinterpret_cast<const uint8_t*>(image.data()), static_cast<uint16_t>(image.size()));
    }
    /// @brief Whether the bootloader would take what the flash holds for a program.
    [[nodiscard]] bool looksBootable() const { return (flash.byteAt(0U) != 0xFFU) || (flash.byteAt(1U) != 0xFFU); }

    SpiFlashModel flash;
    std::vector<Frame> sent;
    uint32_t updates = 0U;                                          // Restarts into new firmware.
    uint32_t failures = 0U;                                         // Starts that did not succeed.
    uint32_t overflows = 0U;

  private:
    /// @brief Runs the node's code on its own EEPROM, up to a restart if there is one.
    template<typename Code>
    void during(Code code) {
      std::swap(EEPROM, cells);
      try {
        code();
      } catch(const RestartCause& cause) {
        // What the controller has not been seen to send goes down with the node.
        std::vector<Frame> frames = mcp2515.takeTransmitted();
        for(uint8_t buffer = 0U; (buffer < 3U) && !frames.empty(); buffer++) {
          if((mcp2515.reg(Mcp2515Model::txCtrl(buffer)) & Mcp2515Model::flagTxReq) != 0U) { frames.pop_back(); }
        }
        sent.insert(sent.end(), frames.begin(), frames.end());
        if(cause == RestartCause::OtaComplete) { updates++; }
        if(cause == RestartCause::InitFailed) { failures++; }
        fall();
      }
      std::swap(EEPROM, cells);
    }

    DebugLedHandler led{ 4U, HIGH };
    EEPROMClass cells;
    std::unique_ptr<CanHandlerAtmega328P> handler;
    uint32_t downSince = 0U;
  };

  class Gateway final : public CanMqttGateway {
  public:
    Gateway(CanHandler& canHandler, uint16_t clientCanId, Connectivity& connectivity, const char* subtopic) :
      CanMqttGateway(canHandler, clientCanId, connectivity, subtopic, FileName::getCanAlertFwLocation()) {}

  private:
    bool initLocal() override { return true; }
    bool runLocal() override { return true; }
    void messageArrivedCallback(JsonVariant /*payloadJson*/) override {}
    void processCanFrameArrived(const CanHandler::CanFrame& /*canFrame*/) override {}
  };

  /// @brief Both ends and the bus between them, for the whole program: the gateway's drivers stay
  /// registered for good.
  struct Link {
    Link() {
      struct __attribute__((packed)) Ids {
        uint16_t master;
        uint16_t local;
      } ids{ masterId, masterId };
      (void)EEPROMHandler<Ids, 0U>::save(&ids);
      rule(can.handler.init(), "the gateway's controller starts");
      rule(static_cast<Task&>(gateway).init() && static_cast<Task&>(silent).init(), "the gateway's drivers start");
    }

    /// @brief One pass of everything.
    /// @param faults Once in how many frames each fault comes, 0 for never.
    void step(uint32_t faults) {
      const bool idle = toNode.queue.empty() && toGateway.queue.empty();
      quiet = idle ? (quiet + 1U) : 0U;
      pass((quiet > 20U) ? (1U + (random32() % 300U)) : (random32() % 4U));
      if(onceIn((faults == 0U) ? 0U : 20000U)) { node.fall(); }
      const bool wasBusy = gateway.isOtaInProgress();
      (void)can.handler.run();
      (void)static_cast<Task&>(gateway).run();
      (void)static_cast<Task&>(silent).run();
      if(!wasBusy && gateway.isOtaInProgress()) { started++; }
      const std::vector<Esp32CanModel::SentFrame> frames = esp32Can.transmitted();
      esp32Can.clearTransmitted();
      for(const Esp32CanModel::SentFrame& out : frames) {
        Frame frame;
        frame.id = out.id;
        memcpy(frame.data, out.data, sizeof(frame.data));
        // As good as a cell of the flash that took the wrong value.
        const bool isPiece = ((frame.id >> 10U) & 0x1FFU) == static_cast<uint32_t>(CanCmd::OTA_SEND);
        if(isPiece && onceIn(faults)) { frame.data[3] ^= 0x10U; }
        toNode.send(frame, faults);
      }
      for(uint32_t count = random32() % 4U; (count > 0U) && !toNode.queue.empty(); count--) {
        node.receive(toNode.queue.front());
        toNode.queue.pop_front();
      }
      if(!onceIn(4U)) { node.run(); }
      for(const Frame& frame : node.sent) { toGateway.send(frame, faults); }
      node.sent.clear();
      while(!toGateway.queue.empty()) {
        esp32Can.queueExtendedFrame(toGateway.queue.front().id, toGateway.queue.front().data, 8U);
        esp32TriggerCanInterrupt();
        toGateway.queue.pop_front();
      }
      judge();
    }

    /// @brief Uploads a new image, as the file transfer does once it is checked.
    void upload() {
      if(OtaRegistry::isFileInUse(FileName::getCanAlertFwLocation())) { return; }
      image.assign(1U + (random32() % 900U), '\0');
      std::generate(image.begin(), image.end(), []() -> char { return static_cast<char>(random32() >> 8U); });
      image[0] = 0x0C;                                              // A program starts with a jump.
      LittleFS.setFile(FileName::getCanAlertFwLocation(), image);
      images.push_back(image);
      OtaRegistry::queueForFile(FileName::getCanAlertFwLocation());
    }

    void judge() {
      if(node.looksBootable()) {
        rule(std::any_of(images.begin(), images.end(), [this](const std::string& one) -> bool { return node.holds(one); }),
             "what looks like a program is a whole one");
      }
      if(node.updates != updatesSeen) {
        updatesSeen = node.updates;
        rule(node.holds(image), "starts from the image that was sent last");
      }
      while(reportsSeen < MqttBase::subtopicMessages.size()) {
        const std::pair<std::string, std::string>& report = MqttBase::subtopicMessages[reportsSeen++];
        rule(report.first == "alert1/ota", "only the node that is there is updated");
        reports++;
        if(report.second == R"({"OTA":"[OK]"})") {
          succeeded++;
          rule(node.holds(image), "says it went well only when it did");
        }
      }
      rule((reports + (gateway.isOtaInProgress() ? 1U : 0U)) == started, "every transfer is reported, once");
    }

    TestCan can;
    Connectivity connectivity;
    Gateway gateway{ can, nodeId, connectivity, "alert1" };
    Gateway silent{ can, 27U, connectivity, "alert2" };
    Node node;
    std::string image;
    std::vector<std::string> images;
    uint32_t quiet = 0U;
    uint32_t started = 0U;
    uint32_t reports = 0U;
    uint32_t succeeded = 0U;
    size_t reportsSeen = 0U;
    uint32_t updatesSeen = 0U;
  };
}  // namespace

bool test_firmware_arrives_whole_or_not_at_all() {
  IT("over a bus that loses, doubles and swaps frames, a node starts only from whole firmware, and recovers");
  setFakeMillis(now);
  esp32Can.reset();
  Link link;
  for(uint32_t epoch = 0U; (epoch < 32U) && (broken == nullptr); epoch++) {
    state = (epoch * 2654435761U) + 1U;
    static constexpr uint32_t rates[] = { 2000U, 500U, 100U, 20U };
    const uint32_t faults = rates[epoch % 4U];
    link.node.flash.setChipEraseMs(onceIn(4U) ? 40000U : 200U);
    for(uint32_t step = 0U; (step < 4000U) && (broken == nullptr); step++) {
      if(onceIn(300U)) { link.upload(); }
      link.step(faults);
    }
    // The bus is good again: what was under way ends by itself, and the next upload goes through.
    const uint32_t calmFrom = millis();
    while(((millis() - calmFrom) < (12U * minuteMs)) && (broken == nullptr)) { link.step(0U); }
    rule(link.gateway.isOtaTargetOnline(), "the node is back");
    const uint32_t before = link.succeeded;
    const uint32_t updatesBefore = link.node.updates;
    link.upload();
    for(uint32_t step = 0U; (step < 3000U) && (broken == nullptr); step++) { link.step(0U); }
    rule(link.succeeded == (before + 1U), "the next upload goes through");
    rule(link.node.updates == (updatesBefore + 1U), "and is started from");
    if(broken != nullptr) { printf("\n   epoch %u, at %u ms: %s\n", epoch, millis(), broken); }
  }
  IS_TRUE(broken == nullptr);
  IS_TRUE(link.started > 100U);
  IS_TRUE(link.reports > link.succeeded);
  attachSpiFlash(nullptr, flashCsPin);
  clearFakeMillis();
  END_IT
}

int main() {
  SUITE("The CAN link: any world");
  test_firmware_arrives_whole_or_not_at_all();
  FINISH
}
