// The SDK's libespnow espnow.o, in source: the API of the SDK's espnow.h.

#include "esp8266Espnow.hpp"
#include "esp8266EspnowPeers.hpp"
#include "esp8266EspnowSdk.hpp"

#ifdef ARDUINO_ARCH_ESP8266
extern "C" {
#include <c_types.h>
#include <espnow.h>
}
#endif

namespace {

  namespace Peers = Espnow::Peers;

  constexpr int32_t errorNotRunning = -1;
  constexpr int32_t errorRunning = -4;
  constexpr int32_t version = 0x103;
  constexpr uint32_t vendorSlot = 0U;             // ESP-NOW's, of the vendor action frames

  uint8_t& running() { return g_ic[0x1f8]; }

}  // namespace

void Espnow::requireProtection(bool required) { ieee80211_action_vendor_require_protection(vendorSlot, required); }

extern "C" {

int32_t esp_now_init() {
  if(running() == 1U) { return errorRunning; }
  const int32_t result = Peers::init();
  if(result == 0) { running() = 1U; }
  return result;
}

int32_t esp_now_deinit() {
  if(running() == 0U) { return errorNotRunning; }
  running() = 0U;
  Peers::deinit();
  return 0;
}

int32_t esp_now_register_recv_cb(Peers::ReceiveCallback callback) { return (running() == 0U) ? errorNotRunning : Peers::setReceiveCallback(callback); }

int32_t esp_now_unregister_recv_cb() {
  if(running() == 0U) { return errorNotRunning; }
  Peers::clearReceiveCallback();
  return 0;
}

int32_t esp_now_register_send_cb(Peers::SendCallback callback) { return (running() == 0U) ? errorNotRunning : Peers::setSendCallback(callback); }

int32_t esp_now_unregister_send_cb() {
  if(running() == 0U) { return errorNotRunning; }
  Peers::clearSendCallback();
  return 0;
}

// Without an address the data goes to every peer; the result is the last one's.
int32_t esp_now_send(uint8_t* mac, uint8_t* data, int32_t length) {
  if(running() == 0U) { return errorNotRunning; }
  if(mac != nullptr) { return Peers::send(mac, data, length); }
  int32_t result = Peers::errorUnknownPeer;
  for(const uint8_t* peer = Peers::fetch(true); peer != nullptr; peer = Peers::fetch(false)) { result = Peers::send(peer, data, length); }
  return result;
}

int32_t esp_now_add_peer(uint8_t* mac, uint8_t role, uint8_t channel, uint8_t* key, uint8_t length) { return (running() == 0U) ? errorNotRunning : Peers::add(mac, role, channel, key, length); }

int32_t esp_now_del_peer(uint8_t* mac) { return (running() == 0U) ? errorNotRunning : Peers::remove(mac); }

int32_t esp_now_set_self_role(uint8_t role) { return (running() == 0U) ? errorNotRunning : Peers::setSelfRole(role); }

int32_t esp_now_get_self_role() { return (running() == 0U) ? errorNotRunning : Peers::selfRole(); }

int32_t esp_now_set_peer_role(uint8_t* mac, uint8_t role) { return (running() == 0U) ? errorNotRunning : Peers::setRole(mac, role); }

int32_t esp_now_get_peer_role(uint8_t* mac) { return (running() == 0U) ? errorNotRunning : Peers::getRole(mac); }

int32_t esp_now_set_peer_channel(uint8_t* mac, uint8_t channel) { return (running() == 0U) ? errorNotRunning : Peers::setChannel(mac, channel); }

int32_t esp_now_get_peer_channel(uint8_t* mac) { return (running() == 0U) ? errorNotRunning : Peers::getChannel(mac); }

int32_t esp_now_set_peer_key(uint8_t* mac, uint8_t* key, uint8_t length) { return (running() == 0U) ? errorNotRunning : Peers::setKey(mac, key, length); }

int32_t esp_now_get_peer_key(uint8_t* mac, uint8_t* key, uint8_t* length) { return (running() == 0U) ? errorNotRunning : Peers::getKey(mac, key, length); }

uint8_t* esp_now_fetch_peer(bool restart) { return (running() == 0U) ? nullptr : Peers::fetch(restart); }

int32_t esp_now_is_peer_exist(uint8_t* mac) {
  if(running() == 0U) { return errorNotRunning; }
  return Peers::exists(mac) ? 1 : 0;
}

int32_t esp_now_get_cnt_info(uint8_t* all, uint8_t* encrypted) { return (running() == 0U) ? errorNotRunning : Peers::count(all, encrypted); }

int32_t esp_now_set_kok(uint8_t* key, uint8_t length) { return (running() == 0U) ? errorNotRunning : Peers::setMasterKey(key, length); }

int32_t esp_now_encrypt_key(const uint8_t* key, const uint8_t* plain, uint8_t* out) {
  if(running() == 0U) { return errorNotRunning; }
  Peers::encryptKey(key, plain, out);
  return 0;
}

int32_t esp_now_get_version() { return version; }

}  // extern "C"
