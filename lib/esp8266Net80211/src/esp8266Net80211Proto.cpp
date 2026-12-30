#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_proto.o, ieee80211_power.o, ieee80211_crypto.o and
// ieee80211_crypto_ccmp/tkip/wep.o, in source. This is the protocol attach and the join of a BSS,
// the power-save queues of the soft AP's stations, and the cipher headers: the key lookup, the IV a
// frame goes out with and the receive sequence check (the encryption itself is the hardware's).
// Offsets and signatures are those of NONOSDK22x_190703 (esp8266Net80211Output.cpp lists the
// layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Proto replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp8266MainSdk.hpp"
#include "esp8266Net80211Api.hpp"
#include "esp8266PpApi.hpp"
#include "esp8266WpaApi.hpp"

using Esp8266Main::field;

namespace {

  // Layouts used below, besides those esp8266Net80211Output.cpp lists:
  //  - g_ic + 0x0c the protocol state, + 0x1c bit 10 short slot time, bit 18 ERP, bit 26 TKIP
  //    countermeasures, + 0x18c -> the key of each index, + 0x15c + 0x80 the soft AP's TIM bitmap;
  //  - a candidate + 0x1e its capabilities, + 0x24 the length of its WPA or RSN element;
  //  - a node + 0x08 bit 4 power save, + 0x1a its AID, + 0xc0 its power-save queue (+ 0 the
  //    frames queued, + 4 the most it holds, + 8 those dropped, + 0x0c / + 0x10 head and tail,
  //    + 0x14 queued ever), + 0xe8 / + 0xe9 the unicast and group key index, + 0xeb + key id the
  //    index of each group key id (0xff none);
  //  - a key + 8 + 8 * TID the receive sequence counter of each TID (16 for non-QoS frames, the
  //    low 32 bits then the high 16), + 0x90 / + 0x94 the transmit one, + 0x98 -> its cipher;
  //  - a packet + 0 -> its pbuf, + 0x14 / + 0x16 its header and body length, + 0x20 the next on
  //    a queue, + 0x24 -> its transmit control words (word 0 bit 7 a group frame, word 6 the MAC
  //    clock when it was queued).
  struct Cipher {
    uint32_t id;
    uint32_t header;                              // the IV and key id the frame body starts with
    uint32_t trailer;                             // the MIC and ICV it ends with
    uint32_t mic;
    int32_t (*encap)(uint8_t* key, uint8_t* m, uint32_t keyId);
    int32_t (*decap)(uint8_t* key, uint8_t* m, uint32_t headerLength);
  };

  constexpr uint32_t flagShortSlot = 0x400U;
  constexpr uint32_t flagErp = 0x40000U;
  constexpr uint32_t flagCountermeasures = 0x4000000U;
  constexpr uint32_t nodePowerSave = 0x10U;
  constexpr uint32_t privacy = 0x10U;             // of a candidate's capabilities and an interface's flags
  constexpr uint32_t psqDefaultLength = 10U;
  constexpr int32_t mgmtCallbackId = Esp8266Pp::txCallbackManagement;
  constexpr uint32_t extIv = 0x20U;
  constexpr uint32_t nonQosTid = 16U;
  constexpr uint32_t authTimeoutMs = 1000U;
  constexpr int32_t subtypeDisassoc = 0xa0;
  constexpr int32_t subtypeDeauth = 0xc0;
  constexpr int32_t stateAuth = 2;
  constexpr int32_t stateAssoc = 3;
  volatile uint32_t* const macClock = reinterpret_cast<volatile uint32_t*>(0x3ff20c00U);
  // The rates an ERP rate set has all of, in 500 kbit/s, in increasing order.
  alignas(4) const uint32_t erpRates[] PROGMEM = { 2U, 4U, 11U, 22U, 12U, 24U, 48U };

  uint8_t* descriptorBuffer(uint8_t* m) { return reinterpret_cast<uint8_t*>(field<uint32_t*>(m, 4)[1]); }

  // Makes room for `length` bytes in front of the frame's body.
  uint8_t* pushHeader(uint8_t* m, uint32_t length) {
    uint32_t* const descriptor = field<uint32_t*>(m, 4);
    descriptor[1] -= length;
    field<uint16_t>(m, 0x16) = static_cast<uint16_t>(field<uint16_t>(m, 0x16) + length);
    return reinterpret_cast<uint8_t*>(descriptor[1]);
  }

  // Takes the cipher's header and trailer off a received frame's body: the buffer starts at the
  // body afterwards.
  void pullHeader(uint8_t* key, uint8_t* m, uint32_t headerLength) {
    const Cipher* const cipher = field<const Cipher*>(key, 0x98);
    const uint32_t header = cipher->header;
    field<uint32_t*>(m, 4)[1] += headerLength + header;
    field<uint16_t>(m, 0x16) = static_cast<uint16_t>(field<uint16_t>(m, 0x16) - (cipher->trailer + header));
  }

  uint32_t tidOf(const uint8_t* wh) {
    if((wh[0] & 0x8cU) != 0x88U) { return nonQosTid; }
    return (((wh[1] & 3U) == 3U) ? wh[30] : wh[24]) & 0x0fU;
  }

  void nextSequence(uint8_t* key) {
    const uint64_t number = ((static_cast<uint64_t>(field<uint32_t>(key, 0x94)) << 32) | field<uint32_t>(key, 0x90)) + 1U;
    field<uint32_t>(key, 0x90) = static_cast<uint32_t>(number);
    field<uint32_t>(key, 0x94) = static_cast<uint32_t>(number >> 32);
  }

} // namespace

extern "C" {
#include <ets_sys.h>

// --- ieee80211_proto.o -----------------------------------------------------------------------

void ieee80211_proto_attach(uint8_t* ic) {
  field<uint32_t>(ic, 0x0c) = 1U;
  field<uint32_t>(ic, 0x1c) |= flagErp;
  (void)ppRegisterTxCallback(ieee80211_tx_mgt_cb, mgmtCallbackId);
}

void ieee80211_set_shortslottime(uint8_t* ic, uint32_t on) {
  uint32_t& flags = field<uint32_t>(ic, 0x1c);
  flags = (on != 0U) ? (flags | flagShortSlot) : (flags & ~flagShortSlot);
}

// Whether a rate set (its length, then the rates) has every ERP rate; it is taken to be in
// increasing order.
uint32_t ieee80211_iserp_rateset(const uint8_t* rates) {
  const int32_t count = rates[0];
  if(count < 7) { return 0U; }
  for(const uint32_t& entry : erpRates) {
    const int32_t wanted = static_cast<int32_t>(pgm_read_dword(&entry));
    int32_t i = 0;
    for(; i < count; ++i) {
      const int32_t rate = rates[1 + i] & 0x7f;
      if(wanted == rate) { break; }
      if(wanted < rate) { return 0U; }
    }
    if(i == count) { return 0U; }
  }
  return 1U;
}

void ieee80211_wme_initparams() {}

void ieee80211_wme_updateparams() {}

// Joins `bss`: the station leaves the access point it is on, unless it reassociates, then
// authenticates (`fresh`) or reassociates, with the authentication timeout armed.
void ieee80211_mlme_connect_bss(uint8_t* bss, void* /*config*/, uint32_t reassociate, uint32_t fresh) {
  uint8_t* const vif = field<uint8_t*>(g_ic, 0x10);
  field<uint8_t*>(vif, 0x90) = bss;
  memcpy(vif + 0x48, bss, 6U);
  // Whether the link encrypts is settled here and stays: a beacon heard later does not change it.
  const bool encrypted = bss[0x24] != 0U || (field<uint16_t>(bss, 0x1e) & privacy) != 0U;
  uint32_t& flags = field<uint32_t>(vif, 0x50);
  flags = encrypted ? (flags | privacy) : (flags & ~privacy);
  Esp8266Wpa::prepareJoin(bss);
  if(reassociate == 0U) {
    if(fresh != 0U) {
      (void)ieee80211_send_mgmt(vif, subtypeDeauth, 3U);
    } else {
      (void)ieee80211_send_mgmt(vif, subtypeDisassoc, 8U);
    }
  }
  if(fresh != 0U) {
    (void)ieee80211_sta_new_state(g_ic, stateAuth, 0xb0);
  } else {
    (void)ieee80211_sta_new_state(g_ic, stateAssoc, (reassociate != 0U) ? 0x20 : 0);
  }
  ETSTimer* const timer = reinterpret_cast<ETSTimer*>(vif + 4);
  ets_timer_disarm(timer);
  ets_timer_setfn(timer, cnx_auth_timeout, nullptr);
  ets_timer_arm_new(timer, authTimeoutMs, 0, 1);
}

// --- ieee80211_power.o -----------------------------------------------------------------------

namespace {

  // Frees a queued frame and its pbuf. A pbuf of the PBUF_RAM type (+ 0x0c, 0) names the frame it
  // is sent with at + 0x10, where pbuf_free() looks for a received one to give back to the MAC.
  void drop(uint8_t* m) {
    uint8_t* const pbuf = field<uint8_t*>(m, 0);
    if(pbuf[0x0c] == 0U) { field<void*>(pbuf, 0x10) = nullptr; }
    (void)sdkPbufFree(pbuf);
    esf_buf_recycle(m, 1);
  }

}  // namespace

void ieee80211_psq_init(uint8_t* psq) {
  memset(psq, 0, 4U);
  field<uint32_t>(psq, 4) = psqDefaultLength;
}

void ieee80211_psq_cleanup() {}

void ieee80211_set_tim(uint8_t* node, uint32_t set) {
  const uint16_t aid = field<uint16_t>(node, 0x1a);
  const uint32_t bit = aid & 7U;
  uint8_t& byte = g_ic[0x15c + 0x80 + ((static_cast<uint32_t>(aid) >> 3U) & 0x7ffU)];
  const uint32_t current = (static_cast<uint32_t>(byte) >> bit) & 1U;
  if(set == current) { return; }
  const uint32_t mask = 1U << bit;
  byte = static_cast<uint8_t>((set != 0U) ? (byte | mask) : (byte & ~mask));
}

// Queues a frame for a station in power save. Returns 1 when the queue is full and the frame has
// been dropped.
uint32_t ieee80211_pwrsave(uint8_t* node, void* packet) {
  uint8_t* const m = static_cast<uint8_t*>(packet);
  const int32_t queued = field<int32_t>(node, 0xc0);
  if(queued >= field<int32_t>(node, 0xc4)) {
    ++field<uint32_t>(node, 0xc8);
    drop(m);
    return 1U;
  }
  uint8_t* const tail = field<uint8_t*>(node, 0xd0);
  if(tail == nullptr) {
    field<uint8_t*>(node, 0xcc) = m;
  } else {
    field<uint8_t*>(tail, 0x20) = m;
  }
  field<uint8_t*>(m, 0x20) = nullptr;
  field<uint8_t*>(node, 0xd0) = m;
  field<int32_t>(node, 0xc0) = queued + 1;
  ++field<uint32_t>(node, 0xd4);
  if(queued + 1 == 1) { ieee80211_set_tim(node, 1U); }
  return 0U;
}

// Empties a station's power-save queue. `age` 0 sends the frames (or holds them for the home
// channel), 1 drops them all, any other value drops those queued at least `age` MAC clock ticks
// ago and stops at the first younger one.
void pwrsave_flushq(uint8_t* node, uint32_t age) {
  uint8_t* m = field<uint8_t*>(node, 0xcc);
  if(m == nullptr) {
    field<uint32_t>(node, 0xc0) = 0U;
    return;
  }
  while(m != nullptr) {
    uint8_t* const next = field<uint8_t*>(m, 0x20);
    if(age == 0U) {
      if(chm_check_same_channel() != 0) {
        (void)ppTxPkt(m);
      } else {
        field<uint8_t*>(m, 0x20) = nullptr;
        uint8_t**& heldTail = field<uint8_t**>(g_ic, 0x1d0);
        *heldTail = m;
        heldTail = &field<uint8_t*>(m, 0x20);
      }
    } else {
      if(age != 1U) {
        const uint32_t queuedAt = field<uint32_t*>(m, 0x24)[6];
        if(*macClock - queuedAt < age) { return; }
      }
      drop(m);
    }
    field<uint8_t*>(node, 0xcc) = next;
    m = next;
    --field<uint32_t>(node, 0xd4);
    --field<uint32_t>(node, 0xc0);
  }
  field<uint8_t*>(node, 0xd0) = nullptr;
  field<uint8_t*>(node, 0xcc) = nullptr;
  field<uint32_t>(node, 0xd4) = 0U;
  field<uint32_t>(node, 0xc0) = 0U;
}

void ieee80211_node_pwrsave(uint8_t* node, uint32_t enable) {
  uint32_t& flags = field<uint32_t>(node, 8);
  if(enable != 0U) {
    flags |= nodePowerSave;
    return;
  }
  flags &= ~nodePowerSave;
  ieee80211_set_tim(node, 0U);
  if(field<uint32_t>(node, 0xc0) != 0U) { pwrsave_flushq(node, 0U); }
}

// --- ieee80211_crypto.o ----------------------------------------------------------------------

void ieee80211_crypto_attach() {}

uint32_t ieee80211_crypto_available() { return 0U; }

uint32_t ieee80211_crypto_setkey() { return 0U; }

// Puts the cipher header on a frame going out to the current node; returns its key, or null
// without one.
uint8_t* ieee80211_crypto_encap(uint8_t* vif, void* packet) {
  uint8_t* const m = static_cast<uint8_t*>(packet);
  const uint8_t* const node = field<uint8_t*>(vif, 0x90);
  uint32_t index = node[0xe8];
  uint32_t keyId = 0U;
  if((field<uint32_t*>(m, 0x24)[0] & 0x80U) != 0U) {
    index = node[0xe9];
    keyId = (index >= 2U) ? index - 1U : index;
  }
  uint8_t* const key = field<uint8_t*>(g_ic, 0x18c + (4U * index));
  if(key == nullptr) { return nullptr; }
  const Cipher* const cipher = field<const Cipher*>(key, 0x98);
  if(cipher == nullptr) { return nullptr; }
  return (cipher->encap(key, m, (keyId << 6) & 0xffU) != 0) ? key : nullptr;
}

// Checks a received frame's cipher header and takes it off; returns its key, or null when the
// frame is not to be taken.
uint8_t* ieee80211_crypto_decap(uint8_t* vif, void* packet, uint32_t headerLength) {
  uint8_t* const m = static_cast<uint8_t*>(packet);
  if(static_cast<uint32_t>(field<uint16_t>(m, 0x14)) + field<uint16_t>(m, 0x16) < 32U) { return nullptr; }
  const uint8_t* const wh = descriptorBuffer(m);
  const uint8_t* const node = field<uint8_t*>(vif, 0x90);
  uint32_t index = node[0xe8];
  if((wh[4] & 1U) != 0U) {
    const uint8_t keyIdByte = wh[headerLength + 3];
    if((keyIdByte & extIv) != 0U) {
      index = node[0xeb + ((static_cast<uint32_t>(keyIdByte) >> 6U) & 3U)];
      if(index == 0xffU) { return nullptr; }
    } else {
      index = node[0xe9];
    }
  }
  uint8_t* const key = field<uint8_t*>(g_ic, 0x18c + (4U * index));
  if(key == nullptr) { return nullptr; }
  return (field<const Cipher*>(key, 0x98)->decap(key, m, headerLength) != 0) ? key : nullptr;
}

// --- ieee80211_crypto_ccmp/tkip/wep.o --------------------------------------------------------

namespace {

  int32_t ccmpEncap(uint8_t* key, uint8_t* m, uint32_t keyId) {
    uint8_t* const iv = pushHeader(m, 8U);
    nextSequence(key);
    const uint32_t low = field<uint32_t>(key, 0x90);
    const uint32_t high = field<uint32_t>(key, 0x94);
    iv[0] = static_cast<uint8_t>(low);
    iv[1] = static_cast<uint8_t>(low >> 8);
    iv[2] = 0U;
    iv[3] = static_cast<uint8_t>(keyId | extIv);
    iv[4] = static_cast<uint8_t>(low >> 16);
    iv[5] = static_cast<uint8_t>(low >> 24);
    iv[6] = static_cast<uint8_t>(high);
    iv[7] = static_cast<uint8_t>(high >> 8);
    return 1;
  }

  // A frame whose packet number repeats the TID's last one is refused.
  int32_t ccmpDecap(uint8_t* key, uint8_t* m, uint32_t headerLength) {
    const uint8_t* const wh = descriptorBuffer(m);
    const uint8_t* const iv = wh + headerLength;
    if((iv[3] & extIv) == 0U) { return 0; }
    uint32_t* const counter = &field<uint32_t>(key, 8U + (8U * tidOf(wh)));
    const uint32_t low = iv[0] | (static_cast<uint32_t>(iv[1]) << 8) | (static_cast<uint32_t>(iv[4]) << 16) | (static_cast<uint32_t>(iv[5]) << 24);
    const uint32_t high = iv[6] | (static_cast<uint32_t>(iv[7]) << 8);
    if((counter[0] == low) && (counter[1] == high)) { return 0; }
    counter[0] = low;
    counter[1] = high;
    pullHeader(key, m, headerLength);
    return 1;
  }

  int32_t tkipEncap(uint8_t* key, uint8_t* m, uint32_t keyId) {
    if((field<uint32_t>(g_ic, 0x1c) & flagCountermeasures) != 0U) { return 0; }
    uint8_t* const iv = pushHeader(m, 8U);
    const uint32_t low = field<uint32_t>(key, 0x90);
    const uint32_t high = field<uint32_t>(key, 0x94);
    iv[0] = static_cast<uint8_t>(low >> 8);
    iv[1] = static_cast<uint8_t>(((low >> 8) & 0x5fU) | 0x20U);   // the WEP seed byte
    iv[2] = static_cast<uint8_t>(low);
    iv[3] = static_cast<uint8_t>(keyId | extIv);
    iv[4] = static_cast<uint8_t>(low >> 16);
    iv[5] = static_cast<uint8_t>(low >> 24);
    iv[6] = static_cast<uint8_t>(high);
    iv[7] = static_cast<uint8_t>(high >> 8);
    nextSequence(key);
    return 1;
  }

  // A frame whose sequence counter is not past the TID's last one is refused.
  int32_t tkipDecap(uint8_t* key, uint8_t* m, uint32_t headerLength) {
    const uint8_t* const wh = descriptorBuffer(m);
    const uint8_t* const iv = wh + headerLength;
    if((iv[3] & extIv) == 0U) { return 0; }
    if((field<uint32_t>(g_ic, 0x1c) & flagCountermeasures) != 0U) { return 0; }
    uint32_t* const counter = &field<uint32_t>(key, 8U + (8U * tidOf(wh)));
    const uint32_t low = iv[2] | (static_cast<uint32_t>(iv[0]) << 8) | (static_cast<uint32_t>(iv[4]) << 16) | (static_cast<uint32_t>(iv[5]) << 24);
    const uint32_t high = iv[6] | (static_cast<uint32_t>(iv[7]) << 8);
    if((counter[0] == low) && (counter[1] == high)) { return 0; }
    const uint32_t borrow = (low < counter[0]) ? 1U : 0U;
    if(((high - counter[1] - borrow) & 0x8000U) != 0U) { return 0; }
    counter[0] = low;
    counter[1] = high;
    pullHeader(key, m, headerLength);
    return 1;
  }

  int32_t wepEncap(uint8_t* key, uint8_t* m, uint32_t keyId) {
    if(m == nullptr) { return 0; }
    uint8_t* const iv = pushHeader(m, 4U);
    nextSequence(key);
    const uint32_t low = field<uint32_t>(key, 0x90);
    iv[0] = static_cast<uint8_t>(low);
    iv[1] = static_cast<uint8_t>(low >> 8);
    iv[2] = static_cast<uint8_t>(low >> 16);
    iv[3] = static_cast<uint8_t>(keyId);
    return 1;
  }

  int32_t wepDecap(uint8_t* key, uint8_t* m, uint32_t headerLength) {
    pullHeader(key, m, headerLength);
    return 1;
  }

} // namespace

// Each cipher's operations, in flash: the SDK reads them with word loads.
extern const Cipher ccmp;
extern const Cipher tkip;
extern const Cipher wep;
alignas(4) const Cipher ccmp PROGMEM = { 3U, 8U, 8U, 0U, ccmpEncap, ccmpDecap };
alignas(4) const Cipher tkip PROGMEM = { 2U, 8U, 12U, 8U, tkipEncap, tkipDecap };
alignas(4) const Cipher wep PROGMEM = { 1U, 4U, 4U, 0U, wepEncap, wepDecap };

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
