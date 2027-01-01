#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief The frame parsing of the SDK's ieee80211_input.o on plain buffers: the beacon parser the
/// scan and the join read, the WPA and RSN suites in the SDK's codes, a node's rate set, the
/// length checks of action frames and the rewrite of an 802.11 data header into an Ethernet one.
/// Where the SDK reads past an element or a buffer, these stop at its end.

namespace Esp8266Net80211::InputRules {

  /// @brief What parseBeacon() fills in, in the SDK's layout on the ESP8266.
  struct Beacon {
    const uint8_t* transmitter;                   ///< set only when the frame is too short to parse
    uint8_t channel;                              ///< the DS parameter element's, else the one received on
    uint8_t receivedOn;
    uint16_t capability;
    uint16_t erp;                                 ///< the ERP element's byte | 0x100
    uint16_t interval;
    uint8_t timOffset;                            ///< the TIM element's offset from BeaconContext::timBase
    const uint8_t* elements;
    int32_t elementsLength;
    const uint8_t* tim;
    const uint8_t* timestamp;
    const uint8_t* country;
    const uint8_t* ssid;
    const uint8_t* rates;
    const uint8_t* xrates;
    const uint8_t* unused;
    const uint8_t* wpa;
    const uint8_t* rsn;
    const uint8_t* wme;                           ///< the WMM information or parameter element
    const uint8_t* htcap;
    const uint8_t* htinfo;
    const uint8_t* channelSwitch;
    const uint8_t* wps;
    const uint8_t* espElement;                    ///< the ESP vendor element of type 1
    uint8_t espFlag;                              ///< 1 when the ESP vendor element of type 5 says so
    uint16_t espValue;                            ///< the ESP vendor element of type 3, its bytes 9 and 10
  };

  /// @brief parseBeacon()'s result bits.
  constexpr uint32_t badElementLength = 0x01U;
  constexpr uint32_t ratesInvalid = 0x02U;
  constexpr uint32_t xratesInvalid = 0x04U;
  constexpr uint32_t ssidInvalid = 0x08U;
  constexpr uint32_t offChannel = 0x20U;

  /// @brief Receives an ESP manufacturer element: the frame type, the transmitter, the element's
  /// manufacturer OUI, its data and their length, and the signal strength.
  using ManufacturerCallback = void (*)(int32_t type, const uint8_t* sa, const uint8_t* oui, const uint8_t* data, uint8_t length, int32_t rssi);

  /// @brief What parseBeacon() needs besides the frame.
  struct BeaconContext {
    uint8_t channel;                              ///< the one the frame was received on
    bool preStandardHt;                           ///< take Broadcom's HT elements when no standard one came first
    const uint8_t* timBase;
    ManufacturerCallback manufacturer;            ///< or nullptr
    int32_t frameType;                            ///< what manufacturer gets as its type
    int32_t rssi;                                 ///< what manufacturer gets as the signal strength
  };

  /// @brief Parses a beacon or probe response: wh its 802.11 header, bodyLength the bytes after it.
  /// @return The result bits, or badElementLength alone when the frame or an element runs past the
  /// end; out is then filled only up to there, and only transmitter for a frame too short to parse.
  uint32_t parseBeacon(const uint8_t* wh, uint32_t bodyLength, const BeaconContext& context, Beacon& out);

  /// @brief The SDK's cipher and key-management codes, as the station's security profile keeps
  /// them: profile[0] the protocol (3 WPA or RSN), [1] the key management, [2] the pairwise cipher,
  /// [4] the group cipher.
  constexpr uint8_t cipherNone = 0U;
  constexpr uint8_t cipherTkip = 1U;
  constexpr uint8_t cipherWrap = 2U;
  constexpr uint8_t cipherCcmp = 3U;
  constexpr uint8_t cipherWep = 6U;
  constexpr uint8_t cipherUnknown = 32U;
  constexpr uint8_t protocolWpaRsn = 3U;
  constexpr uint8_t keyManagementWpa8021x = 2U;
  constexpr uint8_t keyManagementWpaPsk = 3U;
  constexpr uint8_t keyManagementRsn8021x = 4U;
  constexpr uint8_t keyManagementRsnPsk = 5U;

  /// @brief Takes a WPA element's (header included) suites into profile. A pairwise cipher
  /// replaces only none or TKIP; the key management is the last 802.1X or PSK suite, others leave
  /// it as it was. @return Whether both suite lists were complete; profile is untouched when the
  /// element is shorter than its group suite or not version 1.
  bool parseWpa(const uint8_t* ie, uint8_t* profile);

  /// @brief As parseWpa(), for an RSN element.
  bool parseRsn(const uint8_t* ie, uint8_t* profile);

  constexpr size_t maxRates = 15U;

  /// @brief Fills a node's rate set, a count and maxRates rates, from a rates element and an
  /// optional extended one, both cut to what the set holds.
  void setupRates(uint8_t* set, const uint8_t* rates, const uint8_t* xrates);

  /// @brief Whether a rates element and an optional extended one offer 802.11b alone: no extended
  ///        rates, and every rate one of 1, 2, 5.5 and 11 Mbit/s. No rates element does not.
  bool only11bRates(const uint8_t* rates, const uint8_t* xrates);

  /// @brief The length of a received frame's 802.11 header: four addresses and QoS counted.
  uint32_t headerLengthOf(const uint8_t* wh);

  /// @brief Whether the data frame wh is of a subtype that carries data. The others (null data and
  /// its CF and QoS kinds) have no body to look at, whatever follows their header.
  bool carriesData(const uint8_t* wh);

  /// @brief The body length of a received data or management frame of received bytes, FCS included.
  /// @return false when the frame is shorter than its header and FCS.
  bool bodyLengthOf(const uint8_t* wh, uint32_t received, uint16_t& length);

  /// @brief Which of a sender's 17 sequence records a data or management frame updates: its QoS
  /// TID, or 16 for any other frame.
  uint32_t sequenceRecord(const uint8_t* wh);

  /// @brief Whether an action frame is to be dropped: from another than bss (if there is one), or
  /// too short for its category and action, or for a block-ack or HT action's fixed fields.
  /// @param wh the 802.11 header, the body after it (and after a CCMP header if protected)
  /// @param length the body's length, a CCMP header counted
  bool dropAction(const uint8_t* wh, uint32_t length, const uint8_t* bss);

  /// @brief The last vendor action frame of each of the senders heard most recently, by the nonce in
  /// it: a sender that misses the acknowledgment sends the same frame again, and the frames of other
  /// senders may come in between.
  class VendorRepeats final {
  public:
    static constexpr size_t senders = 8U;

    /// @brief Whether the frame with the header wh repeats the last one remembered of its sender.
    [[nodiscard]] bool isRepeat(const uint8_t* wh, const uint8_t* nonce) const;

    /// @brief Remembers a frame that was taken, in place of its sender's last one, or of the sender
    /// not heard for the longest when there are more than `senders`.
    void remember(const uint8_t* wh, const uint8_t* nonce);

  private:
    struct Entry {
      uint8_t sender[6];
      uint8_t nonce[4];
    };
    Entry entries[senders] = {};                  // the sender heard last comes first
  };

  /// @brief Whether a data frame carries one whole MSDU, which is all decap() can take: not a
  /// fragment, not an A-MSDU, and with room for an LLC header.
  /// @param length the frame's as received, header and FCS included.
  /// @param bodyLength what is left of the body once the cipher's fields are off.
  bool holdsWholeFrame(const uint8_t* wh, uint32_t length, uint32_t headerLength, uint16_t bodyLength);

  /// @brief Rewrites an 802.11 data frame into an Ethernet one in front of its body: wh its header
  /// (it may overlap where the Ethernet header goes), payload the body, at least 8 bytes long, and
  /// bodyLength its length. An RFC 1042 header gives way to the Ethernet type, except for AppleTalk
  /// ARP and IPX; any other body is kept as 802.3, its length in the type field.
  /// @return Where the Ethernet frame starts; bodyLength then counts the Ethernet header too.
  uint8_t* decap(const uint8_t* wh, uint8_t* payload, uint16_t& bodyLength);

}  // namespace Esp8266Net80211::InputRules
