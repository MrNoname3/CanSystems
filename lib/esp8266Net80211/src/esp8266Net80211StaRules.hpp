#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp8266Net80211InputRules.hpp"

/// @brief The frame parsing of the SDK's ieee80211_sta.o on plain buffers: an association
/// response's elements, a WMM parameter element, the shared-key challenge, a channel switch, a
/// received frame's header length and TID, and the station status the SDK reports. Where the SDK
/// reads past an element, these stop at its end.

namespace Esp8266Net80211::StaRules {

  /// @brief Whether a station that has chosen the BSS bssid takes the frame wh (24 bytes at least)
  /// by its transmitter. Action frames come from any station; beacons and probe responses do while
  /// scanning. Everything else is the access point's to send.
  bool takesSender(const uint8_t* wh, const uint8_t* bssid, bool scanning);

  /// @brief Whether a station takes data frames: associated by the SDK's state machine, and with the
  /// node's association ID set. Joining again while connected leaves the state, not the ID.
  bool takesData(int32_t state, uint16_t associationId);

  /// @brief What an association response carries besides its fixed fields; of each, the last.
  struct AssocElements {
    const uint8_t* rates;
    const uint8_t* xrates;
    const uint8_t* htcap;                         ///< long enough for its fields, else nullptr
    const uint8_t* htinfo;                        ///< long enough for its fields, else nullptr
    const uint8_t* wme;                           ///< a vendor element of the WMM OUI and type
  };

  /// @brief Finds the elements of the association response wh, its frame ending at end. An ESP
  /// manufacturer element goes to context.manufacturer, with the transmitter; Broadcom's HT
  /// elements count as context says, when no standard one came first.
  /// @return false when an element runs past end.
  bool parseAssocElements(const uint8_t* wh, const uint8_t* end, const InputRules::BeaconContext& context, AssocElements& out);

  /// @brief Whether there are rates, and they fit a node's rate set with the extended ones.
  bool ratesFit(const uint8_t* rates, const uint8_t* xrates);

  /// @brief Where a node keeps its WMM state: at + 0x55 the parameter set count, then per access
  /// category ACM, AIFSN, ECWmin, ECWmax and the TXOP limit's low byte, 6 bytes apart; at + 0xc the
  /// U-APSD bit.
  constexpr size_t wmeCountOffset = 0x55U;
  constexpr size_t wmeUapsdOffset = 0x0cU;

  /// @brief Takes a WMM parameter element (header included) into node.
  /// @return -1 when it is too short, 0 when its parameter set count is the one node has, else 1.
  int32_t parseWmeParams(uint8_t* node, const uint8_t* ie);

  /// @brief Finds the challenge text element at frm, the first after an authentication frame's
  /// fixed fields. @return false when that element runs past end; challenge is nullptr when there
  /// is no element or it is another one.
  bool findChallenge(const uint8_t* frm, const uint8_t* end, const uint8_t*& challenge);

  /// @brief Reads a channel switch announcement element (header included).
  /// @return false when it is too short to carry the new channel and the count, or names a
  ///         channel outside 1..14 or outside first..last, the channels the country allows.
  bool parseChannelSwitch(const uint8_t* ie, uint8_t first, uint8_t last, uint8_t& channel, uint8_t& count);

  /// @brief The SDK's station status, three bytes: the last value set, a run count, and the status
  /// reported (1 while none has settled). A value settles on the third count of its run, 2 (a
  /// wrong password) on the first; another value restarts the run, uncounted unless the one before
  /// was 1, and a settled status another value meets goes back to 1.
  void setStatus(uint8_t* status, uint8_t value);

}  // namespace Esp8266Net80211::StaRules
