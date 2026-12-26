#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp8266WpaSae.hpp"

/// @brief The access point side of the SAE authentication exchange (IEEE 802.11-2020 12.4.8)
/// for group 19 with hash-to-element only. A peer's commit is answered with the own commit and
/// confirm; its confirm, once verified, leaves the PMK in a cache that outlives the exchange.
/// The accepted exchange stays for `acceptedHoldMs`, to answer a peer that repeats its confirm
/// because the own one was lost (12.4.8, the Accepted state); it does not count as open.
/// Each commit costs two scalar multiplications, so the responder bounds them: a peer must echo
/// an anti-clogging token (12.4.6) while another exchange is open, and no more than
/// `maxCommitsPerSecond` commits are computed per second; the rest are dropped and retransmitted
/// by their stations. A commit is computed in steps of at most one scalar multiplication each,
/// driven by work(), so that the caller can let other work run between them. It works on
/// Authentication frame bodies, from the algorithm number on.
namespace Esp8266Wpa {

  class SaeResponder final {
  public:
    static constexpr uint16_t algorithmSae = 3U;
    static constexpr size_t addressLength = 6U;
    static constexpr size_t maxExchanges = 2U;      ///< open at once
    static constexpr size_t maxAccepted = 8U;       ///< PMKs kept, the SDK's station limit
    static constexpr size_t antiCloggingThreshold = 1U;   ///< open exchanges before a token is required
    static constexpr uint8_t maxCommitsPerSecond = 2U;
    static constexpr uint32_t retransmitMs = 1000U; ///< dot11RSNASAERetransPeriod
    static constexpr uint8_t maxSync = 5U;          ///< dot11RSNASAESync
    static constexpr uint32_t acceptedHoldMs = maxSync * retransmitMs;
    static constexpr uint16_t acceptedSendConfirm = 0xffffU;   ///< the counter of a confirm from the accepted state
    static constexpr size_t tokenLength = 32U;
    static constexpr size_t maxBodyLength = 8U + Sae::scalarLength + Sae::elementLength;
    static constexpr size_t maxRejectedGroupsLength = 64U;   ///< of a commit's Rejected Groups list

    static constexpr uint16_t statusSuccess = 0U;
    static constexpr uint16_t statusAntiClogging = 76U;
    static constexpr uint16_t statusUnsupportedGroup = 77U;
    static constexpr uint16_t statusHashToElement = 126U;

    struct Callbacks {
      void* context = nullptr;
      /// Sends an Authentication frame with this body to the peer.
      bool (*send)(void* context, const uint8_t peer[addressLength], const uint8_t* body, size_t length) = nullptr;
      void (*random)(uint8_t* out, size_t length) = nullptr;
    };

    enum class Outcome : uint8_t {
      Ignored,                                      ///< dropped: malformed, unexpected, forged or over the limits
      Sent,                                         ///< answered
      Accepted,                                     ///< the peer's confirm verified: its PMK is in the cache
      Queued,                                       ///< a commit taken: work() computes and sends the answer
    };

    explicit SaeResponder(const Callbacks& callbacks) :
      callbacks(callbacks) {}
    ~SaeResponder() { end(); }

    /// @brief Starts serving with the password's hash-to-element PT.
    /// @return false when a callback is missing.
    bool begin(const uint8_t ownAddress[addressLength], const uint8_t pt[Sae::pointLength]);

    /// @brief Ends every exchange and wipes every key.
    void end();

    /// @brief Takes an Authentication frame body (algorithm 3) from a peer.
    Outcome receive(const uint8_t peer[addressLength], const uint8_t* body, size_t length, uint32_t nowMs);

    /// @brief Computes the next step of a queued commit; after its last one the own commit and
    /// confirm go out, and a commit that fails a check is dropped. @return true while a step remains.
    bool work(uint32_t nowMs);

    /// @brief Retransmits the confirms that are due, gives up on exchanges past `maxSync` and
    /// wipes accepted ones past `acceptedHoldMs`. @return true while there is one of either.
    bool tick(uint32_t nowMs);

    /// @brief The PMK and PMKID of a peer whose exchange was accepted, or false.
    bool pmkFor(const uint8_t peer[addressLength], const uint8_t** pmk, const uint8_t** pmkid) const;

    /// @brief Forgets a peer's exchange and PMK.
    void forget(const uint8_t peer[addressLength]);

    /// @brief The exchanges not accepted yet.
    [[nodiscard]] size_t openExchanges() const;

    SaeResponder(const SaeResponder&) = delete;
    SaeResponder& operator=(const SaeResponder&) = delete;
    SaeResponder(SaeResponder&&) = delete;
    SaeResponder& operator=(SaeResponder&&) = delete;

  private:
    enum class Step : uint8_t {
      Pwe,                                          ///< the PWE from the PT
      Commit,                                       ///< the own commit
      Partial,                                      ///< the first half of the peer's commit
      Key,                                          ///< the second half, into the keys
      Done,                                         ///< answered
      Accepted,                                     ///< its PMK is in the cache
    };

    struct Exchange {
      uint8_t peer[addressLength] = { 0U };
      uint8_t peerScalar[Sae::scalarLength] = { 0U };
      uint8_t peerElement[Sae::elementLength] = { 0U };
      uint8_t pwe[Sae::pointLength] = { 0U };     ///< the PWE, then the peer commit's first half
      uint8_t rejectedGroups[maxRejectedGroupsLength] = { 0U };
      size_t rejectedGroupsLength = 0U;
      bool hasRejectedGroups = false;
      Step step = Step::Pwe;
      Sae::Exchange sae;
      uint16_t sendConfirm = 0U;
      uint16_t peerSendConfirm = 0U;              ///< the counter of the last confirm that verified
      uint8_t sync = 0U;
      uint32_t lastSentMs = 0U;
    };

    struct Accepted {
      uint8_t peer[addressLength];
      uint8_t pmk[Sae::keyLength];
      uint8_t pmkid[Sae::pmkidLength];
      uint32_t serial;                              ///< larger is newer
      bool valid;
    };

    Outcome handleCommit(const uint8_t peer[addressLength], uint16_t status, const uint8_t* data, size_t length, uint32_t nowMs);
    Outcome repeatCommit(Exchange*& exchange, uint32_t nowMs);
    bool advance(Exchange& exchange, uint32_t nowMs);
    [[nodiscard]] bool tokenValid(const uint8_t peer[addressLength], const uint8_t* elements, const uint8_t* last) const;
    Outcome handleConfirm(const uint8_t peer[addressLength], uint16_t status, const uint8_t* data, size_t length, uint32_t nowMs);
    Outcome repeatConfirm(Exchange& exchange, uint16_t peerSendConfirm, uint32_t nowMs);
    bool sendCommitAndConfirm(Exchange& exchange, uint32_t nowMs);
    bool sendConfirm(Exchange& exchange, uint32_t nowMs);
    bool sendStatus(const uint8_t peer[addressLength], uint16_t status, const uint8_t* token);
    void makeToken(const uint8_t peer[addressLength], uint8_t token[tokenLength]) const;
    [[nodiscard]] bool rateAllows(uint32_t nowMs) const;
    Exchange** findExchange(const uint8_t peer[addressLength]);
    Exchange** vacate();
    void drop(Exchange*& exchange);
    void accept(const Exchange& exchange);

    Callbacks callbacks;
    bool serving = false;
    uint8_t ownAddress[addressLength] = { 0U };
    uint8_t pt[Sae::pointLength] = { 0U };
    uint8_t tokenKey[32] = { 0U };
    Exchange* exchanges[maxExchanges] = {};
    Accepted accepted[maxAccepted] = {};
    uint32_t acceptedSerial = 0U;
    uint32_t commitTimes[maxCommitsPerSecond] = { 0U };
    uint8_t commitCount = 0U;                       ///< entries of commitTimes in use, up to its size
    uint8_t commitNext = 0U;
    uint8_t frame[maxBodyLength] = { 0U };
  };

}  // namespace Esp8266Wpa
