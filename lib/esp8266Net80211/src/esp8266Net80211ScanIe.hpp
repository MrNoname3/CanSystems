#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief What the SDK's scan reads from libwpa: a BSS's RSN or WPA element as hostapd's
/// wpa_parse_wpa_ie() fills it in, with the SDK's own cipher and key management bits, and the
/// text form of a WEP key. These keep the SDK's results bit for bit, SAE and PSK-SHA256 included,
/// which it does not know and reports as no key management.

namespace Esp8266Net80211::ScanIe {

  constexpr int32_t protoWpa = 1;
  constexpr int32_t protoRsn = 2;

  constexpr int32_t cipherNone = 0x01;
  constexpr int32_t cipherTkip = 0x02;
  constexpr int32_t cipherCcmp = 0x08;
  constexpr int32_t cipherWep40 = 0x80;
  constexpr int32_t cipherWep104 = 0x100;

  constexpr int32_t keyMgmtIeee8021x = 0x01;
  constexpr int32_t keyMgmtPsk = 0x02;
  constexpr int32_t keyMgmtWpaNone = 0x10;

  /// @brief The SDK's struct wpa_ie_data: eight 32-bit fields on the ESP8266.
  struct Data {
    int32_t proto;
    int32_t pairwise;
    int32_t group;
    int32_t keyMgmt;
    int32_t capabilities;
    int32_t pmkidCount;
    const uint8_t* pmkid;
    int32_t mgmtGroup;                            ///< left 0, as the SDK's parser does
  };

  /// @brief Parses an RSN element (ID 48), or else a WPA one (vendor-specific, 00-50-F2 type 1).
  /// @return 0, or hostapd's negative code: -1 too short, -2 not this element or version, -3 a
  /// cut group suite, -4 / -5 bad pairwise suites, -6 / -7 bad AKM suites, -9 cut PMKIDs.
  int32_t parse(const uint8_t* element, size_t length, Data& out);

  /// @return The byte two hexadecimal digits spell, or -1.
  int32_t hexByte(const char* hex);

  /// @return Whether `2 * length` hexadecimal digits went into `out`.
  bool hexToBytes(const char* hex, uint8_t* out, size_t length);

  /// @brief A WEP key in the SDK's text forms: 5 or 13 characters, quoted or not, or 10 or 26
  /// hexadecimal digits.
  /// @return The key, NUL-terminated, from malloc(), with its length in `length`; nullptr for any
  /// other text.
  uint8_t* wepKey(const char* text, size_t* length);

} // namespace Esp8266Net80211::ScanIe
