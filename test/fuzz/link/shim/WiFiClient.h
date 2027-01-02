#pragma once
// The core's TCP client, over the wire of link.cpp: what it does when the other end is gone, slow
// or silent is the input's choice.
#include <stddef.h>
#include <stdint.h>
#include <algorithm>
#include <memory>
#include <string>
#include "Arduino.h"
#include "Client.h"
#include "IPAddress.h"

using String = std::string;
#define PGM_P const char*
#define TCP_DEFAULT_KEEPALIVE_IDLE_SEC 7200
#define TCP_DEFAULT_KEEPALIVE_INTERVAL_SEC 75
#define TCP_DEFAULT_KEEPALIVE_COUNT 9

enum : uint8_t { CLOSED = 0U,
                 ESTABLISHED = 4U };

/// @brief One TCP connection; the secure client reads its state and counts its users.
class ClientContext final {
public:
  void ref() { users++; }
  void unref() {
    if(--users == 0) { delete this; }
  }
  [[nodiscard]] uint8_t state() const;
  const uint32_t number = 0U;
  explicit ClientContext(uint32_t number) :
    number(number) {}

private:
  ~ClientContext() = default;
  int32_t users = 0;
};

class WiFiClient : public Client {
public:
  WiFiClient() = default;
  WiFiClient(const WiFiClient& other) :
    _client(other._client) {
    if(_client != nullptr) { _client->ref(); }
  }
  WiFiClient& operator=(const WiFiClient&) = default;
  ~WiFiClient() override {
    if(_client != nullptr) { _client->unref(); }
  }
  virtual std::unique_ptr<WiFiClient> clone() const { return nullptr; }
  virtual uint8_t status() { return (_client == nullptr) ? static_cast<uint8_t>(CLOSED) : _client->state(); }
  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char* /*host*/, uint16_t /*port*/) override { return 0; }
  virtual int connect(const String& /*host*/, uint16_t /*port*/) { return 0; }
  size_t write(uint8_t value) override { return write(&value, 1U); }
  size_t write(const uint8_t* data, size_t size) override;
  virtual size_t write_P(PGM_P data, size_t size) { return write(reinterpret_cast<const uint8_t*>(data), size); }
  size_t sendAll(Stream& /*other*/) { return 0U; }
  int available() override;
  int read() override { return -1; }
  int read(uint8_t* data, size_t size) override;
  int peek() override { return -1; }
  virtual size_t peekBytes(uint8_t* /*data*/, size_t /*size*/) { return 0U; }
  void flush() override {}
  bool flush(unsigned int maxWaitMs);
  void stop() override { (void)stop(0U); }
  bool stop(unsigned int maxWaitMs);
  uint8_t connected() override { return (status() == ESTABLISHED || WiFiClient::available() != 0) ? 1U : 0U; }
  operator bool() override { return connected() != 0U; }
  virtual IPAddress remoteIP() { return {}; }
  virtual uint16_t remotePort() { return 0U; }
  virtual IPAddress localIP() { return {}; }
  virtual uint16_t localPort() { return 0U; }
  virtual int availableForWrite();
  virtual void keepAlive(uint16_t /*idle*/ = 0U, uint16_t /*interval*/ = 0U, uint8_t /*count*/ = 0U) {}
  virtual bool isKeepAliveEnabled() const { return false; }
  virtual uint16_t getKeepAliveIdle() const { return 0U; }
  virtual uint16_t getKeepAliveInterval() const { return 0U; }
  virtual uint8_t getKeepAliveCount() const { return 0U; }
  virtual void disableKeepAlive() {}
  virtual bool hasPeekBufferAPI() const { return false; }
  virtual size_t peekAvailable() { return 0U; }
  virtual const char* peekBuffer() { return nullptr; }
  virtual void peekConsume(size_t /*size*/) {}
  void setTimeout(unsigned long timeout) { _timeout = timeout; }
  size_t readBytes(uint8_t* /*data*/, size_t /*size*/) { return 0U; }   // Only the core's probe of a server's record length reads so.

protected:
  ClientContext* _client = nullptr;
  WiFiClient* _owned = nullptr;
  unsigned long _timeout = 5000;
  unsigned long _startMillis = 0;
  unsigned long timedRead() { return 0; }
};
