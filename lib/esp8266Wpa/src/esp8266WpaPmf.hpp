#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief Station-side management frame protection (IEEE 802.11-2020 12.6.19, 11.13): CCMP for
/// unicast robust management frames, BIP-CMAC-128 for group-addressed ones, and the SA Query
/// procedure that keeps a forged deauthentication from ending the association. Timings follow
/// hostap (201 ms retry, 1000 ms limit, at most one procedure per 10 s).
namespace Esp8266Wpa {

  class Pmf final {
  public:
    static constexpr size_t headerLength = 24U;
    static constexpr size_t overhead = 16U;         ///< CCMP header and MIC a protected frame adds
    static constexpr uint32_t saQueryRetryMs = 201U;
    static constexpr uint32_t saQueryMaxMs = 1000U;
    static constexpr uint32_t saQueryHoldoffMs = 10000U;
    static constexpr uint16_t reasonPreviousAuthNotValid = 2U;

    struct Callbacks {
      void* context = nullptr;
      /// Sends an action frame body (category onwards) to the AP; it goes out protected.
      /// @return False when it cannot go out now, as away from the AP's channel.
      bool (*sendAction)(void* context, const uint8_t* body, size_t length) = nullptr;
      /// The SA Query went unanswered: the AP no longer knows this association.
      void (*disconnect)(void* context, uint16_t reason) = nullptr;
      void (*random)(uint8_t* out, size_t length) = nullptr;
    };

    enum class Rx : uint8_t {
      Pass,                                         ///< hand on as it is
      Decrypted,                                    ///< hand on: now plaintext with a shorter length
      Drop,                                         ///< drop it
      Consumed,                                     ///< handled here (SA Query); drop it
    };

    explicit Pmf(const Callbacks& callbacks) :
      callbacks(callbacks) {}
    ~Pmf() { reset(); }

    /// @brief Turns protection on for an association, with its pairwise TK.
    void begin(const uint8_t ownAddress[6], const uint8_t apAddress[6], const uint8_t key[16]);

    /// @brief Takes the TK of a PTK rekey: packet numbers restart, the IGTK stays.
    void rekeyPairwise(const uint8_t key[16]);

    /// @brief Installs an IGTK (key ID 4 or 5) with the IPN to start after.
    bool setIgtk(uint16_t keyId, const uint8_t start[6], const uint8_t key[16]);

    void reset();
    [[nodiscard]] bool isActive() const { return active; }

    /// @brief Checks a received management frame (header and body, no FCS) and decrypts it
    /// in place when it is protected. `length` is updated. Before begin() a protected robust
    /// frame is dropped and every other one passes.
    Rx receive(uint8_t* frame, size_t& length, uint32_t nowMs);

    /// @brief Whether a management frame must be protected when sent.
    static bool isRobust(const uint8_t* frame, size_t length);

    /// @brief Whether a frame may be one of ESP-NOW's or simple pair's under a peer's own key: a
    /// protected action frame with their key id, 3, which no pairwise key of a link has.
    static bool isPeerProtected(const uint8_t* frame, size_t length);

    /// @brief Protects an outgoing unicast robust management frame in place; it needs
    /// `overhead` bytes of room after `length`. @return The new length, or 0.
    size_t protect(uint8_t* frame, size_t length, size_t capacity);
    /// Protects with the packet number given, which must be higher than any used before under this TK.
    size_t protect(uint8_t* frame, size_t length, size_t capacity, uint64_t pn);

    /// @brief Drives the SA Query timers.
    void poll(uint32_t nowMs);

    [[nodiscard]] bool saQueryRunning() const { return saQueryCount > 0U; }

    Pmf(const Pmf&) = delete;
    Pmf& operator=(const Pmf&) = delete;
    Pmf(Pmf&&) = delete;
    Pmf& operator=(Pmf&&) = delete;

  private:
    static constexpr uint8_t maxQueries = 6U;

    void startSaQuery(uint32_t nowMs);
    void sendSaQueryRequest(uint32_t nowMs);
    Rx receiveGroup(const uint8_t* frame, size_t length);
    void receiveUnprotected(const uint8_t* frame, size_t length, uint32_t nowMs);
    Rx handleAction(const uint8_t* frame, size_t length);

    Callbacks callbacks;
    bool active = false;
    uint8_t own[6] = { 0U };
    uint8_t ap[6] = { 0U };
    uint8_t tk[16] = { 0U };
    uint64_t txPn = 0U;
    uint64_t rxPn = 0U;
    bool rxPnSet = false;
    uint8_t igtk[2][16] = { { 0U } };
    uint64_t ipn[2] = { 0U, 0U };
    bool igtkSet[2] = { false, false };

    uint8_t saQueryIds[maxQueries][2] = { { 0U } };
    uint8_t saQueryCount = 0U;
    uint32_t saQueryStart = 0U;
    uint32_t saQueryNext = 0U;
    uint32_t lastTrigger = 0U;
    bool triggered = false;
  };

}  // namespace Esp8266Wpa
