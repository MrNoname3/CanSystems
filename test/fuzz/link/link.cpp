// The real connection of the ESP8266 from the configuration file to a command's handler: connectivity.cpp,
// the MQTT client, the core's TLS client and BearSSL, against a broker with OpenSSL's TLS. The input
// decides who answers and how, where the wire is cut or changed, how slowly it takes bytes, which
// allocations fail and how time passes. Aborts when
//  - anybody without the broker's certificate gets a byte of MQTT, or the wire shows a password,
//  - a suite without forward secrecy or authenticated encryption is settled on,
//  - the broker gets anything but well formed MQTT, or a handler anything but what was sent, in order,
//  - the watchdog would bite, or the device does not find back once all is well again.
#include <Arduino.h>

#include "bootProgress.hpp"
#include "common.hpp"
#include "configHandler.hpp"
#include "haDiscovery.hpp"
#include "messageRoute.hpp"
#include "mqttTopics.hpp"
#include "networkHandler.hpp"
#include "resetHandler.hpp"
#include "rtcStore.hpp"
#include "sync.hpp"
#include "taskHandler.hpp"
#include "wdtHandler.hpp"
#include <PubSubClient.h>
#include <algorithm>
#include <deque>
#include <memory>
#include <new>
#include "peer.h"

inline void configTzTime(const char* /*zone*/, const char* /*first*/, const char* /*second*/, const char* /*third*/) {}
#define ESP8266
#define f_str c_str      // ArduinoJson has the flash strings on the parts only.
#undef delay
#define delay(ms) passTime(ms)
static void passTime(uint32_t ms);
#include "../../../lib/connectivity/src/connectivity.cpp"

namespace {
  constexpr time_t startTime = 1800000000;
  const char* const mqttPassword = "mqtt-test-password";

  [[noreturn]] void broken(const char* rule) {
    fprintf(stderr, "INVARIANT: %s\n", rule);
    abort();
  }
  void rule(bool kept, const char* name) {
    if(!kept) { broken(name); }
  }

  /// @brief Takes the input's bytes one after the other; zeros once they are gone.
  struct Input {
    const uint8_t* data = nullptr;
    size_t left = 0U;
    uint8_t byte() {
      if(left == 0U) { return 0U; }
      left--;
      return *data++;
    }
    // cppcheck-suppress badBitmaskCheck ; byte() is 0 only past the end
    uint16_t word() { return static_cast<uint16_t>(byte() | (static_cast<uint32_t>(byte()) << 8U)); }
  } input;

  uint32_t uptime = 0U, startUptime = 0U;
  uint32_t watchdogMs = 0U, watchdogFrom = 0U;
  void armWatchdog(uint32_t timeMs) {
    watchdogMs = timeMs;
    watchdogFrom = uptime;
  }

  constexpr uint32_t never = UINT32_MAX;
  struct Wire {
    std::unique_ptr<Link::Peer> peer;
    Link::Identity identity = Link::Identity::Broker;               // of the peer
    bool open = false;
    uint32_t connections = 0U;
    std::vector<uint8_t> shown;                                     // What went over it in the open.
    // What is wrong with it: counted in bytes, from now on.
    uint32_t cutAfter = never;                                      // Either way together.
    uint32_t changeAt = never;                                      // Towards the device,
    uint32_t changeBackAt = never;                                  // and towards the broker.
    uint8_t changeBy = 1U;
    uint16_t piece = UINT16_MAX;                                    // The most that arrives, or is taken, at once.
    bool takes = true;
    bool delivers = true;
    bool reachable = true;
    bool changed = false;                                           // Whether this connection has been tampered with.
  } wire;
  Link::PeerSetup nextPeer;
  uint32_t allocationsLeft = never;                                 // Until one fails, and then the next ones too.

  void cut() { wire.open = false; }

  void count(uint32_t& left, size_t bytes) {
    if(left != never) { left = (left > bytes) ? static_cast<uint32_t>(left - bytes) : 0U; }
  }

  struct Command {
    uint16_t id;
    uint32_t connection;
    size_t length;
  };
  std::deque<Command> commands;                                     // Sent, and not yet seen arrive.
  uint16_t nextId = 0U;
  uint32_t delivered = 0U;

  class Worker final : public MqttBase {
  public:
    explicit Worker(Connectivity& connectivity) :
      MqttBase(connectivity, "probe") {}
    [[nodiscard]] bool init() override { return true; }
    [[nodiscard]] bool run() override { return sendMessage(R"({"t":1})"); }
    void messageArrivedCallback(JsonVariant message) override {
      const uint16_t id = message["id"].as<uint16_t>();
      // A message too long for the device, or for its memory, is skipped.
      while(!commands.empty() && (commands.front().id != id)) { commands.pop_front(); }
      rule(!commands.empty(), "a handler gets what was sent, in order and once");
      const Command command = commands.front();
      commands.pop_front();
      rule(command.connection == wire.connections, "a command goes with the connection it came in");
      rule(strlen(message["pad"] | "") == command.length, "a command arrives as it was sent");
      delivered++;
      (void)sendResponse(Response::ACK, id);
    }
  };

  void sendCommand(size_t length) {
    if(!wire.peer || !wire.peer->subscribed) { return; }
    const uint16_t id = ++nextId;
    commands.push_back({ id, wire.connections, length });
    wire.peer->send("iot/stod/aabbccddeeff/probe", R"({"id":)" + std::to_string(id) + R"(,"pad":")" + std::string(length, 'x') + "\"}");
  }

  /// @brief What the broker, or whoever answers, has seen is judged after every byte of it.
  void judgePeer() {
    const Link::Peer& peer = *wire.peer;
    const bool genuine = (wire.identity == Link::Identity::Broker) || (wire.identity == Link::Identity::BrokerP384);
    rule(genuine || (!peer.malformed && peer.packets.empty()), "nobody but the broker gets a byte of MQTT");
    rule(!peer.malformed, "the broker gets well formed MQTT, beginning with one CONNECT");
    if(peer.isUp()) {
      const uint16_t suite = peer.suite();
      rule(((suite >= 0x1301U) && (suite <= 0x1303U)) || (suite == 0xCCA9U) || (suite == 0xC02BU) || (suite == 0xC02CU), "only the suites of the device");
    }
  }

  struct Device {
    Device() :
      connectivity(network, nullptr, armWatchdog),
      worker(connectivity) {}
    NetworkHandler network;
    Connectivity connectivity;
    Worker worker;
  };

  std::unique_ptr<Device> device;

  /// @brief One start; after a failed one the device restarts, which is the next call.
  bool boot() {
    device = std::make_unique<Device>();
    armWatchdog(WdtHandler::defaultTimeMs);
    if(!device->connectivity.init()) {
      cut();
      device.reset();
      return false;
    }
    return true;
  }

  void step(uint32_t ms) {
    uptime += ms;
    setFakeMillis(uptime);
    armWatchdog(WdtHandler::defaultTimeMs);
    if(!device) {
      (void)boot();
      return;
    }
    const int32_t restarts = ResetHandler::restartCount;
    (void)device->connectivity.run();
    if(ResetHandler::restartCount != restarts) {
      cut();
      device.reset();
    }
  }

  void disturb() {
    const uint8_t what = input.byte();
    switch(what % 20U) {
      case 0U: wire.cutAfter = input.word(); break;
      case 1U: cut(); break;
      case 2U:
        wire.changeAt = input.word();
        wire.changeBy = static_cast<uint8_t>(input.byte() | 1U);
        break;
      case 3U:
        wire.changeBackAt = input.word();
        wire.changeBy = static_cast<uint8_t>(input.byte() | 1U);
        break;
      case 4U: wire.piece = static_cast<uint16_t>(1U + input.byte()); break;
      case 5U: wire.piece = UINT16_MAX; break;
      case 6U: wire.takes = !wire.takes; break;
      case 7U: wire.delivers = !wire.delivers; break;
      case 8U: wire.reachable = !wire.reachable; break;
      case 9U: allocationsLeft = input.byte() % 32U; break;
      case 10U: allocationsLeft = never; break;
      case 11U: nextPeer.identity = static_cast<Link::Identity>(input.byte() % static_cast<uint8_t>(Link::Identity::Count)); break;
      case 12U: {
        const uint8_t how = input.byte();
        nextPeer.tls13 = (how & 1U) != 0U;
        nextPeer.suite = (how >> 1U) % 3U;
        nextPeer.group = (how >> 3U) % 4U;
        nextPeer.fragment = input.word();
      } break;
      case 13U:
        if(wire.peer) { wire.peer->updateKeys((input.byte() & 1U) != 0U); }
        break;
      case 14U:
        if(wire.peer) { wire.peer->close(); }
        break;
      case 15U: sendCommand(input.word() % 1400U); break;
      case 16U:
        for(uint8_t i = input.byte() % 24U; i != 0U; i--) { sendCommand(input.byte()); }
        break;
      case 17U:
        if(device) { device->network.available = !device->network.available; }
        break;
      case 18U:
        // As many tasks as a device may have, in one round of the loop.
        for(uint8_t i = input.byte() % 8U; device && (i != 0U); i--) { (void)device->worker.run(); }
        break;
      default: nextPeer.connAck = input.byte() % 6U; break;
    }
  }

  void repair() {
    nextPeer = {};
    wire.cutAfter = wire.changeAt = wire.changeBackAt = never;
    wire.piece = UINT16_MAX;
    wire.takes = wire.delivers = wire.reachable = true;
    allocationsLeft = never;
    if(device) { device->network.available = true; }
    if(wire.changed) { cut(); }                                     // TCP would not go on over what was changed.
  }
}  // namespace

// --- the wire ---------------------------------------------------------------------------------

static void passTime(uint32_t ms) {
  uptime += ms;
  setFakeMillis(uptime);
  rule((watchdogMs == 0U) || ((uptime - watchdogFrom) < watchdogMs), "the watchdog does not bite");
}
void optimistic_yield(uint32_t /*intervalUs*/) {}

// Running takes time too: a loop that only looks at the clock sees it move. Linked in place of millis().
extern "C" uint32_t __real_millis();
extern "C" uint32_t __wrap_millis() {
  static uint32_t calls = 0U;
  if((++calls % 16U) == 0U) { passTime(1U); }
  return __real_millis();
}
WifiShim WiFi;
int WifiShim::hostByName(const char* name, IPAddress& /*address*/) { return (strcmp(name, "broker.test") == 0) ? 1 : 0; }

uint8_t ClientContext::state() const { return (wire.open && (number == wire.connections)) ? ESTABLISHED : CLOSED; }

int WiFiClient::connect(IPAddress /*ip*/, uint16_t /*port*/) {
  if(_client != nullptr) {
    (void)stop(0U);
    _client->unref();
    _client = nullptr;
  }
  if(!wire.reachable) {
    passTime(static_cast<uint32_t>(_timeout));
    return 0;
  }
  commands.clear();
  wire.connections++;
  wire.peer = Link::makePeer(nextPeer);
  wire.identity = nextPeer.identity;
  wire.open = true;
  wire.changed = false;
  _client = new ClientContext(wire.connections);
  _client->ref();
  return 1;
}

int WiFiClient::availableForWrite() { return (status() == ESTABLISHED && wire.takes) ? std::min<int>(wire.piece, 1460) : 0; }

size_t WiFiClient::write(const uint8_t* data, size_t size) {
  if((size == 0U) || (status() != ESTABLISHED)) { return 0U; }
  if(!wire.takes) {
    passTime(static_cast<uint32_t>(_timeout));
    return 0U;
  }
  const size_t taken = std::min({ size, static_cast<size_t>(wire.piece), static_cast<size_t>(wire.cutAfter) });
  std::vector<uint8_t> bytes(data, data + taken);
  wire.shown.insert(wire.shown.end(), bytes.begin(), bytes.end());
  if(wire.changeBackAt < taken) {
    bytes[wire.changeBackAt] ^= wire.changeBy;
    wire.changeBackAt = never;
    wire.changed = true;
  } else {
    count(wire.changeBackAt, taken);
  }
  count(wire.cutAfter, taken);
  wire.peer->receive(bytes.data(), bytes.size());
  judgePeer();
  if(wire.cutAfter == 0U) { cut(); }
  return taken;
}

int WiFiClient::available() {
  if(_client == nullptr || _client->number != wire.connections || !wire.peer) { return 0; }
  const size_t there = wire.delivers ? std::min({ wire.peer->out.size(), static_cast<size_t>(wire.piece), static_cast<size_t>(wire.cutAfter) }) : 0U;
  if(there == 0U) { passTime(5U); }
  return static_cast<int>(there);
}

int WiFiClient::read(uint8_t* data, size_t size) {
  const size_t taken = std::min(size, static_cast<size_t>(std::max(0, WiFiClient::available())));
  for(size_t i = 0U; i < taken; i++) {
    data[i] = wire.peer->out.front();
    wire.peer->out.pop_front();
  }
  if(wire.changeAt < taken) {
    data[wire.changeAt] ^= wire.changeBy;
    wire.changeAt = never;
    wire.changed = true;
  } else {
    count(wire.changeAt, taken);
  }
  count(wire.cutAfter, taken);
  if(wire.cutAfter == 0U) { cut(); }
  return static_cast<int>(taken);
}

bool WiFiClient::stop(unsigned int maxWaitMs) {
  if(_client == nullptr) { return true; }
  (void)WiFiClient::flush(maxWaitMs);
  if(_client->number == wire.connections) { cut(); }
  return true;
}

bool WiFiClient::flush(unsigned int maxWaitMs) {
  if(status() == ESTABLISHED && !wire.takes) { passTime((maxWaitMs == 0U) ? 300U : maxWaitMs); }
  return wire.takes;
}

// --- what the C library and the core give -----------------------------------------------------

extern "C" time_t time(time_t* out) {
  const time_t now = startTime + static_cast<time_t>((uptime - startUptime) / 1000U);
  if(out != nullptr) { *out = now; }
  return now;
}

// The parts have no exceptions: what may fail asks for nullptr, and the input says when it does.
static bool allocationFails() {
  if(allocationsLeft == never) { return false; }
  if(allocationsLeft == 0U) { return true; }
  allocationsLeft--;
  return false;
}
void* operator new(size_t size, const std::nothrow_t& /*tag*/) noexcept { return allocationFails() ? nullptr : ::operator new(size); }
void* operator new[](size_t size, const std::nothrow_t& /*tag*/) noexcept { return allocationFails() ? nullptr : ::operator new[](size); }

static uint32_t deviceRandom = 1U;
static int seedDevice(const br_prng_class** context) {
  deviceRandom = deviceRandom * 1664525U + 1013904223U;
  (*context)->update(context, &deviceRandom, sizeof(deviceRandom));
  return 1;
}
extern "C" br_prng_seeder br_prng_seeder_system(const char** name) {
  if(name != nullptr) { *name = "the input's"; }
  return seedDevice;
}

// --- the run ----------------------------------------------------------------------------------

extern "C" int LLVMFuzzerInitialize(int* /*argc*/, char*** /*argv*/) {
  Link::makeCertificates(startTime);
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  input = { data, size };
  wire.peer.reset();
  wire = Wire();
  nextPeer = {};
  commands.clear();
  nextId = 0U;
  allocationsLeft = never;
  deviceRandom = 1U;
  Link::seedPeer(1U);
  uptime = (input.byte() & 1U) != 0U ? 0U - 120000U : 1000U;
  startUptime = uptime;
  setFakeMillis(uptime);
  armWatchdog(0U);
  ResetHandler::resetState();
  LittleFS.reset();
  LittleFS.setFile(FileName::getMqttServerCredentialsLocation(),
                   std::string(R"({"ssid":"net","password":"wifi-test-password","mqttUserName":"test-user","mqttPassword":")") + mqttPassword +
                       R"(","mqttServerUrl":"broker.test","mqttServerPort":8883})");
  LittleFS.setFile(FileName::getMqttServerCertLocation(), Link::trustAnchor());
  RtcStore::write(RtcStore::Slot::BackoffStep, 0U);

  for(uint8_t i = input.byte() % 4U; i != 0U; i--) { disturb(); }
  while(input.left != 0U) {
    disturb();
    const uint8_t pause = input.byte();
    step((pause < 200U) ? (pause * 4U) : ((pause - 199U) * 3000U));
  }

  repair();
  const uint32_t repairedAt = uptime;
  const auto online = []() -> bool { return device && wire.open && wire.peer && wire.peer->subscribed && wire.peer->isUp(); };
  // The longest wait, and an attempt that was under way.
  while((uptime - repairedAt) < 700000U) { step(1000U); }
  rule(online(), "the device finds back once all is well");
  const uint32_t before = delivered;
  sendCommand(100U);
  step(100U);
  step(100U);
  rule(delivered == before + 1U, "a command gets through once all is well");

  device.reset();
  const std::string password = mqttPassword;
  rule(std::search(wire.shown.begin(), wire.shown.end(), password.begin(), password.end()) == wire.shown.end(), "the wire never shows a password");
  return 0;
}
