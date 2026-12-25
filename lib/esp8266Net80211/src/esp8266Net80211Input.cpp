#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_input.o, in source: every global it defines is defined here, so
// the linker never pulls that member in, and one left out fails the link as a duplicate. The
// parsing is esp8266Net80211InputRules's; this binds it to the SDK's packets and state.
// Offsets and signatures are those of NONOSDK22x_190703 (esp8266Net80211Output.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Input replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stdint.h>

#include "esp8266Net80211InputRules.hpp"

namespace Input = Esp8266Net80211::InputRules;

static_assert(sizeof(Input::Beacon) == 0x58, "the SDK's layout");

extern "C" {
#include <ets_sys.h>
#include <user_interface.h>

extern uint8_t g_ic[];

void ppRecycleRxPkt(void* m);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
// The SDK-facing pbuf allocator of the lwIP glue, bound by its symbol as lwIP 2 renames it.
void* sdkPbufAlloc(int layer, uint16_t length, int type) asm("pbuf_alloc");

void ieee80211_deliver_data(uint8_t* vif, void* m);
void* ieee80211_decap(void* m, const uint8_t* wh, uint32_t length, uint32_t headerLength);
int ieee80211_setup_rates(uint8_t* node, const uint8_t* rates, const uint8_t* xrates, int flags);
int ieee80211_setup_rateset(uint8_t* rates, const uint8_t* rateElement, const uint8_t* xrateElement, int flags);
bool ieee80211_alloc_challenge(uint8_t* vif);
int ieee80211_parse_beacon(void* m, Input::Beacon* params, int probeResponse, int rssi);
int ieee80211_parse_wpa(const Input::Beacon* params);
int ieee80211_parse_rsn(const Input::Beacon* params);
int ieee80211_parse_action(uint8_t* vif, void* m);
}

namespace {

  template<typename T>
  T& field(void* base, uint32_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  // A received packet: + 4 -> descriptor (word 1 the frame), + 0x10 -> receive control block,
  // + 0x16 the body length, + 0x24 -> + 8 the channel record it came in on.
  uint8_t*& frameOf(void* m) { return field<uint8_t*>(field<uint8_t*>(m, 4), 4); }
  uint16_t& bodyLengthOf(void* m) { return field<uint16_t>(m, 0x16); }

  // The station's security profile (InputRules::parseWpa): g_ic + 0x23c.
  uint8_t* securityProfile() { return g_ic + 0x23c; }

}  // namespace

// Hands a decapsulated frame to lwIP's task, or drops it while the interface is down or no pbuf
// can be allocated for it.
void ieee80211_deliver_data(uint8_t* vif, void* m) {
  const uint8_t* const netif = field<uint8_t*>(vif, 0);
  if((netif[0x39] & 0x10U) == 0U) {             // NETIF_FLAG_LINK_UP
    if(m != nullptr) { ppRecycleRxPkt(m); }
    return;
  }
  void* const p = sdkPbufAlloc(3, bodyLengthOf(m), 2);   // PBUF_RAW, PBUF_REF
  if(p == nullptr) {
    ppRecycleRxPkt(m);
    return;
  }
  field<uint8_t*>(p, 4) = frameOf(m);
  field<void*>(m, 0) = p;
  field<void*>(p, 0x10) = m;
  ets_post(0x1c, 0, reinterpret_cast<ETSParam>(p));
}

// Turns the 802.11 data frame in m, its header a copy at wh, into an Ethernet frame in place;
// nullptr, m dropped, when it is too short.
void* ieee80211_decap(void* m, const uint8_t* wh, uint32_t length, uint32_t headerLength) {
  if(length < headerLength + 14U) {
    ppRecycleRxPkt(m);
    return nullptr;
  }
  frameOf(m) = Input::decap(wh, frameOf(m), bodyLengthOf(m));
  return m;
}

// The node's rate set is at + 0x45.
int ieee80211_setup_rates(uint8_t* node, const uint8_t* rates, const uint8_t* xrates, int /*flags*/) {
  Input::setupRates(node + 0x45, rates, xrates);
  return 0;
}

int ieee80211_setup_rateset(uint8_t* /*rates*/, const uint8_t* /*rateElement*/, const uint8_t* /*xrateElement*/, int /*flags*/) { return 0; }

// The 128-byte buffer for a shared-key challenge (vif + 0x5c), allocated once; false without it.
bool ieee80211_alloc_challenge(uint8_t* vif) {
  static const char file[] PROGMEM = "esp8266Net80211Input.cpp";
  void*& challenge = field<void*>(vif, 0x5c);
  if(challenge == nullptr) { challenge = pvPortMalloc(128, file, __LINE__); }
  return challenge != nullptr;
}

// The manufacturer-element callback is at g_ic + 0x178, pre-standard HT on at g_ic + 0x540 bit 28;
// rssi counts from the noise floor.
int ieee80211_parse_beacon(void* m, Input::Beacon* params, int probeResponse, int rssi) {
  Input::BeaconContext context{};
  context.channel = ieee80211_chan2ieee(field<uint8_t*>(field<uint8_t*>(m, 0x24), 8));
  context.preStandardHt = (field<uint32_t>(g_ic, 0x540) & (1UL << 28U)) != 0U;
  context.timBase = field<uint8_t*>(m, 0x10);
  context.manufacturer = field<Input::ManufacturerCallback>(g_ic, 0x178);
  context.frameType = (probeResponse != 0) ? 2 : 0;
  context.rssi = rssi - 96;
  return static_cast<int>(Input::parseBeacon(frameOf(m), bodyLengthOf(m), context, *params));
}

int ieee80211_parse_wpa(const Input::Beacon* params) { return Input::parseWpa(params->wpa, securityProfile()) ? 1 : 0; }

int ieee80211_parse_rsn(const Input::Beacon* params) { return Input::parseRsn(params->rsn, securityProfile()) ? 1 : 0; }

// The current access point's node is at vif + 0x90.
int ieee80211_parse_action(uint8_t* vif, void* m) { return Input::dropAction(frameOf(m), bodyLengthOf(m), field<uint8_t*>(vif, 0x90)) ? -1 : 0; }

#endif
