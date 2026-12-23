#pragma once

#include <stddef.h>
#include <stdint.h>

// The decisions of the SDK's soft AP input (libnet80211 ieee80211_hostap.o) that need no platform:
// the header a received frame carries, the elements a station's request brings and whether the soft
// AP takes it, and which received frames repeat one already taken. wifiSecurityHostap.cpp is the glue.
namespace WifiSecurity::Net80211Hostap {

  /// @brief The length of an 802.11 header by its two frame-control bytes: four addresses when both
  ///        DS bits are set, a QoS control field on a QoS data frame.
  size_t headerSize(uint8_t frameControl0, uint8_t frameControl1);

  /// @brief Whether a station that sent these rates can only do 802.11b: no extended rates, and
  ///        every rate one of 1, 2, 5.5 and 11 Mbit/s. A station without a rates element is not.
  bool is11bClient(const uint8_t* rates, const uint8_t* xrates);

  /// @brief The elements of a station's request the soft AP looks at; nullptr when absent, the last
  ///        one when an element comes more than once.
  struct Elements {
    const uint8_t* ssid = nullptr;
    const uint8_t* rates = nullptr;
    const uint8_t* xrates = nullptr;
    const uint8_t* htcap = nullptr;
    const uint8_t* security = nullptr;              ///< RSN, or the WPA vendor element
    const uint8_t* mesh = nullptr;                  ///< Espressif's mesh vendor element
  };

  /// @brief Called with each Espressif vendor element long enough to carry its header.
  using VendorVisitor = void (*)(const uint8_t* element, void* context);

  /// @brief The Espressif vendor element's header: ID and length, OUI, type, then 3 bytes.
  constexpr size_t vendorHeader = 10U;

  /// @brief Collects the elements of a (re)association request's body past its fixed part.
  /// @return false when an element runs past the frame: the request is dropped.
  bool parseAssociation(const uint8_t* elements, size_t length, Elements& out, VendorVisitor vendor, void* context);

  /// @brief Collects the elements of a probe request.
  /// @return false when an element runs past the frame: the request is dropped.
  bool parseProbe(const uint8_t* elements, size_t length, Elements& out, VendorVisitor vendor, void* context);

  /// @brief Whether a (re)association request's elements are ones the soft AP takes: an SSID of at
  ///        most 32 bytes, at most 15 rates between the two rate elements, and a whole HT
  ///        capabilities element when there is one.
  bool associationAcceptable(const Elements& elements);

  /// @brief Whether a probe request's rates are ones the soft AP answers: at most 15 between the
  ///        two rate elements, and an SSID element of at most 32 bytes.
  bool probeAcceptable(const Elements& elements);

  /// @brief The bytes a station's node keeps of its RSN or WPA element, before its rates.
  constexpr size_t nodeElementSize = 32U;

  /// @brief How much of a station's RSN or WPA element its node keeps: all of it when it fits,
  ///        otherwise none.
  size_t keptElementLength(const uint8_t* security);

  /// @brief Which of a station's 17 sequence records a data or management frame updates: its QoS
  ///        TID, or 16 for every frame without one.
  uint8_t sequenceRecord(const uint8_t* frame);

  /// @brief Whether a retried frame repeats one already taken: its sequence control is not past
  ///        the last one recorded, compared as the SDK does, without wrapping.
  bool repeats(bool retry, uint16_t sequence, uint16_t last);

} // namespace WifiSecurity::Net80211Hostap
