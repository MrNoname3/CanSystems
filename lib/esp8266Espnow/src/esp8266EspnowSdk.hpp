#pragma once

// What this library calls in the rest of the WiFi stack (lib/esp8266Net80211, lib/esp8266Pp and the
// SDK's heap and timers).

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp8266Net80211Api.hpp"
#include "esp8266PpApi.hpp"

#if defined(ARDUINO_ARCH_ESP8266) && !defined(NONOSDK22x_190703)
#error "esp8266Espnow replaces a library of NONOSDK22x_190703 and is not verified with this SDK"
#endif

extern "C" {
#include <ets_sys.h>

// g_ic: + 0x10 / + 0x14 -> the station's and the access point's interface, + 0x1e0 -> simple
// pair's functions, + 0x1f8 "ESP-NOW is running", + 0x214 the operating mode.
extern uint8_t ccmp[];                            // the CCMP cipher's operations

void* pvPortZalloc(size_t size, const char* file, int32_t line);
void vPortFree(void* pointer, const char* file, int32_t line);  // NOLINT(readability-redundant-declaration): some SDK headers have it, the host none
void ets_delay_us(uint32_t microseconds);
uint32_t phy_get_rand();
}

namespace Espnow {

  constexpr uint8_t stationInterface = 0U;
  constexpr uint8_t accessPointInterface = 1U;

  template<typename T>
  T field(const void* base, size_t offset) {
    T value;
    memcpy(static_cast<void*>(&value), static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return value;
  }

  template<typename T>
  void setField(void* base, size_t offset, T value) {
    memcpy(static_cast<uint8_t*>(base) + offset, static_cast<const void*>(&value), sizeof(T));
  }

  /// @brief The operating mode, 1 station, 2 access point, 3 both; 0 is off.
  inline uint8_t operatingMode() {
    const uint8_t mode = g_ic[0x214];
    return (mode >= 4U) ? 2U : mode;
  }

  /// @brief The interface structure of stationInterface or accessPointInterface.
  inline uint8_t* interfaceOf(uint8_t interface) { return field<uint8_t*>(g_ic, (interface == accessPointInterface) ? 0x14U : 0x10U); }

  /// @brief Whether a packet the transmit callback got was acknowledged; -1 without control words.
  inline int32_t acknowledged(const void* m) {
    const uint8_t* const control = (m == nullptr) ? nullptr : field<const uint8_t*>(m, 0x24);
    if(control == nullptr) { return -1; }
    return (control[15] == 1U) ? 1 : 0;
  }

}  // namespace Espnow
