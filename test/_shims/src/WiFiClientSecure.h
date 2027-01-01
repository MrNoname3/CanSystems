#pragma once
// Native-test shim for the TLS clients of the two cores: the scripted broker, plus a record of how
// the client was set up when it connected. A suite defines ESP8266 or ESP32 before including it.
#include <stdint.h>
#include <memory>
#include <string>
#include <vector>
#include <LittleFS.h>
#include "scriptedBroker.hpp"

#ifdef ESP8266
#include <bearssl/bearssl.h>

class X509List final {
public:
  X509List(File& file, size_t size) :
    text(size, '\0') {
    (void)file.read(reinterpret_cast<uint8_t*>(text.data()), size);
  }
  [[nodiscard]] size_t getCount() const { return (text.find("certificate") == std::string::npos) ? 0U : 1U; }

  std::string text;
};

/// @brief How a client was set up.
struct TlsSetup {
  std::string anchors;                                              // The certificates a server is judged by.
  bool insecure = false;
  std::vector<uint16_t> suites;
  uint32_t lowest = 0U;
  uint32_t highest = 0U;
  bool tls13 = false;
  uint32_t handshakeTimeout = 0U;
};

class WiFiClientSecure : public ScriptedBroker {
public:
  using ScriptedBroker::connect;
  int connect(const char* host, uint16_t port) override {
    atConnect = current;
    return ScriptedBroker::connect(host, port);
  }

  void setTrustAnchors(const X509List* anchors) { current.anchors = anchors->text; }
  void setInsecure() { current.insecure = true; }
  bool setCiphers(const uint16_t* list, int count) {
    if(ciphersFail) { return false; }
    current.suites.assign(list, list + count);
    return true;
  }
  bool setSSLVersion(uint32_t lowest, uint32_t highest) {
    current.lowest = lowest;
    current.highest = highest;
    return true;
  }
  void setTLS13OrOlder() { current.tls13 = true; }
  void setHandshakeTimeout(uint32_t seconds) { current.handshakeTimeout = seconds; }
  void setBufferSizes(int /*receive*/, int /*send*/) {}
  int getMFLNStatus() const { return smallRecords; }
  int getLastSSLError(char* text, size_t size) const {
    if(size > 0U) { text[0] = '\0'; }
    return 0;
  }
  uint32_t getTLSVersion() const { return BR_TLS13; }
  uint16_t getCipherSuite() const { return BR_TLS13_CHACHA20_POLY1305_SHA256; }

  int32_t smallRecords = 1;                                         // Whether the server took the short records.
  static inline TlsSetup current;                                   // As the calls have left it.
  static inline TlsSetup atConnect;                                 // As it was at the last connect().
  static inline bool ciphersFail = false;                           // No heap for the copy of the list.

  static void resetState() {
    resetBroker();
    current = {};
    atConnect = {};
    ciphersFail = false;
  }
};

#elif defined(ESP32)
#include <mbedtls/ssl.h>

#define MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 0xC02B
#define MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384 0xC02C

struct sslclient_context {
  int32_t last_error = 0;
  mbedtls_ssl_context ssl_ctx{};
  mbedtls_x509_crt ca_cert{};
};

/// @brief The broker's certificate, which only the verify hook can object to.
inline mbedtls_x509_crt brokerCertificate{};

inline int ssl_starttls_handshake(sslclient_context* client) {
  uint32_t flags = 0U;
  if(client->ssl_ctx.verify != nullptr) { (void)client->ssl_ctx.verify(client->ssl_ctx.verifyArgument, &brokerCertificate, 0, &flags); }
  return (flags == 0U) ? 0 : -0x2700;
}

/// @brief How a client was set up.
struct TlsSetup {
  std::string anchors;                                              // The certificates a server is judged by.
  bool insecure = false;
  std::vector<int32_t> suites;
  uint32_t handshakeTimeout = 0U;                                   // In seconds.
  uint32_t connectionTimeout = 0U;                                  // In milliseconds.
};

class WiFiClientSecure : public ScriptedBroker {
public:
  using ScriptedBroker::connect;
  int connect(const char* host, uint16_t port) override {
    atConnect = current;
    const int32_t opened = ScriptedBroker::connect(host, port);
    if((opened != 0) && !_stillinPlainStart) { handshakesWithoutHook++; }
    return opened;
  }

  // Gives the connection up when a send fails.
  size_t write(uint8_t value) override { return write(&value, 1U); }
  size_t write(const uint8_t* buffer, size_t size) override {
    const size_t taken = ScriptedBroker::write(buffer, size);
    if(taken == 0U) { stop(); }
    return taken;
  }

  void setPlainStart() { _stillinPlainStart = true; }
  bool loadCACert(File& file, size_t size) {
    current.anchors.assign(size, '\0');
    return file.read(reinterpret_cast<uint8_t*>(current.anchors.data()), size) == size;
  }
  void setInsecure() { current.insecure = true; }
  void setCiphers(const int* list) {
    current.suites.clear();
    for(; *list != 0; list++) { current.suites.push_back(*list); }
  }
  void setConnectionTimeout(uint32_t milliseconds) { current.connectionTimeout = milliseconds; }
  void setHandshakeTimeout(uint32_t seconds) { current.handshakeTimeout = seconds; }
  int lastError(char* text, size_t size) const {
    if(size > 0U) { text[0] = '\0'; }
    return sslclient->last_error;
  }

  static inline TlsSetup current;                                   // As the calls have left it.
  static inline TlsSetup atConnect;                                 // As it was at the last connect().
  static inline uint32_t handshakesWithoutHook = 0U;                // Connections that did not wait for the verify hook.

  static void resetState() {
    resetBroker();
    current = {};
    atConnect = {};
    handshakesWithoutHook = 0U;
  }

protected:
  std::shared_ptr<sslclient_context> sslclient = std::make_shared<sslclient_context>();
  bool _stillinPlainStart = false;
};
#endif
