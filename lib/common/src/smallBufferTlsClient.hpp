#pragma once
#include <stddef.h>                                                 /// size_t.
#include <stdint.h>                                                 /// Standard fixed-width integer types.

/// @brief TLS client that receives into a small buffer when the server agrees to send small records.
/// @details The buffer size is offered to the server as the maximum fragment length. A server that
/// does not take the offer may send records of any size up to the protocol's 16 KiB, so the client
/// then connects once more with room for those. It keeps that size until the device restarts, once a
/// completed handshake has shown that it is the server that needs it.
/// Only the memory differs between the two: the versions, suites and trust anchors are the same.
/// @tparam Base The BearSSL client of the ESP8266 core; a parameter so that a host test can stand in.
template<typename Base>
class SmallBufferTlsClient final : public Base {
public:
  static constexpr int32_t smallSize = 512;                         // Bytes of data per record, each way; the smallest fragment length there is.
  static constexpr int32_t fullSize = 16384;                        // Largest record a server may send unasked.

  using Base::connect;

  /// @brief Connects and completes the handshake, falling back to the full receive buffer.
  /// @param host Server name, also checked against the certificate.
  /// @param port Server port.
  /// @return 1 when the connection is up; otherwise, 0.
  int connect(const char* host, uint16_t port) override {
    int32_t result = attempt(host, port);
    const bool wasUp = (result != 0);
    if(!fullBuffer && serverSendsLargeRecords(wasUp)) {
      fullBuffer = true;
      (void)Base::stop();
      result = attempt(host, port);
      // Before the handshake completes, a large record can come from anyone on the path.
      fullBuffer = wasUp || (result != 0);
    }
    return result;
  }

  /// @brief Whether the server turned the small records down.
  [[nodiscard]] bool usesFullBuffer() const { return fullBuffer; }

  /// @brief BearSSL's error code of the last connect().
  /// @details Kept here because stop() frees the engine that holds it, and the MQTT client stops
  /// the connection before it reports the failure.
  [[nodiscard]] int32_t getConnectError() const { return connectError; }

  /// @brief The text that belongs to getConnectError().
  [[nodiscard]] const char* getConnectErrorText() const { return connectErrorText; }

private:
  static constexpr int32_t recordTooLarge = 6;                      // BR_ERR_TOO_LARGE.

  int32_t attempt(const char* host, uint16_t port) {
    Base::setBufferSizes(fullBuffer ? fullSize : smallSize, smallSize);
    const int32_t result = Base::connect(host, port);
    connectError = Base::getLastSSLError(connectErrorText, sizeof(connectErrorText));
    return result;
  }

  [[nodiscard]] bool serverSendsLargeRecords(bool isUp) {
    if(!isUp) { return connectError == recordTooLarge; }
    // The status reads as refused on a link that has already dropped, which says nothing about the server.
    return (Base::connected() != 0) && (Base::getMFLNStatus() == 0);
  }

  bool fullBuffer = false;                                          // Set once the server has turned the small records down.
  int32_t connectError = 0;                                         // Outcome of the last attempt, 0 when it went through.
  char connectErrorText[64]{};                                      // Its description.
};
