#pragma once

#include <stddef.h>
#include <stdint.h>

#include "wifiSecuritySae.hpp"

/// @brief The station side of the SAE authentication exchange (IEEE 802.11-2020 12.4.8): commit
/// and confirm frames, anti-clogging tokens, hash-to-element signalling and retransmission. It
/// works on Authentication frame bodies, from the algorithm number on; the caller owns the
/// timer and calls timeout() when `retransmitMs` passed without an answer.
namespace WifiSecurity {

  class SaeAuth final {
  public:
    static constexpr uint16_t algorithmSae = 3U;
    static constexpr uint32_t retransmitMs = 1000U;  ///< dot11RSNASAERetransPeriod
    static constexpr uint8_t maxSync = 5U;           ///< dot11RSNASAESync
    static constexpr size_t maxTokenLength = 64U;
    static constexpr size_t maxBodyLength = 8U + Sae::scalarLength + Sae::elementLength + 3U + maxTokenLength;

    static constexpr uint16_t statusSuccess = 0U;
    static constexpr uint16_t statusAntiClogging = 76U;
    static constexpr uint16_t statusUnsupportedGroup = 77U;
    static constexpr uint16_t statusHashToElement = 126U;

    struct Callbacks {
      void* context = nullptr;
      /// Sends an Authentication frame with this body to the AP.
      bool (*send)(void* context, const uint8_t* body, size_t length) = nullptr;
      void (*random)(uint8_t* out, size_t length) = nullptr;
    };

    enum class Outcome : uint8_t {
      Ignored,                                      ///< nothing changed
      Sent,                                         ///< a frame went out: (re)start the timer
      Accepted,                                     ///< authenticated: the PMK is ready
      Failed,                                       ///< gave up; failureStatus() says why
    };

    explicit SaeAuth(const Callbacks& callbacks) :
      callbacks(callbacks) {}
    ~SaeAuth() { reset(); }

    /// @brief Builds and sends the first commit for a password element.
    Outcome start(const uint8_t pwe[Sae::pointLength], bool hashToElement);

    /// @brief Takes an Authentication frame body from the AP.
    Outcome receive(const uint8_t* body, size_t length);

    /// @brief The retransmission timer expired.
    Outcome timeout();

    void reset();

    [[nodiscard]] bool isAccepted() const { return state == State::Accepted; }
    [[nodiscard]] bool isActive() const { return (state == State::Committed) || (state == State::Confirmed); }
    [[nodiscard]] uint16_t failureStatus() const { return failure; }
    [[nodiscard]] const uint8_t* pmk() const { return exchange.pmk(); }
    [[nodiscard]] const uint8_t* pmkid() const { return exchange.pmkid(); }

    SaeAuth(const SaeAuth&) = delete;
    SaeAuth& operator=(const SaeAuth&) = delete;
    SaeAuth(SaeAuth&&) = delete;
    SaeAuth& operator=(SaeAuth&&) = delete;

  private:
    enum class State : uint8_t {
      Nothing,
      Committed,
      Confirmed,
      Accepted,
    };

    bool sendCommit();
    bool sendConfirm();
    Outcome fail(uint16_t status);
    Outcome handleCommit(uint16_t status, const uint8_t* data, size_t length);
    Outcome handleAntiClogging(const uint8_t* data, size_t length);
    Outcome handleConfirm(uint16_t status, const uint8_t* data, size_t length);

    Callbacks callbacks;
    Sae::Exchange exchange;
    State state = State::Nothing;
    bool h2e = false;
    uint8_t sync = 0U;
    uint16_t sendConfirmCounter = 0U;
    uint16_t failure = 0U;
    uint8_t token[maxTokenLength] = { 0U };
    size_t tokenLength = 0U;
    uint8_t frame[maxBodyLength] = { 0U };
  };

}  // namespace WifiSecurity
