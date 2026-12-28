#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief What a station takes of the data frames it receives on an RSN link. The hardware has
/// decrypted a protected frame already and left its cipher header in place; this checks where the
/// frame came from, that it was protected with the right key, and its packet number, which only
/// grows per key and traffic class (IEEE 802.11-2020 12.5.3.4.4). Fragments and A-MSDUs are
/// refused whole, so none can be mixed from frames of different keys.
namespace Esp8266Wpa {

  class DataFilter final {
  public:
    static constexpr size_t addressLength = 6U;

    enum class Verdict : uint8_t {
      Pass,
      Foreign,                                      ///< not sent by the access point to its stations
      Fragment,                                     ///< a fragment or an A-MSDU
      Plain,                                        ///< unprotected, and not EAPOL
      Undecrypted,                                  ///< the hardware found no key or a wrong MIC
      NoKey,                                        ///< under a key that is not in, or not for such a frame
      Replay,                                       ///< a packet number not above the last one
      Malformed,
    };

    /// @brief The pairwise key is in; its packet numbers start over.
    void pairwiseInstalled();

    /// @brief The group key `keyId` (0-3) is in; frames up to packet number `pn` are old.
    void groupInstalled(uint8_t keyId, uint64_t pn, bool tkip);

    /// @brief Judges a data frame, FCS excluded, and records its packet number when it passes.
    /// @param status the hardware's receive status, 0 for a frame without a fault.
    Verdict receive(const uint8_t* frame, size_t length, const uint8_t bssid[addressLength], uint8_t status);

    /// @brief Whether the last frame received was an EAPOL frame that came protected.
    [[nodiscard]] bool eapolProtected() const { return protectedEapol; }

  private:
    static constexpr size_t unicastSlots = 17U;     ///< 16 TIDs, non-QoS data
    static constexpr size_t groupSlots = 4U;

    struct Group {
      uint64_t pn;
      bool installed;
      bool tkip;
    };

    uint64_t unicastPn[unicastSlots]{};
    Group groups[groupSlots]{};
    bool pairwise{};
    bool protectedEapol{};
  };

}  // namespace Esp8266Wpa
