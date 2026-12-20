#pragma once

#include <stddef.h>
#include <stdint.h>

#include "wifiSecurityEapol.hpp"

/// @brief The access point side of the RSN 4-way handshake (IEEE 802.11-2020 12.7.6) for
/// WPA2-Personal: PSK (00-0F-AC:2) with CCMP-128 as pairwise and group cipher, without
/// management frame protection. It follows the checks of hostap's ap/wpa_auth.c: a fresh ANonce
/// for each handshake, a replay counter that grows with every frame sent and accepts only
/// answers to frames of the current message, the station's RSN element in message 2 equal byte
/// for byte to its association request's, the pairwise key installed once, after message 4, and
/// the station's data let through only then. Message 3 carries the group key, drawn once by
/// begin(), with its transmit sequence counter.
namespace WifiSecurity {

  class Authenticator final {
  public:
    static constexpr size_t addressLength = Eapol::addressLength;
    static constexpr size_t pmkLength = Eapol::pmkLength;
    static constexpr size_t gtkLength = 16U;
    static constexpr uint8_t groupKeyId = 1U;
    static constexpr uint8_t maxAttempts = 4U;      ///< frames of one message before giving up
    static constexpr uint32_t retryMs = 1000U;      ///< between two frames of one message
    static constexpr size_t maxRsnLength = 22U;     ///< the own RSN element

    class Station;

    /// @brief What the handshake needs from its surroundings. Every callback gets `context`;
    /// none may remove a station from inside the call.
    struct Callbacks {
      void* context = nullptr;
      /// Sends an EAPOL frame (802.1X header onwards) to the station.
      bool (*send)(void* context, const Station& station, const uint8_t* frame, size_t length) = nullptr;
      /// Installs the station's pairwise key (CCMP-128).
      bool (*installPairwise)(void* context, const Station& station, const uint8_t tk[16]) = nullptr;
      /// Installs the group key (CCMP-128) for transmit.
      bool (*installGroup)(void* context, uint8_t keyId, const uint8_t gtk[gtkLength]) = nullptr;
      /// Reads the group key's transmit sequence counter (6 octets, low first); without this
      /// callback stations are told zero.
      void (*groupSequence)(void* context, uint8_t rsc[6]) = nullptr;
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
      [[nodiscard]] bool isAuthorized() const { return state == State::Completed; }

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
        Failed,
      };

      void wipe();

      uint8_t stationAddress[addressLength] = { 0U };
      void* userHandle = nullptr;
      Station* next = nullptr;                      ///< in the authenticator's pending list
      State state = State::Idle;
      uint8_t attempts = 0U;
      uint64_t replay = 0U;                         ///< counter of the last frame sent
      uint64_t window = 0U;                         ///< first counter of the current message
      uint32_t deadline = 0U;
      uint8_t elementDigest[32] = { 0U };           ///< of the association request's RSN element
      uint8_t anonce[Eapol::nonceLength] = { 0U };
      Eapol::Ptk ptk = {};
    };

    enum class Outcome : uint8_t {
      Ignored,                                      ///< dropped: malformed, replayed, forged or unexpected
      Answered,                                     ///< message 2 verified, message 3 sent
      Authorized,                                   ///< message 4 verified, keys in, port open
      Failed,                                       ///< the station is being sent away
    };

    explicit Authenticator(const Callbacks& callbacks);
    ~Authenticator() { end(); }

    /// @brief Starts serving: builds the own RSN element, draws the group key and installs it.
    /// @return false when a callback is missing or the group key does not go in.
    bool begin(const uint8_t address[addressLength], const uint8_t key[pmkLength]);

    /// @brief Stops serving and wipes every key. The stations are forgotten, not deauthenticated.
    void end();

    /// @brief The RSN element (header included) beacons and message 3 carry.
    [[nodiscard]] const uint8_t* rsnElement() const { return ownRsn; }
    [[nodiscard]] size_t rsnElementLength() const { return ownRsnLength; }

    /// @brief Checks the RSN element (header included) of a station's association request.
    /// @return false when it asks for anything but PSK with CCMP, or requires MFP.
    bool admit(Station& station, const uint8_t* element, size_t length) const;

    /// @brief Starts the handshake of an admitted station: sends message 1.
    bool start(Station& station, uint32_t nowMs);

    /// @brief Takes an EAPOL frame (802.1X header onwards) from the station.
    Outcome receive(Station& station, uint8_t* frame, size_t length, uint32_t nowMs);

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
    bool sendMessage1(Station& station);
    bool sendMessage3(Station& station);
    bool sendKey(Station& station, uint16_t info, const uint8_t* rsc, const uint8_t* keyData, size_t keyDataLength, bool withMic) const;
    Outcome processMessage2(Station& station, uint8_t* frame, size_t frameLength, uint32_t nowMs);
    Outcome processMessage4(Station& station, uint8_t* frame, size_t frameLength);
    void link(Station& station);
    void unlink(Station& station);
    Outcome fail(Station& station, uint16_t reason);

    Callbacks callbacks;
    bool serving = false;
    uint8_t ownAddress[addressLength] = { 0U };
    uint8_t pmk[pmkLength] = { 0U };
    uint8_t gtk[gtkLength] = { 0U };
    uint8_t ownRsn[maxRsnLength] = { 0U };
    size_t ownRsnLength = 0U;
    Station* pending = nullptr;
  };

}  // namespace WifiSecurity
