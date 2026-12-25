#pragma once

// The fields of the SDK's interface structures (g_ic + 0x10 and + 0x14 point at them) and packets
// that several files of this library use.
#ifdef ARDUINO_ARCH_ESP8266

#include <stddef.h>
#include <stdint.h>

#include "esp8266MainSdk.hpp"
#include "esp8266Net80211Api.hpp"

namespace Esp8266Net80211 {

  using Esp8266Main::field;

  inline uint8_t* stationVif() { return field<uint8_t*>(g_ic, 0x10); }

  inline uint8_t* softApVif() { return field<uint8_t*>(g_ic, 0x14); }

  inline uint8_t*& vifNode(uint8_t* vif) { return field<uint8_t*>(vif, 0x90); }

  inline ETSTimer* connectTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 4); }

  inline ETSTimer* beaconTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 0x18); }

  inline uint16_t& bodyLengthOf(void* m) { return field<uint16_t>(m, 0x16); }

  inline uint8_t*& frameOf(void* m) { return field<uint8_t*>(field<uint8_t*>(m, 4), 4); }

  // The receive length, FCS included, sits in one of two places chosen by bits 14-15.
  inline uint16_t receivedLength(void* m) {
    const uint32_t* const rx = field<uint32_t*>(m, 0x10);
    return static_cast<uint16_t>((((rx[0] >> 14U) & 3U) == 0U) ? ((rx[0] >> 16U) & 0xfffU) : (rx[1] >> 8U));
  }

}  // namespace Esp8266Net80211

#endif
