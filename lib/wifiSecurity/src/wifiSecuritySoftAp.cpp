#ifdef ARDUINO_ARCH_ESP8266

#ifndef NONOSDK22x_190703
#error "wifiSecurity reads the internals of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <Arduino.h>
#include <Schedule.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "wifiSecurityEsp8266.hpp"

extern "C" {
#include <osapi.h>
#include <user_interface.h>

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

// libwpa's WPA2-PSK authenticator, which the SDK's access point calls through these names.
// NOLINTBEGIN(bugprone-reserved-identifier)
void* __real_wpa_init(const uint8_t* address, void* config, void* callbacks);
int __real_hostapd_setup_wpa_psk(void* config);
void* __real_wpa_auth_sta_init(void* authenticator, void* node);
int __real_wpa_auth_sta_associated(void* authenticator, void* machine);
void __real_wpa_auth_sta_deinit(void* machine);
int __real_wpa_validate_wpa_ie(void* authenticator, void* machine, const uint8_t* element, size_t length);
void __real_wpa_receive(void* authenticator, void* machine, uint8_t* data, size_t length);
// NOLINTEND(bugprone-reserved-identifier)
}

namespace {

  struct Authenticator {
    void* (*init)(const uint8_t*, void*, void*);
    int (*setupPsk)(void*);
    void* (*stationInit)(void*, void*);
    int (*stationAssociated)(void*, void*);
    void (*stationDeinit)(void*);
    int (*validateElement)(void*, void*, const uint8_t*, size_t);
    void (*receive)(void*, void*, uint8_t*, size_t);
  };

  const Authenticator* authenticator = nullptr;

  // What the SDK reads of libwpa's struct wpa_authenticator: it frees group and wpaElement
  // when the access point stops, takes the RSN element of its beacons from wpaElement, and
  // asks the authenticator about a joining station only when config's first word (wpa) is set.
  constexpr size_t configSize = 76U;
  struct Placeholder {
    void* group;
    uint8_t config[configSize];
    uint8_t* wpaElement;
    size_t wpaElementLength;
    uint8_t address[6];
  };
  static_assert(offsetof(Placeholder, wpaElement) == 80U, "the SDK reads the element at + 80");

  alignas(4) const char refusedFormat[] PROGMEM =
      "wifisecurity: a WPA access point needs enableSoftApAuthenticator(); stopping it\n";

  // The configuration may have turned open by the time this runs, as WiFi.softAP() starts the
  // access point with the previous one before it sets the new one.
  void stopProtectedAccessPoint() {
    softap_config config{};
    if(!wifi_softap_get_config(&config) || (config.authmode == AUTH_OPEN)) { return; }
    wifi_set_opmode_current(wifi_get_opmode() & STATION_MODE);
  }

}  // namespace

namespace WifiSecurity::Esp8266 {

  void enableSoftApAuthenticator() {
    static const Authenticator blob = {
      __real_wpa_init,
      __real_hostapd_setup_wpa_psk,
      __real_wpa_auth_sta_init,
      __real_wpa_auth_sta_associated,
      __real_wpa_auth_sta_deinit,
      __real_wpa_validate_wpa_ie,
      __real_wpa_receive,
    };
    authenticator = &blob;
  }

}  // namespace WifiSecurity::Esp8266

extern "C" {

// NOLINTBEGIN(bugprone-reserved-identifier)

// Without the authenticator an open access point runs as usual, and one with WPA is stopped
// between two loop() runs, since this runs inside the SDK's start of it; until then it admits
// nobody.
void* __wrap_wpa_init(const uint8_t* address, void* config, void* callbacks) {
  if(authenticator != nullptr) { return authenticator->init(address, config, callbacks); }
  Placeholder* const placeholder = static_cast<Placeholder*>(calloc(1U, sizeof(Placeholder)));
  if(placeholder == nullptr) { return nullptr; }
  memcpy(placeholder->config, config, configSize);
  memcpy(placeholder->address, address, sizeof(placeholder->address));
  uint32_t wpa = 0U;
  memcpy(&wpa, config, sizeof(wpa));
  if(wpa != 0U) {
    sdkPrintf(refusedFormat);
    schedule_function(stopProtectedAccessPoint);
  }
  return placeholder;
}

int __wrap_hostapd_setup_wpa_psk(void* config) {
  return (authenticator != nullptr) ? authenticator->setupPsk(config) : 0;
}

void* __wrap_wpa_auth_sta_init(void* auth, void* node) {
  return (authenticator != nullptr) ? authenticator->stationInit(auth, node) : nullptr;
}

int __wrap_wpa_auth_sta_associated(void* auth, void* machine) {
  return (authenticator != nullptr) ? authenticator->stationAssociated(auth, machine) : -1;
}

void __wrap_wpa_auth_sta_deinit(void* machine) {
  if(authenticator != nullptr) { authenticator->stationDeinit(machine); }
}

int __wrap_wpa_validate_wpa_ie(void* auth, void* machine, const uint8_t* element, size_t length) {
  constexpr int notEnabled = 5;                 // WPA_NOT_ENABLED
  return (authenticator != nullptr) ? authenticator->validateElement(auth, machine, element, length) : notEnabled;
}

void __wrap_wpa_receive(void* auth, void* machine, uint8_t* data, size_t length) {
  if(authenticator != nullptr) { authenticator->receive(auth, machine, data, length); }
}

// NOLINTEND(bugprone-reserved-identifier)

}  // extern "C"

#endif
