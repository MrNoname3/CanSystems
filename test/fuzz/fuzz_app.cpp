// libFuzzer target over what the application itself reads from outside: the MQTT connection, the messages it carries, the CAN
// bus, the configuration files, the 433 MHz receiver and the pump's commands. FUZZ_TARGET picks one per binary. The libraries
// are the ones the native tests build, around the same shims; an input is a list of what happens.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "Arduino.h"
#if FUZZ_TARGET == 5
#include "../../lib/RCSwitch/src/RCSwitch.cpp"
#endif
#if FUZZ_TARGET == 1
#include "PubSubClient.h"
#include "connectivity.hpp"
#include "messageRoute.hpp"
#endif
#if FUZZ_TARGET == 2 || FUZZ_TARGET == 3
#include "base64.hpp"
#include "canAlertDriver.hpp"
#include "canCommissioner.hpp"
#include "messageRoute.hpp"
#include "mqttCommon.hpp"
#include "ota.hpp"
#include "otaCanResponse.hpp"
#include "rfHandler.hpp"
#include "testCan.hpp"
#include "EEPROM.h"
#include "LittleFS.h"
#include "Update.h"
#endif
#if FUZZ_TARGET == 4
#include "base64.hpp"
#include "configHandler.hpp"
#endif
#if FUZZ_TARGET == 6
#include "Wire.h"
#include "pumpControl.hpp"
#endif
#define CHECK(x)                                                       \
  do {                                                                 \
    if(!(x)) {                                                         \
      fprintf(stderr, "INVARIANT %s:%d %s\n", __FILE__, __LINE__, #x); \
      abort();                                                         \
    }                                                                  \
  } while(0)
using Bytes = std::vector<uint8_t>;
namespace {
  uint32_t now;                                     // the chip's clock, in ms
  bool same(const uint8_t* a, const uint8_t* b, size_t n) { return (n == 0U) || (memcmp(a, b, n) == 0); }
  void pass(uint32_t ms) {
    now += ms;
    setFakeMillis(now);
  }
  struct In {
    const uint8_t* d;
    size_t n;
    uint8_t u8() {
      if(n == 0U) { return 0U; }
      n--;
      return *d++;
    }
    Bytes take(size_t k) {
      if(k > n) { k = n; }
      Bytes b(d, d + k);
      d += k;
      n -= k;
      return b;
    }
  };

#if FUZZ_TARGET == 1
  // The broker: hands out the input in pieces, and reads what the client writes as a broker would.
  struct Broker final : public Client {
    In* in = nullptr;
    Bytes ready, written;
    Bytes late;                                     // comes in while the client waits for it
    bool up = false, cut = false;                   // cut: a write was taken in part, so the stream ends there
    uint8_t refuse = 0U;
    int connect(IPAddress, uint16_t) override { return open() ? 1 : 0; }
    int connect(const char*, uint16_t) override { return open() ? 1 : 0; }
    bool open() {
      up = true;
      cut = false;
      ready.clear();
      late.clear();
      written.clear();
      const uint8_t how = in->u8();
      if(how != 0U) { ready = { 0x20U, 2U, 0U, static_cast<uint8_t>((how == 2U) ? in->u8() : 0U) }; }
      return how != 1U;
    }
    size_t write(uint8_t b) override { return write(&b, 1U); }
    size_t write(const uint8_t* b, size_t n) override {
      if(!up) { return 0U; }
      CHECK(!cut);                                  // nothing may follow half a packet
      if(refuse > 0U) {
        const size_t part = (refuse % 4U == 0U) ? 0U : (refuse % n);
        refuse = 0U;
        written.insert(written.end(), b, b + part);
        cut = part != 0U;
        return part;
      }
      written.insert(written.end(), b, b + n);
      if((n > 4U) && (b[0] == 0x82U)) { grant(&b[2]); }
      return n;
    }
    // The answer to a SUBSCRIBE of less than 128 bytes, perhaps after a message or with another id.
    void grant(const uint8_t* id) {
      const uint8_t how = in->u8();
      if((how & 0x10U) != 0U) { ready.insert(ready.end(), { 0x30U, 9U, 0U, 5U, 'i', 'o', 't', '/', 'a', static_cast<uint8_t>(how >> 5U), 'x' }); }
      if((how & 3U) == 0U) { return; }
      const uint8_t wrong = ((how & 3U) == 3U) ? 1U : 0U;
      ready.insert(ready.end(), { 0x90U, 3U, id[0], static_cast<uint8_t>(id[1] ^ wrong), static_cast<uint8_t>((how & 0x0CU) == 0x0CU ? in->u8() : 0U) });
    }
    int available() override {
      if(ready.empty()) {
        pass(250U);
        const size_t n = (late.size() + 1U) / 2U;
        ready.assign(late.begin(), late.begin() + static_cast<int32_t>(n));
        late.erase(late.begin(), late.begin() + static_cast<int32_t>(n));
        return 0;
      }
      return static_cast<int>(ready.size());
    }
    int read() override {
      if(ready.empty()) { return -1; }
      const uint8_t b = ready.front();
      ready.erase(ready.begin());
      return b;
    }
    int read(uint8_t* b, size_t n) override {
      const size_t k = (n < ready.size()) ? n : ready.size();
      if(k == 0U) { return -1; }
      memcpy(b, ready.data(), k);
      ready.erase(ready.begin(), ready.begin() + static_cast<int32_t>(k));
      return static_cast<int>(k);
    }
    int peek() override { return ready.empty() ? -1 : ready.front(); }
    void flush() override {}
    void stop() override {
      if(up) { judge(); }
      up = false;
      ready.clear();
      late.clear();
    }
    uint8_t connected() override { return (up || !ready.empty()) ? 1U : 0U; }
    operator bool() override { return up; }
    // Everything sent on one connection is whole packets, a CONNECT first and only there.
    void judge() const {
      size_t p = 0U;
      while(p < written.size()) {
        const uint8_t type = written[p] >> 4U;
        size_t length = 0U, shift = 0U, q = p + 1U;
        bool more = true;
        while(more && (q < written.size()) && (shift < 28U)) {
          length |= static_cast<size_t>(written[q] & 0x7FU) << shift;
          more = (written[q++] & 0x80U) != 0U;
          shift += 7U;
        }
        const bool whole = !more && (q + length <= written.size());
        CHECK(whole || cut);
        if(!whole) { return; }
        CHECK((type == 1U) == (p == 0U));
        CHECK((type == 1U) || (type == 3U) || (type == 4U) || (type == 8U) || (type == 10U) || (type == 12U) || (type == 14U));
        p = q + length;
      }
    }
  };
  PubSubClient* client;                             // the one the callback answers through
  uint8_t inCallback;
  void arrived(char* topic, uint8_t* payload, uint32_t length) {
    const uint8_t* const low = reinterpret_cast<const uint8_t*>(client);
    const uint8_t* const high = low + sizeof(PubSubClient);
    const uint8_t* const t = reinterpret_cast<const uint8_t*>(topic);
    CHECK((t >= low) && (t < high) && (payload >= low) && (payload <= high) && (length <= static_cast<size_t>(high - payload)));
    CHECK((topic[0] != '\0') && (strpbrk(topic, "+#") == nullptr));
    const char* sub = MqttTopics::getSubtopicOf(topic);
    JsonDocument doc;
    if((sub != nullptr) && (deserializeJson(doc, payload, length) == DeserializationError::Code::Ok)) {
      const MessageRoute::Route route = MessageRoute::resolve(sub, doc);
      CHECK(!route.rerouted || (strcmp(sub, "common") == 0));
    }
    if(inCallback > 0U) { return; }                 // the application publishes from here, but does not nest
    inCallback++;
    const uint8_t how = length > 0U ? payload[0] % 8U : 0U;
    if(how == 1U) { (void)client->publish("iot/reply", "{}", false); }
    if(how == 2U) {
      (void)client->publish("iot/offline", "{}", true);
      client->disconnect();
    }
    inCallback--;
  }
  void one(In in) {
    Broker broker;
    broker.in = &in;
    std::unique_ptr<PubSubClient> c(new PubSubClient(broker));
    client = c.get();
    c->setServer("broker", 8883U);
    c->setCallback(arrived);
    while(in.n > 0U) {
      const uint8_t op = in.u8();
      switch(op % 10U) {
        case 0U: {
          const uint32_t from = now;
          (void)c->connect("id", "user", "pass", "iot/will", 1U, true, "off");
          CHECK(now - from <= 20'000U);
        } break;
        case 1U: (void)c->publish("iot/topic", "payload", (op & 0x10U) != 0U); break;
        case 2U: {
          const bool granted = c->subscribe("iot/stod/#", 1U);
          CHECK(!granted || (c->state() == PubSubClient::State::CONNECTED));
        } break;
        case 3U: broker.refuse = in.u8(); break;
        case 4U: broker.up = false; break;          // the link drops; what has arrived is still there
        case 5U: pass(static_cast<uint32_t>(in.u8()) * 100U); break;
        case 6U: {
          static const char big[1100] = { 'x' };
          (void)c->publish_P("iot/flash", reinterpret_cast<const uint8_t*>(big), static_cast<uint16_t>(in.u8() * 4U), false);
        } break;
        case 7U: {                                  // a well-formed PUBLISH on one of the device's topics
          const uint8_t qos = in.u8() & 3U;
          Bytes body = in.take(in.u8());
          std::string topic = (op & 0x20U) != 0U ? "iot/stod/aabbccddeeff/common" : "iot/stod/aabbccddeeff/rf";
          Bytes packet = { 0U, static_cast<uint8_t>(topic.size()) };
          packet.insert(packet.end(), topic.begin(), topic.end());
          if(qos != 0U) { packet.insert(packet.end(), { 0U, 7U }); }
          packet.insert(packet.end(), body.begin(), body.end());
          Bytes head = { static_cast<uint8_t>(0x30U | (qos << 1U)) };
          size_t length = packet.size();
          do {
            head.push_back(static_cast<uint8_t>((length & 0x7FU) | (length > 0x7FU ? 0x80U : 0U)));
            length >>= 7U;
          } while(length > 0U);
          if(broker.up && broker.late.empty()) {
            const int32_t whole = static_cast<int32_t>(packet.size());
            const int32_t now = (op & 0x40U) != 0U ? in.u8() % whole : whole;
            broker.ready.insert(broker.ready.end(), head.begin(), head.end());
            broker.ready.insert(broker.ready.end(), packet.begin(), packet.begin() + now);
            broker.late.assign(packet.begin() + now, packet.end());
          }
        } break;
        default: {
          const Bytes more = in.take(in.u8() % 64U);
          if(broker.up && broker.late.empty()) { broker.ready.insert(broker.ready.end(), more.begin(), more.end()); }
        } break;
      }
      const uint32_t from = now;
      (void)c->loop();
      CHECK(now - from <= 20'000U);
      if(c->state() != PubSubClient::State::CONNECTED) { CHECK(!c->connected()); }
    }
    broker.stop();
  }
#endif

#if FUZZ_TARGET == 2 || FUZZ_TARGET == 3
  constexpr uint16_t masterId = 10U, nodeId = 26U;
  struct World {
    TestCan can;
    Connectivity conn;
    MqttCommon common{ conn, "common" };
    RfHandler rf{ conn, "rf", 4U, 5U };
    CanAlertDriver alert{ can, nodeId, conn, "alert1" };
    CanCommissioner commissioner{ can, conn, "can" };
    MqttBase* handlers[4] = { &common, &rf, &alert, &commissioner };
    World() {
      struct __attribute__((packed)) {
        uint16_t crc = 0U, master = masterId, local = masterId;
      } ids;
      ids.crc = Crc16::calculate(reinterpret_cast<uint8_t*>(&ids), sizeof(ids));
      EEPROM.put(0U, ids);
      esp32Can.reset();
      Task& bus = can.handler;
      CHECK(bus.init());
      for(MqttBase* h : handlers) { CHECK(static_cast<Task*>(h)->init()); }
    }
    void run() {
      Task& bus = can.handler;
      (void)bus.run();
      for(MqttBase* h : handlers) { (void)static_cast<Task*>(h)->run(); }
      MqttBase::retainedMessages.clear();
      MqttBase::subtopicMessages.clear();
      MqttBase::subDeviceDiscoverySubtopics.clear();
    }
    void deliver(const char* sub, const std::string& json) {
      JsonDocument doc;
      if(deserializeJson(doc, json.data(), json.size()) != DeserializationError::Code::Ok) { return; }
      const MessageRoute::Route route = MessageRoute::resolve(sub, doc);
      if(route.target == nullptr) { return; }
      for(MqttBase* h : handlers) {
        if(strcmp(h->getSubtopic(), route.target) == 0) { h->messageArrivedCallback(route.body); }
      }
    }
  };
  World& world() {                                  // once: the lists the drivers join have no way out
    static World w;
    return w;
  }
#endif

#if FUZZ_TARGET == 2
  std::string base64Of(const Bytes& data) {
    std::vector<uint8_t> out(Base64::encodedLength(static_cast<uint32_t>(data.size())) + 1U);
    const uint32_t n = Base64::encodeBase64(data.data(), out.data(), static_cast<uint32_t>(data.size()), static_cast<uint32_t>(out.size()));
    return std::string(reinterpret_cast<char*>(out.data()), n);
  }
  std::string md5Of(const std::string& data) {
    MD5Builder md5;
    md5.begin();
    for(size_t i = 0U; i < data.size(); i += 64U) {
      const size_t n = (data.size() - i < 64U) ? data.size() - i : 64U;
      md5.add(reinterpret_cast<const uint8_t*>(data.data()) + i, static_cast<uint16_t>(n));
    }
    md5.calculate();
    return std::string(md5.toString().c_str());
  }
  const char* const files[] = { "/config/tube.json", "/config/server.json", "/config/mosq-ca.crt", "/canAlertFw.bin" };
  void settle(World& w) {                           // whatever was going on runs into its timeout
    LittleFS.reset();
    Update.setWriteSucceeds(true);
    Update.setEndResult(true);
    for(uint8_t i = 0U; i < 4U; i++) {
      pass(600'000U);
      for(uint8_t k = 0U; k < 10U; k++) { w.run(); }
    }
    Update.reset();
    esp32Can.clearTransmitted();
  }
  void send(World& w, const std::string& content, uint32_t piece, uint32_t at) {
    const std::string part = content.substr(at < content.size() ? at : content.size(), 126U);
    w.deliver("common", R"({"piece":)" + std::to_string(piece) + R"(,"data":")" + base64Of(Bytes(part.begin(), part.end())) + R"("})");
  }
  void one(In in) {
    World& w = world();
    settle(w);
    std::set<std::string> announced;                // the MD5s a sender has named
    std::string content[4];                         // what each file held last
    std::string sending;
    uint32_t piece = 0U;
    while(in.n > 0U) {
      const uint8_t op = in.u8();
      switch(op % 8U) {
        case 0U: {                                  // a message as the input spells it, or a known one with one thing wrong
          if((op & 0x40U) != 0U) {
            static const char* const known[] = {
              R"({"cmd":"reboot"})",
              R"({"cmd":"rebootx"})",
              R"({"cmd":"reboo"})",
              R"({"cmd":""})",
              R"({"name":"espFirmware","fileSize":9,"md5":"00000000000000000000000000000000"})",
              R"({"name":"espFirmware","fileSize":9,"md5":"00000000000000000000000000000000","binId":"native_tes"})",
              R"({"name":"espFirmware","fileSize":9,"md5":"00000000000000000000000000000000","binId":"native_test1"})",
              R"({"name":"/config/other.json","fileSize":9,"md5":"00000000000000000000000000000000"})",
              R"({"name":"","fileSize":9,"md5":"00000000000000000000000000000000"})",
              R"({"name":"/config/tube.json","fileSize":0,"md5":"00000000000000000000000000000000"})",
              R"({"name":"/config/tube.json","fileSize":4294967295,"md5":"00000000000000000000000000000000"})",
              R"({"name":"/config/tube.json","fileSize":9,"md5":"0"})",
              R"({"name":"/config/tube.json","fileSize":9,"md5":""})",
              R"({"piece":0,"data":"===="})",
              R"({"piece":0,"data":"QU=D"})",
              R"({"piece":0,"data":"QUI"})",
              R"({"piece":0,"data":"\u0001\u0002\u0003\u0004"})",
              R"({"piece":0,"data":""})",
              R"({"piece":4294967295,"data":"QUJD"})",
            };
            w.deliver("common", known[in.u8() % (sizeof(known) / sizeof(known[0]))]);
            break;
          }
          const Bytes raw = in.take(in.u8() + ((op & 0x80U) != 0U ? 256U : 0U));
          const std::string json(raw.begin(), raw.end());
          JsonDocument doc;
          if(deserializeJson(doc, json.data(), json.size()) == DeserializationError::Code::Ok) {
            for(JsonVariant v : { doc["md5"].as<JsonVariant>(), doc["msg"]["md5"].as<JsonVariant>() }) {
              if(v.is<const char*>()) { announced.insert(std::string(v.as<const char*>()).substr(0U, 32U)); }
            }
          }
          static const char* const subs[] = { "common", "rf", "alert1", "can" };
          w.deliver(subs[(op >> 3U) & 3U], json);
        } break;
        case 1U: {                                  // a transfer begins
          const Bytes raw = in.take(in.u8() * 2U);
          sending.assign(raw.begin(), raw.end());
          piece = 0U;
          const uint8_t which = (op >> 3U) % 5U;
          const std::string md5 = md5Of(sending);
          announced.insert(md5);
          w.deliver("common", std::string(R"({"name":")") + (which == 4U ? "espFirmware" : files[which]) + R"(","fileSize":)" +
                                  std::to_string(sending.size() + ((op & 0x80U) != 0U ? in.u8() : 0U)) + R"(,"md5":")" + md5 +
                                  R"(","binId":"native_test"})");
        } break;
        case 2U:
        case 3U: {
          send(w, sending, piece, piece * 126U);
          piece++;
        } break;
        case 4U: {                                  // out of turn, or longer than a piece may be
          if((op & 0x80U) != 0U) {
            w.deliver("common", R"({"piece":)" + std::to_string(piece) + R"(,"data":")" + base64Of(Bytes(120U + in.u8() % 16U, 'x')) + R"("})");
            break;
          }
          send(w, sending, in.u8(), in.u8());
        } break;
        case 5U: {
          LittleFS.setFailWrite((op & 0x08U) != 0U);
          LittleFS.setFailRead((op & 0x10U) != 0U);
          LittleFS.setFailRename((op & 0x20U) != 0U);
          LittleFS.setFailWriteOpen((op & 0x40U) != 0U);
          const uint8_t update = in.u8();
          Update.setWriteSucceeds((update & 1U) == 0U);
          Update.setBeginResult((update & 2U) == 0U);
          Update.setSetMd5Result((update & 4U) == 0U);
          Update.setEndResult((update & 8U) == 0U);
        } break;
        case 6U: pass(static_cast<uint32_t>(in.u8()) * 100U); break;
        default: {
          for(uint8_t i = 0U; i < 16U; i++) { w.run(); }
        } break;
      }
      w.run();
      for(uint8_t i = 0U; i < 4U; i++) {            // a file only ever becomes what a sender has announced
        const std::string held = LittleFS.fileContent(files[i]);
        if(held == content[i]) { continue; }
        CHECK(announced.count(md5Of(held)) == 1U);
        content[i] = held;
      }
    }
    // Once the trouble is over, a plain transfer goes through.
    settle(w);
    const std::string good(300U, 'g');
    w.deliver("common", R"({"name":"/config/tube.json","fileSize":300,"md5":")" + md5Of(good) + R"("})");
    for(uint32_t i = 0U; i < 3U; i++) { send(w, good, i, i * 126U); }
    for(uint8_t i = 0U; i < 16U; i++) { w.run(); }
    CHECK(LittleFS.fileContent(files[0]) == good);
  }
#endif

#if FUZZ_TARGET == 3
  // The node's end of the bus, as canHandlerAtmega328P.cpp answers.
  struct Node {
    SPIFlash flash{ 8U };
    OTA ota{ flash };
    OTA::OtaState last = OTA::OtaState::IDLE;
    std::vector<CanHandler::CanFrame> out;
    uint32_t boots = 0U;
    uint32_t size = 0U;                             // of the image the last start announced
    uint16_t crc = 0U;
    bool erasing = false;                           // the chip is busy for a while after an erase
    void say(CanCmd cmd, uint8_t first) {
      const uint8_t data[8] = { first, 0U, 0U, 0U, 0U, 0U, 0U, 0U };
      out.emplace_back(masterId, static_cast<uint16_t>(cmd), nodeId, data);
    }
    void take(const CanHandler::CanFrame& f) {
      switch(static_cast<uint16_t>(f.cmd)) {
        case static_cast<uint16_t>(CanCmd::PING): say(CanCmd::PING, 0U); break;
        case static_cast<uint16_t>(CanCmd::FW_VERSION): say(CanCmd::FW_VERSION, 1U); break;
        case static_cast<uint16_t>(CanCmd::OTA_START): {
          const OtaCanFrame::StartFrame s = OtaCanFrame::unpackStart(f.data);
          if(ota.start(s.storageNumber, s.fwSize, s.fwCrc)) {
            size = s.fwSize;
            crc = s.fwCrc;
            erasing = true;
          } else {
            say(CanCmd::OTA_START, 0U);
          }
        } break;
        case static_cast<uint16_t>(CanCmd::OTA_SEND): {
          const OtaCanFrame::SendFrame s = OtaCanFrame::unpackSend(f.data);
          say(CanCmd::OTA_SEND, ota.storeNextData(s.sequence, s.data) ? 1U : 0U);
        } break;
        case static_cast<uint16_t>(CanCmd::SET_CAN_ID): {
          const CanIdAssign::Request r = CanIdAssign::unpack(f.data);
          if(CanIdAssign::isAcceptable(r, nodeId, masterId, static_cast<uint16_t>(f.from))) {
            CHECK((r.newLocal != masterId) && (r.newLocal != 0U) && !CanIdAssign::isProvisionalId(r.newLocal));
          }
        } break;
        default: break;
      }
    }
    void run() {
      const bool wasBusy = flash.busy();
      if(erasing) { flash.setBusy(true); }
      const OTA::OtaState state = ota.run();
      flash.setBusy(wasBusy);
      erasing = false;
      const OtaCanResponse::Decision d = OtaCanResponse::decide(last, state, ota.isOwnFw());
      if(d.action == OtaCanResponse::Action::ACK_START) { say(CanCmd::OTA_START, 1U); }
      if(d.action == OtaCanResponse::Action::ACK_END) { say(CanCmd::OTA_END, 1U); }
      if(d.action == OtaCanResponse::Action::NACK_END) { say(CanCmd::OTA_END, 0U); }
      if(d.reboot) {
        // The bootloader takes what lies in block 0: it has to be the whole image that was announced.
        Bytes image(size);
        CHECK(flash.readBytes(0U, image.data(), static_cast<uint16_t>(size)));
        CHECK(Crc16::calculate(image.data(), size) == crc);
        boots++;
      }
      last = state;
    }
  };
  // One turn of both ends; `trouble` says what happens to the frames between them.
  void turn(World& w, Node& node, In* trouble) {
    w.run();
    const std::vector<Esp32CanModel::SentFrame> sent = esp32Can.transmitted();
    esp32Can.clearTransmitted();
    for(const Esp32CanModel::SentFrame& s : sent) {
      CanHandler::CanFrame f;
      f.extId = s.id;
      memcpy(f.data, s.data, sizeof(f.data));
      if(f.to != nodeId) { continue; }
      const uint8_t how = trouble != nullptr ? trouble->u8() : 0U;
      if((how & 0x0FU) == 1U) { continue; }
      if((how & 0x0FU) == 2U) { f.data[(how >> 4U) & 7U] ^= static_cast<uint8_t>(trouble->u8()); }
      node.take(f);
      if((how & 0x0FU) == 3U) { node.take(f); }
    }
    node.run();
    std::vector<CanHandler::CanFrame> answers;
    answers.swap(node.out);
    for(const CanHandler::CanFrame& a : answers) {
      const uint8_t how = trouble != nullptr ? trouble->u8() : 0U;
      for(uint8_t i = 0U; i < ((how & 0x0FU) == 3U ? 2U : ((how & 0x0FU) == 1U ? 0U : 1U)); i++) {
        esp32Can.queueExtendedFrame(a.extId, a.data, 8U);
        esp32TriggerCanInterrupt();
      }
    }
  }
  void one(In in) {
    World& w = world();
    LittleFS.reset();
    LittleFS.setCapacity(200'000U);
    Node node;
    const std::string name = FileName::getCanAlertFwLocation();
    const Bytes image = in.take(in.u8() * 4U);
    LittleFS.setFile(name.c_str(), std::string(image.begin(), image.end()));
    for(uint8_t i = 0U; i < 4U; i++) { turn(w, node, nullptr); }
    while(in.n > 0U) {
      const uint8_t op = in.u8();
      switch(op % 8U) {
        case 0U: OtaRegistry::queueForFile(name.c_str()); break;
        case 1U: {                                  // any frame, from anyone on the bus
          const Bytes d = in.take(8U);
          uint8_t data[8] = {};
          if(!d.empty()) { memcpy(data, d.data(), d.size()); }
          const uint16_t from = (op & 0x80U) != 0U ? nodeId : static_cast<uint16_t>(0x300U | in.u8());
          const CanHandler::CanFrame f(masterId, (op & 0x40U) != 0U ? in.u8() : static_cast<uint16_t>(CanCmd::ANNOUNCE), from, data);
          esp32Can.queueExtendedFrame(f.extId, f.data, (op >> 3U) & 7U ? 8U : in.u8() % 9U);
          esp32TriggerCanInterrupt();
        } break;
        case 2U: {
          const Bytes d = in.take(8U);
          uint8_t data[8] = {};
          if(!d.empty()) { memcpy(data, d.data(), d.size()); }
          node.take(CanHandler::CanFrame(nodeId, in.u8() % 12U, (op & 0x80U) != 0U ? masterId : in.u8(), data));
        } break;
        case 3U: pass(static_cast<uint32_t>(in.u8()) * 2000U); break;
        case 4U: {
          node.flash.setFailWrite((op & 0x08U) != 0U);
          node.flash.setFailErase((op & 0x10U) != 0U);
          node.flash.setBusy((op & 0x20U) != 0U);
          LittleFS.setFailRead((op & 0x40U) != 0U);
        } break;
        case 5U: {
          if((op & 0x80U) != 0U) {                  // an address for a node that has announced itself, or for none
            uint8_t uid[8] = {};
            const Bytes d = in.take(8U);
            if(!d.empty()) { memcpy(uid, d.data(), d.size()); }
            if((op & 0x40U) != 0U) {
              const CanHandler::CanFrame f(masterId, static_cast<uint16_t>(CanCmd::ANNOUNCE), static_cast<uint16_t>(0x300U | in.u8()), uid);
              esp32Can.queueExtendedFrame(f.extId, f.data, 8U);
              esp32TriggerCanInterrupt();
              turn(w, node, nullptr);
            }
            std::string hex;
            char two[3] = {};
            for(uint8_t i = 0U; i < CanIdAssign::uidLength + ((op & 0x20U) != 0U ? 1U : 0U); i++) {
              (void)snprintf(two, sizeof(two), (op & 0x10U) != 0U ? "%02X" : "%02x", uid[i % 8U]);
              hex += two;
            }
            w.deliver("can", R"({"assign":{"uid":")" + hex + R"(","id":)" + std::to_string((in.u8() << 8U) | in.u8()) + "}}");
            break;
          }
          w.deliver("can", R"({"list":true})");
        } break;
        case 6U: {
          if((op & 0x80U) != 0U) {                  // the image is not replaced under the one who reads it
            const bool inUse = OtaRegistry::isFileInUse(name.c_str());
            w.deliver("common", R"({"name":")" + name + R"(","fileSize":3,"md5":"f561aaf6ef0bf14d4208bb46a4ccb3ad"})");
            w.deliver("common", R"({"piece":0,"data":"eHh4"})");
            CHECK(!inUse || (LittleFS.fileContent(name.c_str()) == std::string(image.begin(), image.end())));
            break;
          }
          w.deliver("alert1", R"({"setCanId":)" + std::to_string(in.u8() * 5U) + "}");
        } break;
        default: {
          for(uint8_t i = 0U; i < 8U; i++) {
            pass(10U);
            turn(w, node, nullptr);
          }
        } break;
      }
      pass(10U);
      turn(w, node, &in);
      LittleFS.setFile(name.c_str(), std::string(image.begin(), image.end()));
    }
    // The bus is quiet again and both ends have given up what they were at: an update goes through.
    node.flash.setFailWrite(false);
    node.flash.setFailErase(false);
    node.flash.setBusy(false);
    LittleFS.setFailRead(false);
    std::string good;
    for(uint32_t i = 0U; i < 400U; i++) { good.push_back(static_cast<char>(i * 7U)); }
    for(uint32_t i = 0U; i < 1500U; i++) {
      pass(500U);
      turn(w, node, nullptr);
    }
    LittleFS.setFile(name.c_str(), good);           // only now: a transfer may still have had its file to put in place
    const uint32_t before = node.boots;
    OtaRegistry::queueForFile(name.c_str());
    for(uint32_t i = 0U; (i < 1000U) && (node.boots == before); i++) {
      pass(10U);
      turn(w, node, nullptr);
    }
    CHECK(node.boots == before + 1U);
    Bytes held(good.size());
    CHECK(node.flash.readBytes(0U, held.data(), static_cast<uint16_t>(held.size())));
    CHECK(memcmp(held.data(), good.data(), good.size()) == 0);
    for(uint8_t i = 0U; i < 8U; i++) { turn(w, node, nullptr); }
  }
#endif

#if FUZZ_TARGET == 4
  void one(In in) {
    const uint8_t what = in.u8();
    if(in.n == 0U) { return; }
    if((what & 1U) == 0U) {                         // decoding into a block of any size stays inside it
      const uint32_t room = in.u8();
      Bytes text;
      if((what & 2U) != 0U) {                       // characters, then any amount of padding
        text.assign(in.u8(), 'A');
        text.insert(text.end(), in.u8(), '=');
      } else {
        text = in.take(in.n);
      }
      std::unique_ptr<uint8_t[]> input(new uint8_t[text.size() + 1U]);
      if(!text.empty()) { memcpy(input.get(), text.data(), text.size()); }
      std::unique_ptr<uint8_t[]> out(new uint8_t[room]);
      const uint32_t n = Base64::decodeBase64(input.get(), out.get(), static_cast<uint32_t>(text.size()), room);
      CHECK((n == 0U) || (n < room));
      std::vector<uint8_t> encoded(Base64::encodedLength(static_cast<uint32_t>(text.size())) + 1U);
      const uint32_t m = Base64::encodeBase64(text.data(), encoded.data(), static_cast<uint32_t>(text.size()), static_cast<uint32_t>(encoded.size()));
      std::vector<uint8_t> back(text.size() + 1U);
      CHECK(Base64::decodedLength(encoded.data(), m) == text.size());
      CHECK(Base64::decodeBase64(encoded.data(), back.data(), m, static_cast<uint32_t>(back.size())) == text.size());
      CHECK(same(back.data(), text.data(), text.size()));
      return;
    }
    LittleFS.reset();
    std::string file;
    if((what & 4U) != 0U) {                         // the keys are right, their values anything
      JsonDocument doc;
      for(const char* key : { "ssid", "password", "mqttUserName", "mqttPassword", "mqttServerUrl" }) {
        const Bytes value = in.take(in.u8() % 140U);
        doc[key] = std::string(value.begin(), value.end());
      }
      doc["mqttServerPort"] = (in.u8() << 8U) | in.u8();
      (void)serializeJson(doc, file);
    } else {
      const Bytes text = in.take(in.n);
      file.assign(text.begin(), text.end());
    }
    LittleFS.setFile(FileName::getMqttServerCredentialsLocation(), file);
    char ssid[ConfigHandler::getMaxWifiSsidSize()] = {}, password[ConfigHandler::getMaxWifiPasswordSize()] = {};
    if(ConfigHandler::getWifiConfig(ssid, password) == 0U) {
      CHECK((strnlen(ssid, sizeof(ssid)) - 1U) < (sizeof(ssid) - 1U));
      CHECK((strnlen(password, sizeof(password)) - 1U) < (sizeof(password) - 1U));
    } else {
      CHECK((ssid[0] == '\0') && (password[0] == '\0'));
    }
    char user[ConfigHandler::getMaxMqttUserNameSize()] = {}, pass[ConfigHandler::getMaxMqttPasswordSize()] = {};
    char server[ConfigHandler::getMaxMqttServerUrlSize()] = {};
    uint16_t port = 0U;
    if(ConfigHandler::getServerCredentials(user, pass, server, port) == 0U) {
      CHECK((port != 0U) && (strnlen(user, sizeof(user)) < sizeof(user)) && (strnlen(pass, sizeof(pass)) < sizeof(pass)) &&
            (strnlen(server, sizeof(server)) < sizeof(server)) && (user[0] != '\0') && (pass[0] != '\0') && (server[0] != '\0'));
    } else {
      CHECK((user[0] == '\0') && (pass[0] == '\0') && (server[0] == '\0') && (port == 0U));
    }
    bool enabled = false;
    (void)ConfigHandler::getJsonValue<bool>(FileName::getMqttServerCredentialsLocation(), "haDiscovery", enabled);
  }
#endif

#if FUZZ_TARGET == 5
  constexpr uint8_t rxPin = 4U;
  uint32_t micro;
  void edge(uint32_t us) {
    micro += us;
    setFakeMicros(micro);
    triggerInterrupt(rxPin);
  }
  void one(In in) {
    RCSwitch radio;
    radio.enableReceive(rxPin);
    radio.enableTransmit(5);
    while(in.n > 0U) {
      const uint8_t op = in.u8();
      if((op & 3U) == 0U) {                         // a remote sends a code, a few times over
        uint64_t code = 0U;
        for(uint8_t b : in.take(8U)) { code = (code << 8U) | b; }
        const uint32_t bits = in.u8() % 80U, te = 100U + in.u8() * 4U;
        for(uint8_t k = 0U; k < 4U; k++) {
          for(uint32_t i = bits; i-- > 0U;) {
            const bool set = ((code >> (i & 63U)) & 1U) != 0U;
            edge(te * (set ? 3U : 1U));
            edge(te * (set ? 1U : 3U));
          }
          edge(te);
          edge(te * 31U);
        }
      } else if((op & 3U) == 1U) {
        edge(static_cast<uint32_t>(in.u8()) << (in.u8() % 25U));
      } else if((op & 3U) == 2U) {
        for(uint32_t i = in.u8() * 2U, us = in.u8() * 8U; i > 0U; i--) { edge(us); }
      } else if(radio.available()) {
        const uint32_t bits = radio.getReceivedBitlength();
        CHECK((bits > 7U) && (bits <= 64U) && (radio.getReceivedDelay() != 0U));
        CHECK((radio.getReceivedProtocol() >= 1U) && (radio.getReceivedProtocol() <= radio.getNumProtos()));
        CHECK((bits == 64U) || ((radio.getReceivedValue() >> bits) == 0U));
        radio.send(radio.getReceivedValue(), bits);
        radio.resetAvailable();
      }
    }
    radio.disableReceive();
  }
#endif

#if FUZZ_TARGET == 6
  constexpr uint8_t pwmPin = 5U, flowPin = 3U;
  uint32_t reports;
  void one(In in) {
    Wire.reset();
    Wire.setEndTransmissionResult(0U);
    PCF8574 pcf(5000U, 0x27U);
    (void)pcf.init();
    RgbLedWrapper led(1U, 6U);
    PumpControl pc(pcf, led, pwmPin, flowPin, 7U, [](uint8_t) -> void { reports++; });
    setAnalogReadValue(511U);
    (void)pc.init();
    for(uint8_t i = 0U; i < 200U; i++) {
      pass(100U);
      (void)pc.run();
    }
    reports = 0U;
    uint32_t events = 0U;
    const uint32_t start = now;
    if((in.u8() & 1U) != 0U) { pc.addSafetyIrrigation(1U + in.u8(), in.u8(), in.u8(), false, false, 80U, in.u8() % 4U); }
    while(in.n > 0U) {
      const uint8_t op = in.u8();
      events++;
      switch(op % 8U) {
        case 0U: pc.createIrrigation(in.u8(), in.u8() | 1U, in.u8() % 8U); break;
        case 1U: pc.skipActualIrrigation(); break;
        case 2U: {                                  // stopped is stopped
          pc.skipAllIrrigations();
          (void)pc.run();
          for(uint8_t i = 0U; i < 5U; i++) {
            CHECK(getDigitalWriteValue(pwmPin) == 0U);
            pass(1000U);
            (void)pc.run();
          }
        } break;
        case 3U: triggerInterrupt(flowPin); break;
        case 4U: setAnalogReadValue(static_cast<uint16_t>(in.u8() * 4U)); break;
        case 5U: Wire.setEndTransmissionResult((op & 0x80U) != 0U ? 2U : 0U); break;
        case 6U: pass(static_cast<uint32_t>(in.u8()) * 1000U); break;
        default: {
          for(uint8_t i = 0U; i < 50U; i++) {
            pass(20U);
            (void)pc.run();
          }
        } break;
      }
      (void)pc.run();
    }
    // Each report is a CAN frame: about one a second, and one for each thing asked for.
    CHECK(reports <= ((now - start) / 1000U) + (events * 9U) + 2U);
  }
#endif
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  // Never back: what one input leaves behind in a driver is measured against this clock by the next.
  pass(1000U);
  const std::unique_ptr<uint8_t[]> copy(new uint8_t[size + 1U]);
  if(size > 0U) { memcpy(copy.get(), data, size); }
  one(In{ copy.get(), size });
  return 0;
}
