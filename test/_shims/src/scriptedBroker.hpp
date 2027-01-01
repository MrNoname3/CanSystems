#pragma once
// Native-test stand-in for an MQTT broker behind a TLS client: it takes every packet, remembers it,
// and answers CONNECT, SUBSCRIBE and PINGREQ. A test queues whatever else the broker is to send.
#include <stddef.h>
#include <stdint.h>
#include <algorithm>
#include <deque>
#include <string>
#include <vector>
#include "Client.h"

class ScriptedBroker : public Client {
public:
  // cppcheck-suppress-begin knownConditionTrueFalse ; connect() sets it, which cppcheck does not see
  int connect(IPAddress /*ip*/, uint16_t /*port*/) override { return 0; }
  int connect(const char* host, uint16_t port) override {
    connects++;
    lastHost = host;
    if(duringConnect != nullptr) { duringConnect(); }
    lastPort = port;
    up = reachable;
    toClient.clear();
    arrived = SIZE_MAX;
    packet.clear();
    return up ? 1 : 0;
  }
  size_t write(uint8_t value) override { return write(&value, 1U); }
  size_t write(const uint8_t* buffer, size_t size) override {
    if(!up) { return 0U; }
    if((takesWrite != nullptr) && !takesWrite()) { return 0U; }
    if(sent.size() >= stallsAfter) {
      if(duringStall != nullptr) { duringStall(); }
      return 0U;
    }
    packet.insert(packet.end(), buffer, buffer + size);
    while(takePacket()) {}
    return size;
  }
  int available() override {
    if((readable() == 0U) && (whileSilent != nullptr)) { whileSilent(); }
    return static_cast<int32_t>(readable());
  }
  int read() override {
    if(readable() == 0U) { return -1; }
    if(arrived != SIZE_MAX) { arrived--; }
    const uint8_t value = toClient.front();
    toClient.pop_front();
    return value;
  }
  int read(uint8_t* buffer, size_t size) override {
    size_t count = 0U;
    while((count < size) && (readable() != 0U)) { buffer[count++] = static_cast<uint8_t>(read()); }
    return static_cast<int32_t>(count);
  }
  int peek() override { return (readable() == 0U) ? -1 : toClient.front(); }
  void flush() override {}
  void stop() override { up = false; }
  uint8_t connected() override { return up ? 1U : 0U; }
  operator bool() override { return up; }
  // cppcheck-suppress-end knownConditionTrueFalse

  /// @brief Queues a QoS 0 message for the client.
  void publish(const std::string& topic, const std::string& payload, bool retained) {
    std::string body;
    body += static_cast<char>(topic.size() >> 8U);
    body += static_cast<char>(topic.size() & 0xFFU);
    body += topic + payload;
    toClient.push_back(retained ? 0x31U : 0x30U);
    toClient.push_back(static_cast<uint8_t>(body.size()));          // Short messages only: one length byte.
    toClient.insert(toClient.end(), body.begin(), body.end());
  }

  /// @brief Whether any packet the client sent holds this text.
  [[nodiscard]] static bool wasSent(const std::string& text) {
    return std::any_of(sent.begin(), sent.end(), [&text](const std::string& one) -> bool { return one.find(text) != std::string::npos; });
  }

  static void resetBroker() {
    reachable = true;
    up = false;
    connects = 0U;
    lastHost.clear();
    lastPort = 0U;
    sent.clear();
    toClient.clear();
    arrived = SIZE_MAX;
    packet.clear();
    connAck = 0U;
    subAck = 1U;
    answers = true;
    stallsAfter = SIZE_MAX;
    takesWrite = nullptr;
    duringConnect = nullptr;
    duringSubscribe = nullptr;
    duringStall = nullptr;
    whileSilent = nullptr;
  }

  // Static, so that a test reaches the client its subject keeps to itself.
  static inline bool reachable = true;                              // Whether a connect() goes through.
  static inline bool up = false;
  static inline void (*duringConnect)() = nullptr;                  // Called in every connect().
  static inline void (*duringSubscribe)() = nullptr;                // Called for every SUBSCRIBE, before it is answered.
  static inline void (*duringStall)() = nullptr;                    // Called in every write() that takes nothing.
  static inline bool (*takesWrite)() = nullptr;                     // Called in every write(); whether it takes anything.
  static inline void (*whileSilent)() = nullptr;                    // Called when the client looks for bytes and there are none.
  static inline uint8_t connAck = 0U;                               // The return code of CONNACK
  static inline uint8_t subAck = 1U;                                // and of SUBACK.
  static inline bool answers = true;                                // Whether packets are answered at all.
  static inline size_t stallsAfter = SIZE_MAX;                      // From this many packets on the link takes nothing, but stays open.
  static inline uint32_t connects = 0U;
  static inline std::string lastHost;
  static inline uint16_t lastPort = 0U;
  static inline std::vector<std::string> sent;                      // Every whole packet the client sent.
  static inline std::deque<uint8_t> toClient;                       // What the client has yet to read,
  static inline size_t arrived = SIZE_MAX;                          // and how much of it has reached it.

private:
  [[nodiscard]] static size_t readable() { return std::min(arrived, toClient.size()); }

  /// @brief Takes one whole packet off what was written, and answers it.
  static bool takePacket() {
    size_t length = 0U;
    size_t header = 1U;
    uint32_t shift = 0U;
    bool more = true;
    while(more) {
      if(header >= packet.size()) { return false; }
      const uint8_t value = packet[header];
      length |= static_cast<size_t>(value & 0x7FU) << shift;
      shift += 7U;
      header++;
      more = (value & 0x80U) != 0U;
    }
    if(packet.size() < (header + length)) { return false; }
    sent.emplace_back(packet.begin(), packet.begin() + static_cast<std::ptrdiff_t>(header + length));
    switch(packet[0] & 0xF0U) {
      case 0x10U: reply({ 0x20U, 0x02U, 0x00U, connAck }); break;
      case 0x80U: {
        if(duringSubscribe != nullptr) { duringSubscribe(); }
        reply({ 0x90U, 0x03U, packet[header], packet[header + 1U], subAck });
      } break;
      case 0xC0U: reply({ 0xD0U, 0x00U }); break;
      default: break;
    }
    packet.erase(packet.begin(), packet.begin() + static_cast<std::ptrdiff_t>(header + length));
    return true;
  }

  static void reply(const std::vector<uint8_t>& answer) {
    // cppcheck-suppress knownConditionTrueFalse ; a test clears it
    if(!answers) { return; }
    toClient.insert(toClient.end(), answer.begin(), answer.end());
  }

  static inline std::vector<uint8_t> packet;                        // What was written and is not a whole packet yet.
};
