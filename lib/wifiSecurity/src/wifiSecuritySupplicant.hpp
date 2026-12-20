#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief The station side of the RSN 4-way and group key handshakes (IEEE 802.11-2020 12.7.6,
/// 12.7.7) for PSK, PSK-SHA256 and SAE with CCMP-128, following the checks of hostap's
/// rsn_supp/wpa.c: replay counters advance only on frames whose MIC verified, the PTK of message
/// 1 stays temporary until message 3 proves it, message 3 must carry the ANonce of message 1 and
/// the AP's RSN element and RSNXE byte for byte, and no key is ever installed twice.
namespace WifiSecurity {

  class Supplicant final {
  public:
    static constexpr size_t addressLength = 6U;
    static constexpr size_t pmkLength = 32U;
    static constexpr size_t digestLength = 32U;
    static constexpr size_t maxOwnElementsLength = 48U;   ///< own RSN element and RSNXE together
    static constexpr size_t maxKeyDataLength = 320U;

    /// @brief What the handshake needs from its surroundings. Every callback gets `context`.
    struct Callbacks {
      void* context = nullptr;
      /// Sends an EAPOL frame (802.1X header onwards) to the AP. With `installAfter`, the
      /// caller calls transmitted() once the frame has left, and the keys go in only then.
      bool (*send)(void* context, const uint8_t* frame, size_t length, bool installAfter) = nullptr;
      /// Installs the pairwise temporal key (CCMP-128).
      bool (*installPairwise)(void* context, const uint8_t tk[16]) = nullptr;
      /// Installs a group key with its receive sequence counter (6 octets, low first).
      bool (*installGroup)(void* context, uint8_t cipher, uint8_t keyId, bool tx, const uint8_t* key, size_t keyLength, const uint8_t rsc[6]) = nullptr;
      /// Installs the integrity group key for BIP with its IPN (6 octets, low first).
      bool (*installIntegrityGroup)(void* context, uint16_t keyId, const uint8_t ipn[6], const uint8_t igtk[16]) = nullptr;
      /// The 4-way handshake finished and all keys are installed.
      void (*completed)(void* context) = nullptr;
      /// The handshake failed in a way that ends the association.
      void (*deauthenticate)(void* context, uint16_t reason) = nullptr;
      /// The AP sent a Transition Disable KDE (WPA3 13) in a verified message 3.
      void (*transitionDisable)(void* context, uint8_t bitmap) = nullptr;
      /// Fills a buffer from a cryptographically secure generator.
      void (*random)(uint8_t* out, size_t length) = nullptr;
    };

    /// @brief One association's parameters.
    struct Association {
      uint8_t ownAddress[addressLength] = { 0U };
      uint8_t apAddress[addressLength] = { 0U };
      uint8_t akm = 0U;                             ///< 2, 6 or 8 (00-0F-AC)
      uint8_t groupCipher = 0U;                     ///< 4 (CCMP) or 2 (TKIP)
      bool pmf = false;
      uint8_t pmk[pmkLength] = { 0U };
      const uint8_t* ownRsn = nullptr;              ///< as sent in the association request
      size_t ownRsnLength = 0U;
      const uint8_t* ownRsnx = nullptr;             ///< as sent, or nullptr
      size_t ownRsnxLength = 0U;
      uint8_t apElements[digestLength] = { 0U };    ///< apElementsDigest() of what the AP advertised
    };

    /// @brief The digest message 3's RSN element and RSNXE (headers included; `rsnx` may be
    /// nullptr) are compared by, so the AP's elements need not be kept whole.
    static void apElementsDigest(const uint8_t* rsn, size_t rsnLength, const uint8_t* rsnx, size_t rsnxLength, uint8_t out[digestLength]);

    enum class Outcome : uint8_t {
      Ignored,                                      ///< dropped: malformed, replayed, forged or unexpected
      Answered,                                     ///< processed and answered
      Failed,                                       ///< the association was torn down
    };

    explicit Supplicant(const Callbacks& callbacks);
    ~Supplicant() { reset(); }

    /// @brief Starts a new association. @return false for parameters it cannot work with.
    bool begin(const Association& params);

    /// @brief Ends the association and wipes every key.
    void reset();

    /// @brief Takes an EAPOL frame (802.1X header onwards) from `source`. The frame is used as
    /// scratch space. `wasProtected` tells whether it arrived encrypted.
    Outcome receive(const uint8_t source[addressLength], uint8_t* frame, size_t length, bool wasProtected);

    /// @brief The frame sent with `installAfter` has left: installs the keys of message 3.
    void transmitted();

    [[nodiscard]] bool isCompleted() const { return state == State::Completed; }
    [[nodiscard]] bool pairwiseInstalled() const { return ptkInstalled; }

    Supplicant(const Supplicant&) = delete;
    Supplicant& operator=(const Supplicant&) = delete;
    Supplicant(Supplicant&&) = delete;
    Supplicant& operator=(Supplicant&&) = delete;

  private:
    enum class State : uint8_t {
      Idle,
      Handshake,
      InstallPending,
      Completed,
    };

    struct Ptk {
      uint8_t kck[16];
      uint8_t kek[16];
      uint8_t tk[16];
    };

    [[nodiscard]] uint8_t descriptorVersion() const;
    void derivePtk(const uint8_t anonce[32], Ptk& out) const;
    bool micMatches(const uint8_t kck[16], uint8_t* frame, size_t length) const;
    /// Checks the MIC of a received frame and takes its replay counter if it verifies.
    bool verifyMic(uint8_t* frame, size_t frameLength);
    bool decryptKeyData(uint16_t info, uint8_t* keyData, size_t& keyDataLength) const;
    void writeMic(const uint8_t kck[16], uint8_t* frame, size_t length) const;
    bool sendKey(const uint8_t* request, uint16_t keyInfo, const uint8_t* nonce, const uint8_t* keyData, size_t keyDataLength, const uint8_t kck[16], bool installAfter);
    Outcome processMessage1(const uint8_t* key, bool wasProtected);
    Outcome processMessage3(const uint8_t* key, const uint8_t* keyData, size_t keyDataLength);
    Outcome processGroup1(const uint8_t* key, const uint8_t* keyData, size_t keyDataLength);
    bool installGtk(const uint8_t* kde, size_t length, const uint8_t* rsc);
    bool installIgtk(const uint8_t* kde, size_t length);
    void installPending();
    Outcome fail(uint16_t reason);

    Callbacks callbacks;
    State state = State::Idle;
    Association association;
    uint8_t ownElements[maxOwnElementsLength] = { 0U };   ///< the key data of message 2
    size_t ownElementsLength = 0U;

    uint8_t replayCounter[8] = { 0U };
    bool replayCounterSet = false;
    uint8_t anonce[32] = { 0U };
    uint8_t snonce[32] = { 0U };
    bool renewSnonce = true;
    Ptk tptk = {};
    bool tptkSet = false;
    Ptk ptk = {};
    bool ptkSet = false;
    bool ptkInstalled = false;

    uint8_t gtk[32] = { 0U };
    size_t gtkLength = 0U;
    uint8_t igtk[16] = { 0U };
    bool igtkSet = false;

    // Keys of message 3 waiting for message 4 to leave.
    uint8_t pendingGtkKde[34] = { 0U };
    size_t pendingGtkKdeLength = 0U;
    uint8_t pendingRsc[6] = { 0U };
    uint8_t pendingIgtkKde[24] = { 0U };
    bool pendingIgtk = false;
    bool pendingTransitionDisable = false;
    uint8_t pendingTransitionBitmap = 0U;
  };

}  // namespace WifiSecurity
