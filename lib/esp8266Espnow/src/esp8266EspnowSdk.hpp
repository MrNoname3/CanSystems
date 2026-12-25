#pragma once

// What this library calls in the rest of the WiFi stack (lib/esp8266Net80211, lib/esp8266Pp and the
// SDK's heap and timers).

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(ARDUINO_ARCH_ESP8266) && !defined(NONOSDK22x_190703)
#error "esp8266Espnow replaces a library of NONOSDK22x_190703 and is not verified with this SDK"
#endif

extern "C" {
#include <ets_sys.h>

// g_ic: + 0x10 / + 0x14 -> the station's and the access point's interface, + 0x1e0 -> simple
// pair's functions, + 0x1f8 "ESP-NOW is running", + 0x214 the operating mode.
extern uint8_t g_ic[];
extern uint8_t ccmp[];                            // the CCMP cipher's operations
extern uint8_t BcnEb_update;                      // set to have the beacon built again

void* pvPortZalloc(size_t size, const char* file, int line);
void vPortFree(void* pointer, const char* file, int line);  // NOLINT(readability-redundant-declaration): some SDK headers have it, the host none
void ets_delay_us(uint32_t microseconds);

using VendorReceive = void (*)(const uint8_t* address, const uint8_t* element, uint8_t length);
using VendorGetKey = uint8_t* (*)(const uint8_t* address);

int register_ieee80211_action_vendor_spec_cb(uint32_t index, VendorReceive callback);
void unregister_ieee80211_action_vendor_spec_cb(uint32_t index);
int register_ieee80211_action_vendor_get_key_cb(uint32_t index, VendorGetKey callback);
void unregister_ieee80211_action_vendor_get_key_cb(uint32_t index);
int ieee80211_send_action_vendor_spec(uint8_t* vif, const uint8_t* da, const uint8_t* data, uint32_t length, uint32_t callbackId, uint32_t keyIndex);
uint8_t* ieee80211_add_ie_vendor_esp_now(uint8_t* frm, const uint8_t* data, uint8_t length);
uint8_t* ieee80211_add_ie_vendor_esp_simple_pair(uint8_t* frm, uint8_t b7, uint8_t b8, uint8_t b9, uint8_t b10, const uint8_t* data, uint8_t length);
int ieee80211_avs_fetch_key_idx();
void ieee80211_avs_clear_key_idx(int index);
int ic_set_key(uint32_t interface, uint32_t algorithm, uint32_t keyIndex, const uint8_t* address, uint32_t entry, const uint8_t* key, uint8_t keyLength);
void ic_remove_key(uint32_t entry);
int wDev_Is_Mac_Key_Exist(const uint8_t* mac, uint32_t keyIndex);
int ppRegisterTxCallback(void (*callback)(void* m), int id);
int ppUnregisterTxCallback(int id);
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
  inline int acknowledged(const void* m) {
    const uint8_t* const control = (m == nullptr) ? nullptr : field<const uint8_t*>(m, 0x24);
    if(control == nullptr) { return -1; }
    return (control[15] == 1U) ? 1 : 0;
  }

}  // namespace Espnow
