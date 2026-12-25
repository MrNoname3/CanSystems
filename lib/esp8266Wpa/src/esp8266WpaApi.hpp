#pragma once

// What esp8266Wpa's files offer each other and the rest of the WiFi stack: each file's shared
// variables and functions, under the SDK's names.

#include <stddef.h>
#include <stdint.h>

namespace Esp8266Wpa {

  // Derives the key an attempt to join this access point needs, unless it is at hand. To be
  // called before the attempt's first frame, as it blocks for longer than a queued frame lives.
  void prepareJoin(const uint8_t bssid[6]);

}  // namespace Esp8266Wpa

extern "C" {
#include <ets_sys.h>

// esp8266Wpa.cpp
uint32_t sta_input(uint8_t* vifArg, void* m, int rssi, int nf);
int ieee80211_send_mgmt(uint8_t* vifArg, int subtype, uint32_t argument);
void* ieee80211_getmgtframe(uint8_t** body, int headroom, int length);
uint32_t hostap_input(uint8_t* vifArg, void* m, int rssi, int nf);
int ppTxPkt(void* m);
int ppInstallKey(int algorithm, const uint8_t* address, int keyIndex, int setTx, const uint8_t* sequence, int sequenceLength, const uint8_t* key, int keyLength, int entry);
void eagle_auth_done();
void wpa_attach(uint8_t* ic);
void wpa_config_profile(void* config);
void wpa_config_bss(uint8_t* ic, const uint8_t* bssid);
int wpa_sm_rx_eapol(const uint8_t* source, uint8_t* frame, size_t length);

// esp8266WpaParse.cpp
char* wpa_config_parse_string(const char* text, size_t* length);
int hexstr2bin(const char* hex, uint8_t* out, size_t length);

// esp8266WpaSoftAp.cpp
extern ETSTimer resend_eapol;
void* wpa_init(const uint8_t* address, const void* config, void* callbacks);
int hostapd_setup_wpa_psk(const void* config);
void* wpa_auth_sta_init(void* authenticator, uint8_t* node);
int wpa_validate_wpa_ie(void* authenticator, void* machine, const uint8_t* element, size_t length);
int wpa_auth_sta_associated(void* authenticator, void* machine);
void wpa_auth_sta_deinit(void* machine);
void wpa_receive(void* authenticator, void* machine, uint8_t* data, size_t length);
}
