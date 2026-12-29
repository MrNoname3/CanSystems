#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp8266Net80211InputRules.hpp"

/// @brief The decisions of the SDK's ieee80211_scan.o on plain data: which channel and which probe
/// request come next, which beacons go into the scan list and which belong to the configured
/// access point, and what a scan list entry says of a BSS. Where the SDK wrote past a probe SSID's
/// slot or read past an element, these stop.

namespace Esp8266Net80211::ScanRules {

  constexpr size_t ssidMax = 32U;
  constexpr uint32_t probeSlots = 2U;

  /// @brief Filter::probeMode values.
  constexpr uint8_t probeOff = 0U;
  constexpr uint8_t probeSsid = 1U;
  constexpr uint8_t probeBroadcast = 2U;

  /// @brief A probe SSID: its length, then the SSID, zero-padded.
  struct ProbeSsid {
    uint32_t length;
    uint8_t ssid[ssidMax];
  };

  /// @brief The scan's probe and filter settings, laid out as the SDK keeps them in gScanStruct.
  struct Filter {
    ProbeSsid probes[probeSlots];
    uint8_t probeMode[probeSlots];
    uint8_t nextProbe;                            ///< the slot takeProbe() looks at first
    uint8_t desiredChannel;                       ///< a channel index, 0xff for none
    uint8_t bssid[6];
    uint8_t bssidOn;                              ///< 1: only this BSSID's beacons go into the scan list
    uint8_t hiddenToo;                            ///< whether hidden networks' beacons are taken
  };
  static_assert(sizeof(Filter) == 0x54U, "the SDK's layout");

  /// @brief Sets a probe slot's mode, and for probeSsid its SSID, cut to ssidMax. A slot past
  /// probeSlots is left alone.
  void setProbe(Filter& filter, uint32_t slot, const uint8_t* ssid, uint32_t length, uint8_t mode);

  /// @brief Turns a probe slot off and forgets its SSID length.
  void removeProbe(Filter& filter, uint32_t slot);

  /// @brief The next slot to send a probe request for, from nextProbe on, which then points past it.
  /// @return The slot, or -1 when no slot from nextProbe on is on.
  int32_t takeProbe(Filter& filter);

  /// @brief Whether a beacon of this SSID element and BSSID goes into the scan list: slot 1's SSID
  /// and the BSSID filter, where they are on, must match.
  bool listAccepts(const Filter& filter, const uint8_t* ssidIe, const uint8_t* bssid);

  /// @brief Whether the SSID element is that of a probe slot with an SSID.
  bool matchesProbe(const Filter& filter, const uint8_t* ssidIe);

  /// @brief The access point the station is configured for.
  struct Target {
    uint32_t ssidLength;
    const uint8_t* ssid;
    uint8_t bssidSet;
    const uint8_t* bssid;
  };

  /// @brief Whether a beacon may be the target's: its SSID, or its BSSID when one is set.
  bool isCandidate(const Target& target, const uint8_t* ssidIe, const uint8_t* bssid);

  /// @brief Whether the station may join this BSS: the target's SSID unless the beacon hides it,
  /// the target's BSSID if set, and not an IBSS.
  bool profileMatches(const Target& target, const InputRules::Beacon& beacon, const uint8_t* bssid);

  /// @brief securityOf() values, as the SDK's auth_type keeps them.
  constexpr uint8_t securityOpen = 0U;
  constexpr uint8_t securityWep = 1U;
  constexpr uint8_t securityWpa = 2U;
  constexpr uint8_t securityRsn = 3U;

  /// @brief The security the station uses with this BSS: RSN over WPA over WEP.
  uint8_t securityOf(const InputRules::Beacon& beacon);

  /// @brief Whether an SSID element is empty or all zeros.
  bool isHidden(const uint8_t* ssidIe);

  /// @brief The SDK's CIPHER_TYPE for a libwpa cipher suite bit set.
  uint32_t cipherType(int32_t cipher);

  /// @brief The scan list's PHY bits: 1 11b, 2 11g, 4 11n.
  uint32_t phyModes(const uint8_t* rates, const uint8_t* xrates, const uint8_t* htcap);

  /// @brief A scan list entry's security: the SDK's AUTH_MODE and CIPHER_TYPEs.
  struct EntrySecurity {
    uint32_t authMode;
    uint32_t pairwise;
    uint32_t group;
  };

  /// @brief What the beacon's WPA and RSN elements say, the RSN element's ciphers over the WPA one's.
  EntrySecurity entrySecurity(const InputRules::Beacon& beacon);

  /// @brief How much of the ESP vendor element goes into a scan list entry's 27-byte copy.
  constexpr size_t espElementSize = 27U;
  size_t espElementLength(const uint8_t* ie);

  /// @brief Whether the scan list takes one more entry. Beacons cost nothing to make up: past the
  /// first listAlways entries, the list grows only while the heap keeps listHeapReserve bytes free.
  constexpr size_t listAlways = 32U;
  constexpr size_t listHeapReserve = 10240U;
  bool listHasRoom(size_t entries, size_t freeHeap);

  /// @brief The channel table: channelCount entries of channelEntrySize bytes, a 32-bit flag word
  /// first and the IEEE channel number at + 6.
  constexpr uint32_t channelCount = 14U;
  constexpr size_t channelEntrySize = 12U;
  constexpr uint32_t channelValid = 0x001U;
  constexpr uint32_t channelToScan = 0x002U;
  constexpr uint32_t channelPassive = 0x200U;

  /// @brief Scan type bits that choose the channels.
  constexpr uint32_t typeSkipCurrent = 0x00800U;
  constexpr uint32_t typeDesiredOnly = 0x08000U;
  constexpr uint32_t typeActiveOnly = 0x10000U;

  /// @brief Whether the regulatory domain allows an IEEE channel number.
  using ChannelAllowed = bool (*)(uint8_t ieee);

  /// @brief The next channel to scan from index on, which then points past it: valid, to be scanned,
  /// allowed (when allowed is not nullptr), and as the type's bits ask. current and desired are
  /// channel indexes, -1 for none.
  /// @return The channel's index, or -1 when none is left.
  int32_t nextChannel(const uint8_t* table, uint8_t& index, uint32_t type, int32_t current, int32_t desired, ChannelAllowed allowed);

} // namespace Esp8266Net80211::ScanRules
