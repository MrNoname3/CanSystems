#pragma once

// The byte order of a frame's fields, and its addresses.

#include <stdint.h>

namespace Esp8266Net80211 {

  constexpr uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (static_cast<uint32_t>(p[1]) << 8U)); }

  constexpr uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((static_cast<uint32_t>(p[0]) << 8U) | p[1]); }

  constexpr uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) | (static_cast<uint32_t>(p[2]) << 8U) | p[3];
  }

  inline void putLe16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xffU);
    p[1] = static_cast<uint8_t>(value >> 8U);
  }

  constexpr bool isGroup(const uint8_t* address) { return (address[0] & 0x01U) != 0U; }

}  // namespace Esp8266Net80211
