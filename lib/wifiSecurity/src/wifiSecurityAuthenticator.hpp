#pragma once

#include <stddef.h>
#include <stdint.h>

#include "wifiSecurityEapol.hpp"

/// @brief The access point side of the RSN 4-way handshake (IEEE 802.11-2020 12.7.6) for
/// WPA2-Personal (PSK, 00-0F-AC:2) and WPA3-Personal (SAE, 00-0F-AC:8, hash-to-element), alone
/// or together as WPA3 transition mode, with CCMP-128 as pairwise and group cipher and management
/// frame protection (BIP-CMAC-128) as configured; SAE always comes with it. It follows the checks
/// of hostap's ap/wpa_auth.c: a fresh ANonce for each handshake, a replay counter that grows with
/// every frame sent and accepts only answers to frames of the current message, the station's RSN
/// element in message 2 equal byte for byte to its association request's, the pairwise key
/// installed once, after message 4, and the station's data let through only then. Message 3
/// carries the group key and, with PMF, the integrity group key, with their sequence counters.
/// rekeyGroup() replaces both through the group key handshake (12.7.7): every authorized station
/// gets the new keys under the other key ID while the old ones stay in use, and transmission
/// switches to them once each station has confirmed or been sent away.
namespace WifiSecurity {

  class Authenticator final {
  public:
    static constexpr size_t addressLength = Eapol::addressLength;
    static constexpr size_t pmkLength = Eapol::pmkLength;
    static constexpr size_t gtkLength = 16U;
    static constexpr uint8_t groupKeyId = 1U;       ///< the first group key's ID; rekeys alternate with 2
    static constexpr uint16_t integrityGroupKeyId = 4U;   ///< the first IGTK's ID; rekeys alternate with 5
    static constexpr uint8_t maxAttempts = 4U;      ///< frames of one message before giving up
    static constexpr uint32_t retryMs = 1000U;      ///< between two frames of one message
    static constexpr size_t maxRsnLength = 26U;     ///< the own RSN element
    static constexpr size_t rsnxLength = 3U;
    static constexpr uint16_t statusInvalidPmkid = 53U;

    enum class Pmf : uint8_t {
      Disabled,
      Capable,
      Required,
    };

    struct Config {
      bool psk = true;                              ///< offer WPA2-PSK
      bool sae = false;                             ///< offer SAE with hash-to-element
      Pmf pmf = Pmf::Disabled;                      ///< with SAE at least Capable
    };

    class Station;

    /// @brief What the handshake needs from its surroundings. Every callback gets `context`;
    /// none may remove a station from inside the call.
    struct Callbacks {
      void* context = nullptr;
      /// Sends an EAPOL frame (802.1X header onwards) to the station.
      bool (*send)(void* context, const Station& station, const uint8_t* frame, size_t length) = nullptr;
      /// Installs the station's pairwise key (CCMP-128).
      bool (*installPairwise)(void* context, const Station& station, const uint8_t tk[16]) = nullptr;
      /// Installs the group key (CCMP-128) for transmit, in place of the one before.
      bool (*installGroup)(void* context, uint8_t keyId, const uint8_t gtk[gtkLength]) = nullptr;
      /// Reads the transmit sequence counter (6 octets, low first) of the group key in use;
      /// without this callback stations are told zero.
      void (*groupSequence)(void* context, uint8_t rsc[6]) = nullptr;
      /// Installs the integrity group key (BIP-CMAC-128); needed with PMF.
      bool (*installIntegrityGroup)(void* context, uint16_t keyId, const uint8_t igtk[gtkLength]) = nullptr;
      /// Reads the integrity group key's packet number, as groupSequence() does.
      void (*integrityGroupSequence)(void* context, uint8_t ipn[6]) = nullptr;
      /// The PMK and PMKID of the station's accepted SAE exchange, or false; needed with SAE.
      bool (*saePmk)(void* context, const Station& station, const uint8_t** pmk, const uint8_t** pmkid) = nullptr;
      /// The handshake finished and the station's data may pass.
      void (*authorize)(void* context, const Station& station) = nullptr;
      /// The station failed and is to be sent away with this reason.
      void (*deauthenticate)(void* context, const Station& station, uint16_t reason) = nullptr;
      /// Fills a buffer from a cryptographically secure generator.
      void (*random)(uint8_t* out, size_t length) = nullptr;
    };

    /// @brief One associated station's handshake.
    class Station final {
    public:
      /// @param handle whatever the caller tells its stations apart by; the callbacks get it back.
      Station(const uint8_t address[addressLength], void* handle);
      ~Station();

      [[nodiscard]] const uint8_t* address() const { return stationAddress; }
      [[nodiscard]] void* handle() const { return userHandle; }
      [[nodiscard]] bool isAuthorized() const { return (state == State::Completed) || (state == State::GroupMessage1); }
      [[nodiscard]] uint8_t akm() const { return stationAkm; }
      /// @brief Whether management frames to and from the station are protected.
      [[nodiscard]] bool usesPmf() const { return pmf; }

      Station(const Station&) = delete;
      Station& operator=(const Station&) = delete;
      Station(Station&&) = delete;
      Station& operator=(Station&&) = delete;

    private:
      friend class Authenticator;

      enum class State : uint8_t {
        Idle,
        Admitted,
        Message1,                                   ///< message 1 sent, waiting for message 2
        Message3,                                   ///< message 3 sent, waiting for message 4
        Completed,
        GroupMessage1,                              ///< authorized; group message 1 sent, waiting for 2
        Failed,
      };

      void wipe();

      uint8_t stationAddress[addressLength] = { 0U };
      void* userHandle = nullptr;
      Station* next = nullptr;                      ///< in the authenticator's list of stations
      State state = State::Idle;
      uint8_t attempts = 0U;
      uint64_t replay = 0U;                         ///< counter of the last frame sent
      uint64_t window = 0U;                         ///< first counter of the current message
      uint32_t deadline = 0U;
      uint8_t elementDigest[32] = { 0U };           ///< of the association request's RSN element
      uint8_t stationAkm = 0U;
      bool pmf = false;
      uint8_t pmk[pmkLength] = { 0U };
      uint8_t anonce[Eapol::nonceLength] = { 0U };
      Eapol::Ptk ptk = {};                          ///< KCK and KEK stay for the group key handshake
    };

    enum class Outcome : uint8_t {
      Ignored,                                      ///< dropped: malformed, replayed, forged or unexpected
      Answered,                                     ///< message 2 verified, message 3 sent
      Authorized,                                   ///< message 4 verified, keys in, port open
      Rekeyed,                                      ///< group message 2 verified
      Failed,                                       ///< the station is being sent away
    };

    explicit Authenticator(const Callbacks& callbacks);
    ~Authenticator() { end(); }

    /// @brief Starts serving: builds the own RSN element and RSNXE, draws the group keys and
    /// installs them.
    /// @param pskPmk The PSK's PMK; may be nullptr without PSK.
    /// @return false for a configuration that is not allowed, a missing callback, or a group key
    /// that does not go in.
    bool begin(const uint8_t address[addressLength], const Config& settings, const uint8_t* pskPmk);

    /// @brief begin() for WPA2-PSK without PMF.
    bool begin(const uint8_t address[addressLength], const uint8_t key[pmkLength]) { return begin(address, Config(), key); }

    /// @brief Stops serving and wipes every key. The stations are forgotten, not deauthenticated.
    void end();

    /// @brief The RSN element (header included) beacons and message 3 carry.
    [[nodiscard]] const uint8_t* rsnElement() const { return ownElements; }
    [[nodiscard]] size_t rsnElementLength() const { return ownRsnLength; }

    /// @brief What beacons carry: the RSN element, followed by the RSNXE with SAE.
    [[nodiscard]] const uint8_t* beaconElements() const { return ownElements; }
    [[nodiscard]] size_t beaconElementsLength() const { return ownRsnLength + ownRsnxLength; }

    /// @brief Checks the RSN element (header included) of a station's association request and
    /// picks the station's PMK.
    /// @return false when it asks for a cipher or AKM not offered, for a protection the other side
    /// does not support, for SAE without PMF or without an accepted exchange, or names a PMKID
    /// other than that exchange's.
    bool admit(Station& station, const uint8_t* element, size_t length) const;

    /// @brief Whether a (re)association request's RSN element (header included) asks for SAE
    /// without the station's accepted exchange behind it: there is none, or the element names
    /// PMKIDs and not that one. Such a request is refused with statusInvalidPmkid, which sends the
    /// station back to a full SAE exchange.
    /// @param exchangePmkid the PMKID of the station's accepted exchange, or nullptr.
    [[nodiscard]] bool needsFreshSae(const uint8_t* element, size_t length, const uint8_t* exchangePmkid) const;

    [[nodiscard]] const Config& configuration() const { return config; }

    /// @brief Starts the handshake of an admitted station: sends message 1.
    bool start(Station& station, uint32_t nowMs);

    /// @brief Takes an EAPOL frame (802.1X header onwards) from the station.
    Outcome receive(Station& station, uint8_t* frame, size_t length, uint32_t nowMs);

    /// @brief Starts a group rekey: draws a new group key and, with PMF, a new IGTK, and sends
    /// group message 1 to every authorized station.
    /// @return false when not serving or a rekey is still running.
    bool rekeyGroup(uint32_t nowMs);

    /// @brief Whether a group rekey is waiting for stations.
    [[nodiscard]] bool isRekeying() const { return rekeying; }

    /// @brief Retransmits what is due and gives up on stations past their last attempt.
    /// @return true while some handshake is waiting for an answer.
    bool tick(uint32_t nowMs);

    /// @brief Forgets a station before it is destroyed.
    void remove(Station& station);

    Authenticator(const Authenticator&) = delete;
    Authenticator& operator=(const Authenticator&) = delete;
    Authenticator(Authenticator&&) = delete;
    Authenticator& operator=(Authenticator&&) = delete;

  private:
    bool saeKey(const Station& station, const uint8_t* pmkids, uint16_t pmkidCount, const uint8_t** key) const;
    bool sendMessage1(Station& station);
    bool sendMessage3(Station& station);
    bool sendGroupMessage1(Station& station);
    size_t groupKdes(const Station& station, bool next, uint8_t* out) const;
    bool sendKey(Station& station, uint16_t info, uint16_t keyLength, const uint8_t* nonce, const uint8_t* rsc, const uint8_t* keyData, size_t keyDataLength, bool withMic) const;
    bool sendWrapped(Station& station, uint16_t info, uint16_t keyLength, const uint8_t* nonce, const uint8_t* rsc, uint8_t* plain, size_t length);
    Outcome processMessage2(Station& station, uint8_t* frame, size_t frameLength, uint32_t nowMs);
    Outcome processMessage4(Station& station, uint8_t* frame, size_t frameLength, uint32_t nowMs);
    Outcome processGroupMessage2(Station& station, uint8_t* frame, size_t frameLength);
    void startGroupHandshake(Station& station, uint32_t nowMs);
    static bool isWaiting(const Station& station);
    void retry(Station& station, uint32_t nowMs);
    void finishRekey();
    void link(Station& station);
    void unlink(Station& station);
    Outcome fail(Station& station, uint16_t reason);

    Callbacks callbacks;
    bool serving = false;
    uint8_t ownAddress[addressLength] = { 0U };
    uint8_t pmk[pmkLength] = { 0U };
    uint8_t gtk[gtkLength] = { 0U };              ///< in use for transmit
    uint8_t igtk[gtkLength] = { 0U };
    uint8_t nextGtk[gtkLength] = { 0U };          ///< handed out by a running rekey
    uint8_t nextIgtk[gtkLength] = { 0U };
    uint8_t gtkId = groupKeyId;
    uint16_t igtkId = integrityGroupKeyId;
    bool rekeying = false;
    Config config;
    uint8_t ownElements[maxRsnLength + rsnxLength] = { 0U };   ///< RSN element, then RSNXE
    size_t ownRsnLength = 0U;
    size_t ownRsnxLength = 0U;
    Station* stations = nullptr;                  ///< every started station, until remove() or a failure
  };

}  // namespace WifiSecurity
