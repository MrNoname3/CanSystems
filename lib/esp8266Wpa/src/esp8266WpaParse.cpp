#ifdef ARDUINO_ARCH_ESP8266

#ifndef NONOSDK22x_190703
#error "esp8266Wpa reads the internals of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stddef.h>
#include <stdint.h>

#include "esp8266PhyApi.hpp"
#include "esp8266WpaApi.hpp"
#include "esp8266Net80211ScanIe.hpp"

namespace ScanIe = Esp8266Net80211::ScanIe;

static_assert(sizeof(ScanIe::Data) == 32U, "the SDK's struct wpa_ie_data");
static_assert(offsetof(ScanIe::Data, pmkid) == 24U, "the SDK's struct wpa_ie_data");

// The rest of libwpa's functions that the SDK calls from outside it: the scan's element and WEP
// key parsers, the soft access point's default configuration, and lwIP's random sources. With
// these here too, the firmware links without libwpa (scripts/esp8266_drop_libwpa.py).
extern "C" {

int32_t wpa_parse_wpa_ie(const uint8_t* element, size_t length, ScanIe::Data* data) { return ScanIe::parse(element, length, *data); }

char* wpa_config_parse_string(const char* text, size_t* length) { return reinterpret_cast<char*>(ScanIe::wepKey(text, length)); }

int32_t hexstr2bin(const char* hex, uint8_t* out, size_t length) { return ScanIe::hexToBytes(hex, out, length) ? 0 : -1; }

uint32_t r_rand() { return phy_get_rand(); }

uint32_t os_random() { return phy_get_rand(); }

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
