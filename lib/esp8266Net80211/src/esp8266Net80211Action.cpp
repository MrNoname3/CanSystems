#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_action.o and ieee80211_action_vendor.o, in source. This is the
// table of action frame handlers by category, and the ESP vendor-specific action frame (category
// 127) that ESP-NOW sends and receives. Offsets and signatures are those of NONOSDK22x_190703
// (esp8266Net80211Output.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Action replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp8266MainSdk.hpp"
#include "esp8266Net80211Api.hpp"
#include "esp8266PpApi.hpp"
#include "esp8266WpaApi.hpp"
#include "esp8266Net80211InputRules.hpp"

using Esp8266Main::field;

extern "C" {
}

namespace {

  // Layouts used below, besides those esp8266Net80211Output.cpp lists: g_ic + 0x1f4 the vendor key
  // indices in use (one bit each, 0 ... 24), + 0x1f8 a byte the attach clears; a key + 0 its
  // index, + 8 / + 0x0c the receive packet number, + 0x90 / + 0x94 the transmit one, + 0x98 -> its
  // cipher, + 0xb1 its key id.
  struct Cipher {
    uint32_t id;
    uint32_t header;
    uint32_t trailer;
  };

  constexpr int32_t categoryBlockAck = 3;
  constexpr int32_t categoryHt = 7;
  constexpr int32_t categoryVendor = 127;
  constexpr uint8_t subtypeAction = 0xd0;
  constexpr int32_t nonQosTid = 0x10;
  constexpr uint32_t headerLength = 24U;
  constexpr uint32_t vendorHeader = 8U;           // category, OUI and the 4-byte nonce
  constexpr uint32_t extIv = 0x20U;
  constexpr uint32_t peerKeyId = 0xc0U;           // 3, in the CCMP header's fourth byte
  constexpr uint32_t highestKeyIndex = 24U;
  volatile uint32_t* const randomRegister = reinterpret_cast<volatile uint32_t*>(0x3ff20e44U);
  volatile uint32_t* const macClock = reinterpret_cast<volatile uint32_t*>(0x3ff20c00U);
  alignas(4) const char lengthErrorStep1[] PROGMEM = "VENDOR ACTION: len error step1: %d\n";
  alignas(4) const char lengthErrorStep2[] PROGMEM = "VENDOR ACTION: len error step2: %d";
  alignas(4) const char unknownType[] PROGMEM = "VENDOR ACTION: unknown ie type\n";
  alignas(4) const char typeMismatch[] PROGMEM = "VENDOR ACTION: type dismatch %d";
  alignas(4) const char attachError[] PROGMEM = "ieee80211_action_vendor_spec_attach register recv call back error\n";

  int32_t sendInvalid(uint8_t* /*vif*/, int32_t /*category*/, int32_t /*action*/, const void* /*argument*/) { return -1; }
  int32_t recvInvalid(uint8_t* /*vif*/, const uint8_t* /*wh*/, const uint8_t* /*frm*/, const uint8_t* /*efrm*/) { return -1; }

  SendAction sendBlockAck[2] = { sendInvalid, sendInvalid };
  SendAction sendHt[1] = { sendInvalid };
  SendAction sendVendor[1] = { sendInvalid };
  RecvAction recvBlockAck[1] = { recvInvalid };
  RecvAction recvHt[1] = { recvInvalid };
  RecvAction recvVendor[1] = { recvInvalid };

  uint32_t lastNonce;
  uint8_t lastReceivedNonce[4];
  VendorGetKey getKey[2];
  VendorReceive vendorReceive[2];
  bool protectedOnly[2] = { false, true };        // from a sender with a key: ESP-NOW's frames, a simple pair's

  // The handler slot of a category and action; none for one that has no slot.
  SendAction* sendSlot(int32_t category, uint32_t action) {
    if(category == categoryBlockAck) { return (action < 2U) ? &sendBlockAck[action] : nullptr; }
    if(category == categoryHt) { return (action == 0U) ? &sendHt[0] : nullptr; }
    if(category == categoryVendor) { return (action == 0U) ? &sendVendor[0] : nullptr; }
    return nullptr;
  }

  RecvAction* recvSlot(int32_t category, uint32_t action) {
    if(category == categoryBlockAck) { return (action == 0U) ? &recvBlockAck[0] : nullptr; }
    if(category == categoryHt) { return (action == 0U) ? &recvHt[0] : nullptr; }
    if(category == categoryVendor) { return (action == 0U) ? &recvVendor[0] : nullptr; }
    return nullptr;
  }

  uint32_t& control(void* m, uint32_t word) { return field<uint32_t*>(static_cast<uint8_t*>(m), 0x24)[word]; }

} // namespace

extern "C" {
#include <ets_sys.h>

extern const Cipher ccmp;

uint8_t wifi_get_opmode();

uint8_t* ieee80211_add_action_vendor_spec_esp(uint8_t* frm);
void* ieee80211_alloc_action_vendor_spec(uint8_t* vif, const uint8_t* da, const uint8_t* data, uint32_t length, uint8_t* key);
int32_t ieee80211_recv_action_vendor_spec(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm);

// --- ieee80211_action.o ----------------------------------------------------------------------

int32_t ieee80211_send_action_register(int32_t category, uint32_t action, SendAction handler) {
  SendAction* const slot = sendSlot(category, action);
  if(slot == nullptr) { return -1; }
  *slot = handler;
  return 0;
}

int32_t ieee80211_send_action_unregister(int32_t category, uint32_t action) {
  return ieee80211_send_action_register(category, action, sendInvalid);
}

// Hands the frame to the category's handler; one 0 when there is no node to send it to.
int32_t ieee80211_send_action(uint8_t* vif, int32_t category, uint32_t action, const void* argument) {
  SendAction* const slot = sendSlot(category, action);
  const SendAction handler = (slot == nullptr) ? sendInvalid : *slot;
  if(vif == nullptr) { return 1; }
  return handler(vif, category, static_cast<int32_t>(action), argument);
}

int32_t ieee80211_recv_action_register(int32_t category, uint32_t action, RecvAction handler) {
  RecvAction* const slot = recvSlot(category, action);
  if(slot == nullptr) { return -1; }
  *slot = handler;
  return 0;
}

int32_t ieee80211_recv_action_unregister(int32_t category, uint32_t action) {
  return ieee80211_recv_action_register(category, action, recvInvalid);
}

// The category is the body's first byte, behind the cipher header when the frame is protected; a
// vendor frame goes to its handler whatever its action byte. The handlers read their fixed fields
// unchecked, so a frame too short for them stops here.
int32_t ieee80211_recv_action(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm) {
  if(efrm < frm || Esp8266Net80211::InputRules::dropAction(wh, static_cast<uint32_t>(efrm - frm), nullptr)) { return -1; }
  const uint8_t* const body = ((wh[1] & 0x40U) != 0U) ? frm + ccmp.header : frm;
  RecvAction handler = recvInvalid;
  if(body[0] == categoryVendor) {
    handler = recvVendor[0];
  } else if(body[0] == categoryBlockAck || body[0] == categoryHt) {
    RecvAction* const slot = recvSlot(body[0], body[1]);
    if(slot != nullptr) { handler = *slot; }
  }
  return handler(vif, wh, frm, efrm);
}

// --- ieee80211_action_vendor.o ---------------------------------------------------------------

// Takes the highest free vendor key index: a station keeps 0 ... 7 free, any other mode 0 ... 11.
int32_t ieee80211_avs_fetch_key_idx() {
  const uint32_t lowest = (wifi_get_opmode() == 1U) ? 8U : 12U;
  uint32_t& used = field<uint32_t>(g_ic, 0x1f4);
  for(uint32_t index = highestKeyIndex; index >= lowest; --index) {
    const uint32_t bit = static_cast<uint32_t>(1) << index;
    if((used & bit) == 0U) {
      used |= bit;
      return static_cast<int32_t>(index);
    }
  }
  return -1;
}

void ieee80211_avs_clear_key_idx(int32_t index) {
  if(index < 0 || static_cast<uint32_t>(index) > highestKeyIndex) { return; }
  field<uint32_t>(g_ic, 0x1f4) &= ~(static_cast<uint32_t>(1) << static_cast<uint32_t>(index));
}

uint8_t* get_iav_key(const uint8_t* address, uint32_t index) {
  if(address == nullptr || index >= 2U || getKey[index] == nullptr) { return nullptr; }
  return getKey[index](address);
}

int32_t register_ieee80211_action_vendor_get_key_cb(uint32_t index, VendorGetKey callback) {
  if(index >= 2U || callback == nullptr) { return -1; }
  getKey[index] = callback;
  return 0;
}

void unregister_ieee80211_action_vendor_get_key_cb(uint32_t index) { getKey[index] = nullptr; }

int32_t register_ieee80211_action_vendor_spec_cb(uint32_t index, VendorReceive callback) {
  if(index >= 2U || callback == nullptr) { return -1; }
  vendorReceive[index] = callback;
  return 0;
}

void unregister_ieee80211_action_vendor_spec_cb(uint32_t index) { vendorReceive[index] = nullptr; }

void ieee80211_action_vendor_require_protection(uint32_t index, bool required) { protectedOnly[index] = required; }

// The category, the ESP OUI and a nonce that differs from the previous frame's.
uint8_t* ieee80211_add_action_vendor_spec_esp(uint8_t* frm) {
  frm[0] = categoryVendor;
  frm[1] = 0x18;                                // the ESP OUI
  frm[2] = 0xfe;
  frm[3] = 0x34;
  uint32_t nonce = *randomRegister;
  while(nonce == lastNonce) { nonce = *randomRegister; }
  lastNonce = nonce;
  memcpy(frm + 4, &lastNonce, 4);
  return frm + vendorHeader;
}

// A vendor action frame carrying `data`; with a key, behind a CCMP header with its next packet
// number. None when no buffer is free.
void* ieee80211_alloc_action_vendor_spec(uint8_t* /*vif*/, const uint8_t* /*da*/, const uint8_t* data, uint32_t length, uint8_t* key) {
  const Cipher* const cipher = (key == nullptr) ? nullptr : field<const Cipher*>(key, 0x98);
  const uint32_t room = (cipher == nullptr) ? vendorHeader : cipher->header + vendorHeader;
  uint8_t* frm = nullptr;
  void* const m = ieee80211_getmgtframe(&frm, static_cast<int32_t>(headerLength), static_cast<int32_t>(length + room));
  if(m == nullptr) { return nullptr; }
  if(cipher != nullptr) {
    const uint64_t number = ((static_cast<uint64_t>(field<uint32_t>(key, 0x94)) << 32) | field<uint32_t>(key, 0x90)) + 1U;
    const uint32_t low = static_cast<uint32_t>(number);
    const uint32_t high = static_cast<uint32_t>(number >> 32);
    field<uint32_t>(key, 0x90) = low;
    field<uint32_t>(key, 0x94) = high;
    frm[0] = static_cast<uint8_t>(low);
    frm[1] = static_cast<uint8_t>(low >> 8);
    frm[2] = 0;
    frm[3] = static_cast<uint8_t>((static_cast<uint32_t>(key[0xb1]) << 6U) | extIv);
    frm[4] = static_cast<uint8_t>(low >> 16);
    frm[5] = static_cast<uint8_t>(low >> 24);
    frm[6] = static_cast<uint8_t>(high);
    frm[7] = static_cast<uint8_t>(high >> 8);
    frm += cipher->header;
  }
  frm = ieee80211_add_action_vendor_spec_esp(frm);
  memcpy(frm, data, length);
  frm += length;
  const uint8_t* const buffer = reinterpret_cast<const uint8_t*>(field<uint32_t*>(static_cast<uint8_t*>(m), 4)[1]);
  field<uint16_t>(static_cast<uint8_t*>(m), 0x14) = headerLength;
  field<uint16_t>(static_cast<uint8_t*>(m), 0x16) = static_cast<uint16_t>(frm - buffer - headerLength);
  return m;
}

// Sends `data` to `da` in a vendor action frame, under the key `keyIndex`'s callback finds for
// it. 1 when the interface has no network or no buffer is free, else what ppTxPkt() returns.
int32_t ieee80211_send_action_vendor_spec(uint8_t* vif, const uint8_t* da, const uint8_t* data, uint32_t length, uint32_t queue, uint32_t keyIndex) {
  if(vif == nullptr) { return 1; }
  const uint8_t* const netif = field<uint8_t*>(vif, 0);
  if(netif == nullptr) { return 1; }
  uint8_t* const key = get_iav_key(da, keyIndex);
  void* const m = ieee80211_alloc_action_vendor_spec(vif, da, data, length, key);
  if(m == nullptr) { return 1; }
  volatile uint32_t* const descriptor = field<uint32_t*>(static_cast<uint8_t*>(m), 4);
  const uint32_t total = static_cast<uint32_t>(field<uint16_t>(static_cast<uint8_t*>(m), 0x14)) + field<uint16_t>(static_cast<uint8_t*>(m), 0x16);
  *descriptor = (*descriptor & 0x7fffffffU) | 0x80000000U;
  *descriptor = (*descriptor & 0xbfffffffU) | 0x40000000U;
  *descriptor = *descriptor & 0xdfffffffU;
  *descriptor = (*descriptor & 0xff000fffU) | ((total & 0xfffU) << 12);
  ieee80211_send_setup(vif, m, subtypeAction, nonQosTid, netif + 0x33, da, da);
  if(key != nullptr) {
    field<uint8_t*>(static_cast<uint8_t*>(m), 0x10)[1] |= 0x40U;
    control(m, 0) |= 0x40U;
    uint8_t index = key[0];
    if(field<uint8_t*>(g_ic, 0x14) == vif) { index |= 0x80U; }
    field<uint8_t>(reinterpret_cast<uint8_t*>(&control(m, 0)), 12) = index;
    field<uint8_t>(reinterpret_cast<uint8_t*>(&control(m, 0)), 14) = static_cast<uint8_t>(wDevKeyVersion(key[0]));
    control(m, 3) = (control(m, 3) & 0xfffff0ffU) | ((field<const Cipher*>(key, 0x98)->id & 0xfU) << 8);
  }
  control(m, 0) |= 0x400U;
  control(m, 1) &= 0xff8fffffU;
  control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
  const bool notStation = field<uint8_t*>(g_ic, 0x10) != vif;
  control(m, 6) = *macClock;
  control(m, 0) &= ~1U;
  control(m, 0) = (control(m, 0) & ~2U) | (notStation ? 2U : 0U);
  control(m, 4) = static_cast<uint32_t>(1) << queue;
  field<uint32_t>(static_cast<uint8_t*>(m), 0x1c) = 0U;
  return ppTxPkt(m);
}

// Checks a received vendor frame's length, drops a retry of the frame seen last, and hands its
// element to the callback of its type (4 or 5) with the sender's address. A protected frame
// has its packet number kept in the key of its type; without one it is dropped. So is a plain
// frame of a type that is protectedOnly when its sender has a key: anybody could have sent it. A
// simple pair always is, as its steps under the temporary key are never sent plain.
int32_t ieee80211_recv_action_vendor_spec(uint8_t* /*vif*/, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm) {
  const bool protectedFrame = (wh[1] & 0x40U) != 0U;
  const uint32_t length = static_cast<uint32_t>(efrm - frm);
  if(length <= (protectedFrame ? ccmp.header + ccmp.trailer + 15U : 15U)) {
    (void)sdkPrintf(lengthErrorStep1, length);
    return -1;
  }
  const uint8_t* const body = frm + (protectedFrame ? ccmp.header : 0U);
  const uint8_t* const element = body + vendorHeader;
  const uint32_t overhead = protectedFrame ? ccmp.trailer + ccmp.header + vendorHeader : vendorHeader;
  if(length < overhead + element[1] + 2U) {
    (void)sdkPrintf(lengthErrorStep2, element[1]);
    return -2;
  }
  if((wh[1] & 0x08U) != 0U && memcmp(lastReceivedNonce, body + 4, 4) == 0) { return -30; }
  memcpy(lastReceivedNonce, body + 4, 4);
  uint32_t index = 0U;
  if(element[5] == 4U) {
    index = 0U;
  } else if(element[5] == 5U) {
    index = 1U;
  } else {
    (void)sdkPrintf(unknownType);
    return -3;
  }
  uint8_t sender[6];
  memcpy(sender, wh + 10, 6);
  if(protectedFrame) {
    uint8_t* const key = get_iav_key(sender, index);
    if(key == nullptr || field<const Cipher*>(key, 0x98) == nullptr) {
      (void)sdkPrintf(typeMismatch, element[5]);
      return -3;
    }
    // Only a frame with a peer's key id has been decrypted under that key (esp8266Wpa.cpp).
    if((frm[3] & (peerKeyId | extIv)) != (peerKeyId | extIv)) { return -3; }
    field<uint32_t>(key, 8) = frm[0] | (static_cast<uint32_t>(frm[1]) << 8) | (static_cast<uint32_t>(frm[4]) << 16) | (static_cast<uint32_t>(frm[5]) << 24);
    field<uint32_t>(key, 0x0c) = frm[6] | (static_cast<uint32_t>(frm[7]) << 8U);
  } else if(protectedOnly[index] && get_iav_key(sender, index) != nullptr) {
    return -3;
  }
  const VendorReceive callback = vendorReceive[index];
  if(callback != nullptr) { callback(sender, element, static_cast<uint8_t>(element[1] + 2U)); }
  return 0;
}

int32_t ieee80211_action_vendor_spec_attach() {
  const int32_t result = ieee80211_recv_action_register(categoryVendor, 0U, ieee80211_recv_action_vendor_spec);
  if(result != 0) { (void)sdkPrintf(attachError); }
  field<uint32_t>(g_ic, 0x1f4) = 0U;
  g_ic[0x1f8] = 0;
  return result;
}

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
