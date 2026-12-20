#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief The access point's CCMP-128 in software (IEEE 802.11-2020 12.5.3): a pairwise key for
/// each associated station and one group key. Received frames are checked against a replay
/// counter per station and traffic class that only ever grows; transmitted frames are refused
/// unless their packet number exceeds the last one sent under the same key, so no nonce is
/// ever used twice. Keys are wiped when they are replaced or removed.
namespace WifiSecurity {

  class ApCipher final {
  public:
    static constexpr size_t addressLength = 6U;
    static constexpr size_t keyLength = 16U;
    static constexpr size_t maxStations = 8U;       ///< the SDK's SoftAP limit
    static constexpr size_t overhead = 16U;         ///< CCMP header and MIC
    static constexpr size_t micLength = 8U;

    ApCipher() = default;
    ~ApCipher() { clear(); }

    /// @brief Installs a station's pairwise key; its packet numbers start over.
    /// @return false when the table is full or memory runs out.
    bool setPairwise(const uint8_t address[addressLength], const uint8_t key[keyLength]);

    /// @brief Forgets a station and wipes its key.
    void removeStation(const uint8_t address[addressLength]);

    /// @brief Installs the group key under key ID 1-3; its transmit packet numbers start over.
    bool setGroup(uint8_t keyId, const uint8_t key[keyLength]);

    /// @brief Forgets every key.
    void clear();

    [[nodiscard]] bool hasStation(const uint8_t address[addressLength]) const;

    /// @brief Verifies and decrypts in place a protected data or management frame a station sent
    /// to this AP. The MAC header, the CCMP header and the MIC stay where they are.
    /// @return false for a frame not individually addressed, from an unknown station, malformed,
    /// forged or replayed: it must be dropped.
    bool receive(uint8_t* frame, size_t length);

    /// @brief Whether an unprotected frame from a station may pass: not a data frame that carries
    /// data from a station that has its pairwise key.
    [[nodiscard]] bool admitsPlain(const uint8_t* frame, size_t length) const;

    /// @brief Encrypts in place a frame that carries its CCMP header already: with the group
    /// key when addressed to a group, else with the addressee's pairwise key. Appends the MIC,
    /// so the buffer needs `micLength` bytes beyond `length`.
    /// @return The new length, or 0 when there is no key or the packet number is not fresh.
    size_t transmit(uint8_t* frame, size_t length);

    ApCipher(const ApCipher&) = delete;
    ApCipher& operator=(const ApCipher&) = delete;
    ApCipher(ApCipher&&) = delete;
    ApCipher& operator=(ApCipher&&) = delete;

  private:
    static constexpr size_t replaySlots = 18U;      ///< 16 TIDs, non-QoS data, management

    struct Station {
      uint8_t address[addressLength];
      uint8_t key[keyLength];
      uint64_t lastSent;
      bool sent;
      uint64_t received[replaySlots];
      uint32_t receivedSeen;                        ///< bit n: slot n has a counter
    };

    Station* find(const uint8_t address[addressLength]) const;
    static void wipe(Station* station);

    Station* stations[maxStations] = {};
    uint8_t groupKey[keyLength] = { 0U };
    uint8_t groupKeyId = 0U;                        ///< 0: no group key
    uint64_t groupLastSent = 0U;
    bool groupSent = false;
  };

}  // namespace WifiSecurity
