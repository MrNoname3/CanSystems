#ifdef ARDUINO_ARCH_ESP8266

#ifndef NONOSDK22x_190703
#error "wifiSecurity reads the internals of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <Arduino.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include "wifiSecurityApCipher.hpp"
#include "wifiSecurityAuthenticator.hpp"
#include "wifiSecurityEsp8266.hpp"
#include "wifiSecurityRandom.hpp"
#include "wifiSecuritySoftApHooks.hpp"

extern "C" {
#include <osapi.h>
#include <user_interface.h>

// The access point's side of the closed stack (NONOSDK22x_190703):
//  - g_ic + 0x14 -> the access point interface, whose first word is its netif; + 72 the address a
//    management frame goes to, + 144 the node it is sent as, + 152 the node table (0: broadcast);
//  - g_ic + 0x1de, while set the SDK sends no deauthentication; g_ic + 0x344 the station limit;
//  - g_ic + 0x321 the PMK the SDK derived from the access point's password;
//  - g_ic + 0x188 + 4 * entry -> the key entries, as for the station (wifiSecurityEsp8266.cpp):
//    the SDK writes the CCMP header from them, ApCipher encrypts;
//  - a station node: + 0 its MAC, + 8 bit 0 "authorized", + 24 is 1 while only EAPOL may pass,
//    + 232 its pairwise key slot; the broadcast node: + 233 the group key slot.
extern uint8_t g_ic[];
extern uint8_t sdkCipherCcmp[] asm("ccmp");
void* cnx_node_search(const uint8_t* address);
void ieee80211_send_mgmt(void* interface, int subtype, int argument);
void cnx_node_leave(void* interface, void* node);
void* sdkPbufAlloc(int layer, uint16_t length, int type) asm("pbuf_alloc");
int ieee80211_output_pbuf(void* netif, void* p);
int sdkPrintf(const char* format, ...) asm("os_printf_plus");

// libwpa's access point functions, which the SDK's access point calls; defined below.
void* wpa_init(const uint8_t* address, const void* config, void* callbacks);
int hostapd_setup_wpa_psk(const void* config);
void* wpa_auth_sta_init(void* authenticator, uint8_t* node);
int wpa_auth_sta_associated(void* authenticator, void* machine);
void wpa_auth_sta_deinit(void* machine);
int wpa_validate_wpa_ie(void* authenticator, void* machine, const uint8_t* element, size_t length);
void wpa_receive(void* authenticator, void* machine, uint8_t* data, size_t length);
extern ETSTimer resend_eapol;
}

namespace {

  using WifiSecurity::ApCipher;
  using WifiSecurity::Authenticator;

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

  constexpr size_t keyEntrySize = 160U;
  constexpr size_t keyEntryCipher = 0x98U;
  constexpr size_t keyEntryPacketNumber = 0x90U;
  constexpr uint32_t wpaRsn = 2U;                 // config wpa bit: RSN (WPA2)
  constexpr int invalidElement = 1;               // WPA_INVALID_IE
  constexpr uint16_t reasonInvalidElement = 13U;
  constexpr uint32_t tickMs = 250U;
  constexpr size_t maxDeauthPending = 4U;
  const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

  alignas(4) const char refusedFormat[] PROGMEM = "wifisecurity: a WPA2 access point needs enableSoftApAuthenticator(); this one admits no station\n";
  alignas(4) const char sentAwayFormat[] PROGMEM = "wifisecurity: station %02x:%02x:%02x:%02x:%02x:%02x sent away, reason %u\n";

  // The access point being served; replaced when the next one starts.
  struct Server {
    explicit Server(const Authenticator::Callbacks& callbacks) :
      authenticator(callbacks) {}
    Authenticator authenticator;
    ApCipher cipher;
    uint8_t address[6] = { 0U };
    struct Deauth {
      uint8_t address[6];
      uint16_t reason;
    };
    Deauth deauthPending[maxDeauthPending] = {};
    size_t deauthCount = 0U;
  };
  Server* server = nullptr;

  uint8_t* nodeOf(const Authenticator::Station& station) {
    return static_cast<uint8_t*>(station.handle());
  }

  uint8_t** keyEntry(size_t entry) {
    return reinterpret_cast<uint8_t**>(g_ic + 0x188 + 4U * entry);
  }

  // The key entry the SDK keeps for each key, filled as libwpa's wpa_auth_set_key() does. The
  // hardware gets no key: one there turns on the access point's hardware CCMP, which then also
  // stops the station's software-protected frames from leaving.
  bool storeKeyEntry(size_t entry, int hardwareIndex) {
    uint8_t** const slot = keyEntry(entry);
    free(*slot);
    *slot = static_cast<uint8_t*>(calloc(1U, keyEntrySize));
    if(*slot == nullptr) { return false; }
    *reinterpret_cast<uint8_t**>(*slot + keyEntryCipher) = sdkCipherCcmp;
    *reinterpret_cast<uint16_t*>(*slot) = static_cast<uint16_t>(hardwareIndex);
    return true;
  }

  // What the SDK's wifi_softap_deauth() does, with the reason given rather than always 2.
  void sendAway(const uint8_t* address, uint16_t reason) {
    constexpr int subtypeDeauthentication = 0xc0;
    uint8_t* const vif = *reinterpret_cast<uint8_t**>(g_ic + 0x14);
    if(vif == nullptr || wifi_get_opmode() < SOFTAP_MODE || g_ic[0x1de] != 0U) { return; }
    void** const sender = reinterpret_cast<void**>(vif + 144);
    void** const nodes = reinterpret_cast<void**>(vif + 152);
    void* const saved = *sender;
    *sender = nodes[0];
    memcpy(vif + 72, address, 6U);
    ieee80211_send_mgmt(vif, subtypeDeauthentication, reason);
    *sender = saved;
    const size_t last = static_cast<size_t>(g_ic[0x344]) + 1U;
    for(size_t i = 1U; i <= last; i++) {
      if(nodes[i] != nullptr && memcmp(nodes[i], address, 6U) == 0) { cnx_node_leave(vif, nodes[i]); }
    }
  }

  void armTick(uint32_t ms) {
    ets_timer_disarm(&resend_eapol);
    ets_timer_arm_new(&resend_eapol, static_cast<int>(ms), 0, 1);
  }

  // Runs from the SDK's timer task, so a station is never sent away from inside the receive
  // path that found it failing.
  void tick(void* /*unused*/) {
    if(server == nullptr) { return; }
    while(server->deauthCount > 0U) {
      server->deauthCount--;
      const Server::Deauth& d = server->deauthPending[server->deauthCount];
      sendAway(d.address, d.reason);
    }
    if(server->authenticator.tick(millis())) { armTick(tickMs); }
  }

  // --- Authenticator callbacks ---------------------------------------------------------

  bool sendEapol(void* /*context*/, const Authenticator::Station& station, const uint8_t* frame, size_t length) {
    constexpr size_t ethernetHeader = 14U;
    constexpr uint16_t pbufLength = 0x100U;
    uint8_t* const vif = *reinterpret_cast<uint8_t**>(g_ic + 0x14);
    if((vif == nullptr) || (length + ethernetHeader > pbufLength)) { return false; }
    uint8_t* const p = static_cast<uint8_t*>(sdkPbufAlloc(3, pbufLength, 0));
    if(p == nullptr) { return false; }
    uint8_t* const payload = *reinterpret_cast<uint8_t**>(p + 4);
    memcpy(payload, station.address(), 6);
    memcpy(payload + 6, server->address, 6);
    payload[12] = 0x88U;
    payload[13] = 0x8eU;
    memcpy(payload + ethernetHeader, frame, length);
    *reinterpret_cast<uint16_t*>(p + 10) = static_cast<uint16_t>(length + ethernetHeader);
    ieee80211_output_pbuf(*reinterpret_cast<void**>(vif), p);
    return true;
  }

  bool installPairwise(void* /*context*/, const Authenticator::Station& station, const uint8_t tk[16]) {
    const size_t entry = static_cast<size_t>(nodeOf(station)[232]) + 1U;
    return server->cipher.setPairwise(station.address(), tk) && storeKeyEntry(entry, static_cast<int>(entry) + 1);
  }

  bool installGroup(void* /*context*/, uint8_t keyId, const uint8_t gtk[Authenticator::gtkLength]) {
    uint8_t* const node = static_cast<uint8_t*>(cnx_node_search(broadcast));
    if(node == nullptr) { return false; }
    const size_t entry = static_cast<size_t>(keyId) + 2U;
    node[233] = static_cast<uint8_t>(keyId + 1U);
    return server->cipher.setGroup(keyId, gtk) && storeKeyEntry(entry, static_cast<int>(entry) + 1);
  }

  void groupSequence(void* /*context*/, uint8_t rsc[6]) {
    const uint8_t* const slot = *keyEntry(static_cast<size_t>(Authenticator::groupKeyId) + 2U);
    if(slot != nullptr) { memcpy(rsc, slot + keyEntryPacketNumber, 6U); }
  }

  void authorize(void* /*context*/, const Authenticator::Station& station) {
    uint8_t* const node = nodeOf(station);
    node[24] = 0U;
    node[8] = static_cast<uint8_t>(node[8] | 0x01U);
  }

  void deauthenticate(void* /*context*/, const Authenticator::Station& station, uint16_t reason) {
    const uint8_t* const a = station.address();
    sdkPrintf(sentAwayFormat, a[0], a[1], a[2], a[3], a[4], a[5], reason);
    if(server->deauthCount < maxDeauthPending) {
      memcpy(server->deauthPending[server->deauthCount].address, a, 6U);
      server->deauthPending[server->deauthCount].reason = reason;
      server->deauthCount++;
    }
    armTick(0U);
  }

  // A station is limited to EAPOL until the handshake authorizes it, whatever the SDK left there.
  void closePort(uint8_t* node) {
    node[24] = 1U;
    node[8] = static_cast<uint8_t>(node[8] & ~0x01U);
  }

  // --- The SDK's entry points, linked only through enableSoftApAuthenticator() --------

  struct EntryPoints {
    bool (*start)(Placeholder& placeholder);
    void* (*stationInit)(uint8_t* node);
    int (*validate)(void* machine, const uint8_t* element, size_t length);
    void (*associated)(void* machine);
    void (*stationDeinit)(void* machine);
    void (*receive)(void* machine, uint8_t* data, size_t length);
  };
  const EntryPoints* entryPoints = nullptr;

  bool startServing(Placeholder& placeholder) {
    delete server;
    server = nullptr;
    uint32_t wpa = 0U;
    memcpy(&wpa, placeholder.config, sizeof(wpa));
    if((wpa & wpaRsn) == 0U) { return false; }  // WPA (TKIP) alone is not offered
    Authenticator::Callbacks callbacks;
    callbacks.send = sendEapol;
    callbacks.installPairwise = installPairwise;
    callbacks.installGroup = installGroup;
    callbacks.groupSequence = groupSequence;
    callbacks.authorize = authorize;
    callbacks.deauthenticate = deauthenticate;
    callbacks.random = WifiSecurity::Esp8266::randomBytes;
    server = new(std::nothrow) Server(callbacks);
    if(server == nullptr) { return false; }
    memcpy(server->address, placeholder.address, sizeof(server->address));
    Authenticator& a = server->authenticator;
    if(a.begin(placeholder.address, g_ic + 0x321)) { placeholder.wpaElement = static_cast<uint8_t*>(malloc(a.rsnElementLength())); }
    if(placeholder.wpaElement == nullptr) {
      delete server;
      server = nullptr;
      return false;
    }
    memcpy(placeholder.wpaElement, a.rsnElement(), a.rsnElementLength());
    placeholder.wpaElementLength = a.rsnElementLength();
    ets_timer_disarm(&resend_eapol);
    ets_timer_setfn(&resend_eapol, tick, nullptr);
    return true;
  }

  void* stationInit(uint8_t* node) {
    if(server == nullptr) { return nullptr; }
    return new(std::nothrow) Authenticator::Station(node, node);
  }

  int validate(void* machine, const uint8_t* element, size_t length) {
    Authenticator::Station* const station = static_cast<Authenticator::Station*>(machine);
    if((server == nullptr) || (station == nullptr)) { return invalidElement; }
    if(server->authenticator.admit(*station, element, length)) { return 0; }
    deauthenticate(nullptr, *station, reasonInvalidElement);
    return invalidElement;
  }

  void associated(void* machine) {
    Authenticator::Station* const station = static_cast<Authenticator::Station*>(machine);
    if((server == nullptr) || (station == nullptr)) { return; }
    if(server->authenticator.start(*station, millis())) { armTick(tickMs); }
  }

  void stationDeinit(void* machine) {
    Authenticator::Station* const station = static_cast<Authenticator::Station*>(machine);
    if(station == nullptr) { return; }
    if(server != nullptr) {
      server->authenticator.remove(*station);
      server->cipher.removeStation(station->address());
    }
    delete station;
  }

  void receive(void* machine, uint8_t* data, size_t length) {
    Authenticator::Station* const station = static_cast<Authenticator::Station*>(machine);
    if((server == nullptr) || (station == nullptr)) { return; }
    (void)server->authenticator.receive(*station, data, length, millis());
  }

  // --- The frame path's CCMP ------------------------------------------------------------

  bool cipherReceive(uint8_t* frame, size_t length) { return (server != nullptr) && server->cipher.receive(frame, length); }

  bool cipherAdmitsPlain(const uint8_t* frame, size_t length) { return (server == nullptr) || server->cipher.admitsPlain(frame, length); }

  size_t cipherTransmit(uint8_t* frame, size_t length) { return (server != nullptr) ? server->cipher.transmit(frame, length) : 0U; }

}  // namespace

namespace WifiSecurity::Esp8266 {

  void enableSoftApAuthenticator() {
    static const EntryPoints own = { startServing, stationInit, validate, associated, stationDeinit, receive };
    static const SoftApCipherHooks hooks = { cipherReceive, cipherAdmitsPlain, cipherTransmit };
    entryPoints = &own;
    setSoftApCipherHooks(&hooks);
  }

}  // namespace WifiSecurity::Esp8266

extern "C" {

// Without enableSoftApAuthenticator() an open access point runs as usual, and one with a
// password advertises no RSN element and admits nobody.
void* wpa_init(const uint8_t* address, const void* config, void* /*callbacks*/) {
  Placeholder* const placeholder = static_cast<Placeholder*>(calloc(1U, sizeof(Placeholder)));
  if(placeholder == nullptr) { return nullptr; }
  memcpy(placeholder->config, config, configSize);
  memcpy(placeholder->address, address, sizeof(placeholder->address));
  uint32_t wpa = 0U;
  memcpy(&wpa, config, sizeof(wpa));
  if((wpa != 0U) && ((entryPoints == nullptr) || !entryPoints->start(*placeholder))) { sdkPrintf(refusedFormat); }
  return placeholder;
}

// The SDK derived the PMK when the access point was configured (g_ic + 0x321).
int hostapd_setup_wpa_psk(const void* /*config*/) {
  return 0;
}

void* wpa_auth_sta_init(void* /*authenticator*/, uint8_t* node) {
  closePort(node);
  return (entryPoints != nullptr) ? entryPoints->stationInit(node) : nullptr;
}

int wpa_validate_wpa_ie(void* /*authenticator*/, void* machine, const uint8_t* element, size_t length) {
  return (entryPoints != nullptr) ? entryPoints->validate(machine, element, length) : invalidElement;
}

int wpa_auth_sta_associated(void* /*authenticator*/, void* machine) {
  if(entryPoints != nullptr) { entryPoints->associated(machine); }
  return 0;
}

void wpa_auth_sta_deinit(void* machine) {
  if(entryPoints != nullptr) { entryPoints->stationDeinit(machine); }
}

void wpa_receive(void* /*authenticator*/, void* machine, uint8_t* data, size_t length) {
  if(entryPoints != nullptr) { entryPoints->receive(machine, data, length); }
}

// The SDK disarms this timer when the access point stops; here it paces the handshakes.
ETSTimer resend_eapol;

}  // extern "C"

#endif
