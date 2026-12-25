#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_output.o, in source: every global it defines is defined here, so
// the linker never pulls that member in, and one left out fails the link as a duplicate
// (ieee80211_send_mgmt is wifiSecurityEsp8266.cpp's, in front of net80211_send_mgmt).
// Offsets, register bits and signatures are those of NONOSDK22x_190703 (wifiSecurityEsp8266.cpp).
#ifndef NONOSDK22x_190703
#error "wifiSecurityOutput replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stdint.h>
#include <string.h>

#include "wifiSecurityIe.hpp"

extern "C" {
#include <user_interface.h>

// Layouts used below, besides those wifiSecurityEsp8266.cpp lists:
//  - vif + 0 the netif (+ 0x33 its address), + 0x44 the state (5 running), + 0x48 the address a
//    frame to an unassociated station goes to, + 0x50 the capability flags (0x10 privacy, 0xc0
//    HT), + 0x5c -> the shared-key challenge, + 0x90 the current node, + 0x94 the station's own
//    node, + 0x98 the access point's own node, + 0xc8 the mode (0 station, 1 access point),
//    + 0xcc -> its element block (+ 0x18 -> + 0x50 the elements, + 0x54 their length),
//    + 0xd4 -> its channel record;
//  - a node: + 0 its address, + 8 its flags (1 authorized, 2 QoS, 0x10 power save, 0xc0 HT),
//    + 0x18 its port state (0 open, 1 EAPOL only), + 0x1a its AID, + 0x1c its listen interval,
//    + 0x67 U-APSD, + 0x78 -> its channel record, + 0x7c + 2 * tid the sequence numbers
//    (tid 0x10 the non-QoS one);
//  - a channel record: + 0 its flags; the channels are g_ic + 0x78 + 12 * index, the current
//    index at g_ic + 0x341;
//  - a packet: + 4 -> descriptor (word 1 the buffer), + 0x10 -> 802.11 header, + 0x14 header
//    length, + 0x16 body length, + 0x1c the rate control, + 0x20 the next on a queue, + 0x24 ->
//    transmit control words (word 1 bits 20-22 the access category, bits 0-3 the queue; word 3
//    bits 0-7 the key, 8-11 its cipher; word 6 the MAC clock);
//  - g_ic + 0x1c / + 0x20 / + 0x540 the radio's capability flags, + 0x1d0 -> the tail of the
//    off-channel queue, + 0x1fc / + 0x1fd the first and last rate of g_ic + 0x2c, + 0x208 / + 0x209
//    / + 0x20a a channel switch, + 0x23c the station's security profile (+ 0 protocol, + 1 key
//    management, + 2 pairwise cipher; wifiSecurityNet80211Input.hpp has the codes),
//    + 0x2bc / + 0x2c0 the access point's SSID, + 0x343 its hidden flag, + 0x578 its beacon
//    interval, + 0x138 when data last went out; g_ic + 0x13c ... + 0x174 elements kept as a
//    16-bit length and the bytes (+ 0x164 ... + 0x174 the ESP manufacturer elements).
extern uint8_t g_ic[];
extern uint8_t ethbroadcast[6] asm("ethbroadcast");   // the glue's symbol: lwIP 2's cc.h renames the plain name
extern int16_t TestStaFreqCalValInput;

void* ieee80211_getmgtframe(uint8_t** body, int headroom, int length);
void* esf_buf_alloc(void* p, int type, int flags);
void esf_buf_recycle(void* m, int type);
int ppTxPkt(void* m);
int chm_check_same_channel();
uint32_t rc_get_trc_by_index(int index);
uint8_t* cnx_node_search(const uint8_t* address);
void ieee80211_pwrsave(uint8_t* node, void* m);
uint8_t* ieee80211_crypto_encap(uint8_t* vif, void* m);
uint8_t* ieee80211_add_htcap(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_htinfo(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_htcap_vendor(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_htinfo_vendor(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_countryie(uint8_t* frm, uint8_t* ic);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
uint8_t* ieee80211_add_ie_vendor_esp_manufacturer(uint8_t* frm, const uint8_t* oui, const uint8_t* data, uint8_t length);
uint8_t* ieee80211_add_ie_vendor_esp_freq_annon(uint8_t* frm, uint8_t present, uint8_t mask, uint16_t value);
uint8_t* ieee80211_add_ie_vendor_esp_simple_pair(uint8_t* frm, uint8_t b7, uint8_t b8, uint8_t b9, uint8_t b10, const uint8_t* data, uint8_t length);
// lwIP 2's gluedebug.h turns this one into newlib's printf, which would link all of stdio.
int sdkPrintf(const char* format, ...) asm("os_printf_plus");
// The SDK-facing pbuf functions of the lwIP glue, bound by their symbols as lwIP 2 renames them.
uint8_t sdkPbufFree(void* p) asm("pbuf_free");
void sdkPbufRef(void* p) asm("pbuf_ref");

int ieee80211_output_pbuf(void* netif, void* p);
void ieee80211_send_setup(uint8_t* vif, void* m, uint8_t type, int tid, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid);
int ieee80211_mgmt_output(uint8_t* vif, void* m, uint8_t type);
void ieee80211_tx_mgt_cb();
int ieee80211_send_nulldata(uint8_t* vif);
uint8_t* ieee80211_add_rates(uint8_t* frm, const uint8_t* rates);
uint8_t* ieee80211_add_xrates(uint8_t* frm, const uint8_t* rates);
int ieee80211_send_probereq(void* unused, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid, const uint8_t* ssid, uint32_t ssidLength, uint8_t queueBit);
uint16_t ieee80211_getcapinfo(const uint8_t* channel);
int net80211_send_mgmt(uint8_t* vif, int subtype, uint32_t argument);
void* ieee80211_alloc_proberesp(uint8_t* vif, int legacy);
int ieee80211_send_proberesp(uint8_t* vif, const uint8_t* da, int legacy);
void* ieee80211_alloc_deauth(const uint8_t* vif, const uint8_t* da, int reason);
int ieee80211_send_deauth(uint8_t* vif, const uint8_t* da, int reason);
int ieee80211_freedom_output(const uint8_t* vif, const uint8_t* frame, uint32_t length, int sequence);
void* ieee80211_beacon_alloc(uint8_t* vif, uint8_t* offsets);
}

namespace {

  template<typename T>
  T& field(void* base, uint32_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  constexpr uint8_t ieEssid = 0;
  constexpr uint8_t ieRates = 1;
  constexpr uint8_t ieDsParams = 3;
  constexpr uint8_t ieTim = 5;
  constexpr uint8_t ieChallenge = 16;
  constexpr uint8_t ieChannelSwitch = 37;
  constexpr uint8_t ieErp = 42;
  constexpr uint8_t ieXrates = 50;

  constexpr uint32_t macClock = 0x3ff20c00;       // the MAC's clock register; the frame's control word 6 takes it
  constexpr uint32_t frc2Count = 0x60000624;      // the FRC2 timer
  constexpr uint16_t etherTypeEapol = 0x888e;
  constexpr uint8_t pbufFlagProtect = 0x80U;      // the supplicant's, on an EAPOL frame to encrypt
  constexpr uint32_t nodeQos = 2U;                // node + 8: the station associated with WMM
  constexpr uint8_t nonQosTid = 16U;              // the sequence record of frames without QoS control

  uint8_t* staVif() { return field<uint8_t*>(g_ic, 0x10); }
  uint8_t* apVif() { return field<uint8_t*>(g_ic, 0x14); }
  uint8_t* netifAddress(uint8_t* vif) { return field<uint8_t*>(vif, 0) + 0x33; }
  uint8_t* currentChannel() { return g_ic + 0x78 + 12U * g_ic[0x341]; }
  uint32_t& control(void* m, uint32_t word) { return field<uint32_t*>(m, 0x24)[word]; }
  uint8_t*& bufferOf(void* m) { return field<uint8_t*>(field<uint8_t*>(m, 4), 4); }
  uint32_t rateCount() { return static_cast<uint32_t>(g_ic[0x1fd]) - g_ic[0x1fc]; }

  // The length of an element kept as a 16-bit length and the bytes, 0 when there is none.
  uint32_t keptLength(uint32_t offset) {
    const uint16_t* const kept = field<const uint16_t*>(g_ic, offset);
    return (kept == nullptr) ? 0U : *kept;
  }

  // An ESP manufacturer element: the OUI at + 1, its data at + 4 (none: no element), length at + 8.
  uint32_t manufacturerLength(uint32_t offset) {
    const uint8_t* const ie = field<const uint8_t*>(g_ic, offset);
    return (ie == nullptr || field<const uint32_t>(const_cast<uint8_t*>(ie), 4) == 0U) ? 0U : ie[8] + 10U;
  }

  uint8_t* addManufacturer(uint8_t* frm, uint32_t offset) {
    uint8_t* const ie = field<uint8_t*>(g_ic, offset);
    if(ie == nullptr || field<const uint8_t*>(ie, 4) == nullptr) { return frm; }
    return ieee80211_add_ie_vendor_esp_manufacturer(frm, ie + 1, field<const uint8_t*>(ie, 4), ie[8]);
  }

  // The state the simple-pair module reports (g_ic + 0x1e0 -> its state function), -1 without one.
  int simplePairState() {
    using StateFunction = int (*)();
    StateFunction* const holder = field<StateFunction*>(g_ic, 0x1e0);
    return (holder == nullptr || *holder == nullptr) ? -1 : (*holder)();
  }

  uint8_t* addSsid(uint8_t* frm, const uint8_t* ssid, uint32_t length) {
    frm[0] = ieEssid;
    frm[1] = static_cast<uint8_t>(length);
    if(length != 0U) { memcpy(frm + 2, ssid, length); }
    return frm + length + 2;
  }

  uint8_t* addErp(uint8_t* frm, uint8_t* ic) {
    const uint32_t flags = field<uint32_t>(ic, 0x1c);
    frm[0] = ieErp;
    frm[1] = 1;
    frm[2] = static_cast<uint8_t>((((flags & 0x100000U) != 0U) ? 2U : 0U) | (((flags & 0x200000U) != 0U) ? 4U : 0U));
    return frm + 3;
  }

  uint8_t* addWmmParameter(uint8_t* frm) { return frm + WifiSecurity::Ie::buildWmmParameter(frm, WifiSecurity::Ie::wmmParameterLength); }

  uint8_t* addKept(uint8_t* frm, uint32_t offset) {
    const uint16_t* const kept = field<const uint16_t*>(g_ic, offset);
    memcpy(frm, kept + 1, *kept);
    return frm + *kept;
  }

  uint8_t* addChannelSwitch(uint8_t* frm) {
    frm[0] = ieChannelSwitch;
    frm[1] = 3;
    frm[2] = 1;
    frm[3] = g_ic[0x20a];
    frm[4] = g_ic[0x209];
    return frm + 5;
  }

  // The access point's own elements (its RSN or WPA one), from vif + 0xcc.
  uint8_t* addVifElements(uint8_t* frm, uint8_t* vif) {
    uint8_t* const block = field<uint8_t*>(vif, 0xcc);
    if(block == nullptr) { return frm; }
    const uint8_t* const elements = field<uint8_t*>(field<uint8_t*>(block, 0x18), 0x50);
    if(elements == nullptr) { return frm; }
    const uint32_t length = field<uint32_t>(field<uint8_t*>(block, 0x18), 0x54);
    memcpy(frm, elements, length);
    return frm + length;
  }

  uint8_t* addFreqAnnouncement(uint8_t* frm) {
    const int16_t value = TestStaFreqCalValInput;
    return ieee80211_add_ie_vendor_esp_freq_annon(frm, (value != 0) ? 1U : 0U, (value != 0) ? 0xffU : 0U, static_cast<uint16_t>(value));
  }

  bool erpChannel(uint32_t flags) { return ((~flags & 0xc0U) == 0U) || ((~flags & 0x480U) == 0U); }

  // Hands the descriptor a ready frame: owned by the hardware, a single buffer, header plus body.
  void setDescriptor(void* m) {
    volatile uint32_t* const descriptor = field<uint32_t*>(m, 4);
    const uint32_t length = static_cast<uint32_t>(field<uint16_t>(m, 0x14)) + field<uint16_t>(m, 0x16);
    *descriptor = (*descriptor & 0x7fffffffU) | 0x80000000U;
    *descriptor = (*descriptor & 0xbfffffffU) | 0x40000000U;
    *descriptor = *descriptor & 0xdfffffffU;
    *descriptor = (*descriptor & 0xff000fffU) | ((length & 0xfffU) << 12);
  }

  uint32_t readMacClock() { return *reinterpret_cast<volatile uint32_t*>(macClock); }

  // Queues a frame while the radio is away from the channel, sends it otherwise.
  int sendOrQueue(void* m) {
    if(chm_check_same_channel() == 0) {
      field<void*>(m, 0x20) = nullptr;
      *field<void**>(g_ic, 0x1d0) = m;
      field<void**>(g_ic, 0x1d0) = &field<void*>(m, 0x20);
      return 0;
    }
    return ppTxPkt(m);
  }

  // The hardware queue of an access category: background 5, best effort 6, video 0, voice 1.
  uint32_t queueOf(uint32_t category) {
    switch(category) {
      case 0U: return 6U;
      case 1U: return 5U;
      case 3U: return 1U;
      default: return 0U;
    }
  }

  bool txAllowed(const uint8_t* node, bool eapol) {
    const uint8_t state = node[0x18];
    return state == 0U || (state == 1U && eapol);
  }

  // EAPOL goes as best effort; the rest takes the category the SDK gives every frame of a node it
  // has not set up for QoS, which is every node: it never sets the node's QoS flag.
  uint32_t classify(const uint8_t* eh) {
    return (eh[12] == (etherTypeEapol >> 8) && eh[13] == (etherTypeEapol & 0xff)) ? 0U : 2U;
  }

  void setKey(const uint8_t* vif, void* m, uint8_t* key);

  // The user priority of an IPv4 packet, its TOS precedence; 0 for anything else.
  uint8_t userPriority(const uint8_t* eh, const uint8_t* payload, uint16_t length) {
    if(eh[12] != 0x08U || eh[13] != 0x00U || length < 2U) { return 0U; }
    return static_cast<uint8_t>(payload[1] >> 5U);
  }

  // Turns the Ethernet frame in m into an 802.11 data frame for the current node; nullptr when the
  // interface is in neither mode. The access point sends a QoS data frame to a station that
  // associated with WMM, a station's own frames go without QoS control (the SDK's QoS header path
  // stored it at address 0, so the station never had one).
  void* encap(uint8_t* vif, void* m, bool protectEapol) {
    uint8_t* const node = field<uint8_t*>(vif, 0x90);
    const int8_t mode = field<int8_t>(vif, 0xc8);
    uint8_t eh[14];
    memcpy(eh, bufferOf(m), sizeof(eh));
    bufferOf(m) += sizeof(eh);
    field<uint16_t>(m, 0x16) = static_cast<uint16_t>(field<uint16_t>(m, 0x16) - sizeof(eh));
    if(mode == 1 && (eh[0] & 1U) != 0U) { control(m, 0) |= 0x80U; }
    const bool qos = mode == 1 && (eh[0] & 1U) == 0U && (field<uint32_t>(node, 8) & nodeQos) != 0U;
    const uint8_t tid = qos ? userPriority(eh, bufferOf(m), field<uint16_t>(m, 0x16)) : nonQosTid;
    const uint16_t headerLength = qos ? 26U : 24U;
    field<uint16_t>(m, 0x14) = headerLength;

    uint8_t* llc = bufferOf(m) - 8;                // LLC/SNAP header with the frame's EtherType
    bufferOf(m) = llc;
    field<uint16_t>(m, 0x16) = static_cast<uint16_t>(field<uint16_t>(m, 0x16) + 8);
    llc[0] = 0xaa;
    llc[1] = 0xaa;
    llc[2] = 3;
    llc[3] = 0;
    llc[4] = 0;
    llc[5] = 0;
    llc[6] = eh[12];
    llc[7] = eh[13];

    // EAPOL goes in the clear but for the group key handshake (its key info's pairwise bit clear)
    // and a pairwise rekey, which the supplicant marks.
    uint8_t* key = nullptr;
    if((field<uint32_t>(node, 8) & 1U) != 0U && (field<uint32_t>(vif, 0x50) & 0x10U) != 0U && ((control(m, 0) & 0x100U) == 0U || protectEapol || (bufferOf(m)[0x0e] & 8U) == 0U)) {
      key = ieee80211_crypto_encap(vif, m);
    }

    uint8_t* const wh = bufferOf(m) - headerLength;
    bufferOf(m) = wh;
    field<uint8_t*>(m, 0x10) = wh;
    wh[0] = qos ? 0x88U : 8U;
    if(qos) {
      wh[24] = tid;                               // normal acknowledgement, no A-MSDU
      wh[25] = 0U;
    }
    wh[2] = 0;
    wh[3] = 0;
    if(mode == 0) {
      wh[1] = 1;                                  // ToDS: BSSID, source, destination
      memcpy(wh + 4, node, 6);
      memcpy(wh + 10, eh + 6, 6);
      memcpy(wh + 16, eh, 6);
    } else if(mode == 1) {
      wh[1] = 2;                                  // FromDS: destination, BSSID, source
      memcpy(wh + 4, eh, 6);
      memcpy(wh + 10, netifAddress(vif), 6);
      memcpy(wh + 16, eh + 6, 6);
    } else {
      esf_buf_recycle(m, 1);
      return nullptr;
    }
    if((control(m, 0) & 0x400000U) != 0U) { wh[1] |= 0x20U; }
    const uint16_t sequence = field<uint16_t>(node, 0x7c + 2U * tid)++;
    field<uint16_t>(wh, 22) = static_cast<uint16_t>(sequence << 4);

    if(key != nullptr) { wh[1] |= 0x40U; }
    setKey(vif, m, key);
    field<uint8_t>(field<uint32_t*>(m, 0x24), 8) = g_ic[0x7c];
    return m;
  }

  uint32_t rateControl(const uint8_t* node, void* m, uint32_t index);

  // The control words every management frame of send_mgmt() ends with.
  void finishManagement(const uint8_t* vif, const uint8_t* node, void* m) {
    const bool notStation = staVif() != vif;
    control(m, 1) &= 0xff8fffffU;
    control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
    control(m, 6) = readMacClock();
    control(m, 0) &= ~1U;
    control(m, 0) = (control(m, 0) & ~2U) | (notStation ? 2U : 0U);
    field<uint32_t>(m, 0x1c) = rateControl(node, m, notStation ? 1U : 0U);
    field<uint8_t>(field<uint32_t*>(m, 0x24), 8) = g_ic[0x7d];
  }

  // The control words of a frame the access point sends on its own (probe response, deauth).
  void finishOwn(void* m) {
    control(m, 1) &= 0xff8fffffU;
    control(m, 0) |= 0x400U;
    control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
    control(m, 6) = readMacClock();
    control(m, 0) &= ~1U;
    control(m, 0) |= 2U;
  }

  uint32_t proberespLength = 0;                   // the body ieee80211_alloc_proberesp() last asked for

  uint32_t ratesLength(uint32_t fixed, uint32_t full) {
    const int32_t count = static_cast<int32_t>(rateCount());
    return (count < 7) ? static_cast<uint32_t>(count) + fixed : full;
  }

  uint32_t xratesLength() {
    const int32_t count = static_cast<int32_t>(rateCount());
    return (count < 8) ? 0U : static_cast<uint32_t>(count) - 5U;
  }

  void setBodyLength(void* m, const uint8_t* end) {
    field<uint16_t>(m, 0x16) = static_cast<uint16_t>(end - (bufferOf(m) + field<uint16_t>(m, 0x14)));
  }

  // The key ieee80211_crypto_encap() returned, into the frame's control words; none: no hardware key.
  void setKey(const uint8_t* vif, void* m, uint8_t* key) {
    if(key == nullptr) {
      control(m, 3) &= 0xfffff0ffU;
      return;
    }
    control(m, 0) |= 0x40U;
    uint8_t index = key[0];
    if(apVif() == vif) { index |= 0x80U; }
    field<uint8_t>(field<uint32_t*>(m, 0x24), 12) = index;
    control(m, 3) = (control(m, 3) & 0xfffff0ffU) | ((*field<uint32_t*>(key, 0x98) & 0xfU) << 8);
  }

  // The element the cipher mode asks for, kept at offset as a 16-bit length and the element.
  uint8_t* addCipherElement(uint8_t* frm, uint32_t offset) {
    const uint8_t* const kept = field<const uint8_t*>(g_ic, offset);
    if(kept == nullptr) { return frm; }
    memcpy(frm, kept + 2, kept[3] + 2U);
    return frm + kept[3] + 2U;
  }

  void* buildAssocRequest(uint8_t* vif, uint8_t* node, bool reassociation) {
    uint8_t* frm = nullptr;
    const uint32_t length = keptLength(0x154) + manufacturerLength(0x170) + keptLength(0x148) + ratesLength(47U, 54U) + xratesLength() + keptLength(0x14c) + keptLength(0x140) + 92U;
    void* const m = ieee80211_getmgtframe(&frm, 24, static_cast<int>(length));
    if(m == nullptr) { return nullptr; }
    field<uint16_t>(m, 0x14) = 24;
    const uint32_t channelFlags = *field<uint32_t*>(node, 0x78);
    uint16_t capability = (g_ic[0x23e] == 0U) ? 1U : 0x11U;
    if((field<uint32_t>(g_ic, 0x1c) & 0x40000U) != 0U && (channelFlags & 0x80U) != 0U) { capability |= 0x20U; }
    if(erpChannel(channelFlags) && (field<uint32_t>(g_ic, 0x20) & 0x4000U) != 0U) { capability |= 0x400U; }
    field<uint16_t>(frm, 0) = capability;
    field<uint16_t>(frm, 2) = field<uint16_t>(node, 0x1c);
    frm += 4;
    if(reassociation) {
      memcpy(frm, node, 6);                       // the current access point
      frm += 6;
    }
    frm = addSsid(frm, g_ic + 0x21c, field<uint32_t>(g_ic, 0x218));
    frm = ieee80211_add_rates(frm, g_ic + 0x2c);
    // A fast reconnect resends the element it kept; otherwise the RSN or WPA element of the key management.
    if(field<uint32_t>(g_ic, 0x57c) != 0U && field<uint32_t>(g_ic, 0x580) == 1U && field<void*>(g_ic, 0x154) != nullptr) {
      frm = addKept(frm, 0x154);
    } else {
      const uint8_t keyManagement = g_ic[0x23d];
      if(keyManagement == 4U || keyManagement == 5U || keyManagement == 7U) { frm = addCipherElement(frm, 0x14c); }
      if(keyManagement == 2U || keyManagement == 3U || keyManagement == 6U) { frm = addCipherElement(frm, 0x148); }
    }
    frm = ieee80211_add_xrates(frm, g_ic + 0x2c);
    const bool ht = (field<uint32_t>(vif, 0x50) & 0xc0U) != 0U;
    if(ht && (field<uint32_t>(g_ic, 0x540) & 0x80000U) != 0U) { frm = ieee80211_add_htcap(frm, vif); }
    if(ht && (field<uint32_t>(g_ic, 0x540) & 0x10000000U) != 0U) { frm = ieee80211_add_htcap_vendor(frm, vif); }
    if(field<void*>(g_ic, 0x140) != nullptr) { frm = addKept(frm, 0x140); }
    frm = addManufacturer(frm, 0x170);
    setBodyLength(m, frm);
    return m;
  }

  void* buildAssocResponse(uint8_t* vif, const uint8_t* node, uint32_t status) {
    uint8_t* frm = nullptr;
    const uint32_t length = ratesLength(9U, 16U) + xratesLength() + keptLength(0x144) + manufacturerLength(0x174) + 86U + WifiSecurity::Ie::wmmParameterLength;
    void* const m = ieee80211_getmgtframe(&frm, 24, static_cast<int>(length));
    if(m == nullptr) { return nullptr; }
    field<uint16_t>(m, 0x14) = 24;
    field<uint16_t>(frm, 0) = ieee80211_getcapinfo(currentChannel());
    field<uint16_t>(frm, 2) = static_cast<uint16_t>(status);
    field<uint16_t>(frm, 4) = (status == 0U) ? field<uint16_t>(const_cast<uint8_t*>(node), 0x1a) : 0U;
    frm += 6;
    frm = ieee80211_add_rates(frm, g_ic + 0x2c);
    frm = ieee80211_add_xrates(frm, g_ic + 0x2c);
    const uint32_t ht = field<uint32_t>(const_cast<uint8_t*>(node), 8) & 0xc0U;
    if(ht == 0x40U) {
      frm = ieee80211_add_htcap(frm, vif);
      frm = ieee80211_add_htinfo(frm, vif);
    } else if(ht == 0xc0U) {
      frm = ieee80211_add_htcap_vendor(frm, vif);
      frm = ieee80211_add_htinfo_vendor(frm, vif);
    }
    if((field<uint32_t>(const_cast<uint8_t*>(node), 8) & nodeQos) != 0U) { frm = addWmmParameter(frm); }
    if(field<void*>(g_ic, 0x144) != nullptr) { frm = addKept(frm, 0x144); }
    frm = addManufacturer(frm, 0x174);
    setBodyLength(m, frm);
    return m;
  }

  // Disassociation and deauthentication: the reason. A deauthenticated node other than the access
  // point's own one is no longer authorized.
  void* buildReason(uint8_t* vif, uint8_t* node, bool deauthentication, uint32_t reason) {
    uint8_t* frm = nullptr;
    void* const m = ieee80211_getmgtframe(&frm, 24, 2);
    if(m == nullptr) { return nullptr; }
    field<uint16_t>(m, 0x14) = 24;
    field<uint16_t>(frm, 0) = static_cast<uint16_t>(reason);
    field<uint16_t>(m, 0x16) = 2;
    if(deauthentication && field<uint8_t*>(vif, 0x98) != node) { field<uint32_t>(node, 8) &= ~1U; }
    return m;
  }

  // Authentication: the sequence number in the argument's low half, the status in its high half.
  // Shared key's third frame carries the challenge back, encrypted.
  void* buildAuth(uint8_t* vif, uint32_t argument) {
    const uint16_t sequence = static_cast<uint16_t>(argument & 0xffffU);
    const uint16_t status = static_cast<uint16_t>(argument >> 16);
    const bool challenge = (sequence == 2U || sequence == 3U) && field<void*>(vif, 0x5c) != nullptr;
    const bool open = !challenge && sequence < 3U && (sequence != 1U || g_ic[0x23c] != 2U);
    const bool withChallenge = challenge && status == 0U;
    uint8_t* frm = nullptr;
    void* const m = ieee80211_getmgtframe(&frm, withChallenge ? 28 : 24, withChallenge ? 136 : 6);
    if(m == nullptr) { return nullptr; }
    field<uint16_t>(m, 0x14) = 24;
    field<uint16_t>(frm, 0) = open ? 0U : 1U;
    field<uint16_t>(frm, 2) = sequence;
    field<uint16_t>(frm, 4) = status;
    if(!withChallenge) {
      field<uint16_t>(m, 0x16) = 6;
      return m;
    }
    frm[6] = ieChallenge;
    frm[7] = 128;
    memcpy(frm + 8, field<uint8_t*>(vif, 0x5c), 128);
    bufferOf(m) += 28;
    field<uint16_t>(m, 0x16) = 136;
    uint8_t* const key = ieee80211_crypto_encap(vif, m);
    bufferOf(m) -= 24;
    field<uint8_t*>(m, 0x10) = bufferOf(m);
    setKey(vif, m, key);
    return m;
  }

  // The rate control a frame to node takes, by index; none for an unassociated node or a frame the
  // hardware sends at the basic rate (control word 0 bit 7).
  uint32_t rateControl(const uint8_t* node, void* m, uint32_t index) {
    if(node == nullptr || field<uint16_t>(const_cast<uint8_t*>(node), 0x1a) == 0U || (control(m, 0) & 0x80U) != 0U) { return 0; }
    return rc_get_trc_by_index(static_cast<int>(index & 0xffU));
  }

  // The pool a dropped probe response's buffer goes back to, by its size.
  int recycleType(uint32_t length) {
    if(length > 0x100U) { return 6; }
    return (length > 0x40U) ? 4 : 5;
  }

}  // namespace

extern "C" {

int ieee80211_output_pbuf(void* netif, void* p) {
  uint8_t* const vif = field<uint8_t*>(netif, 0x1c);
  if(field<int32_t>(vif, 0x44) != 5 || p == nullptr) { return 1; }
  const uint8_t* const eh = field<uint8_t*>(p, 4);
  uint8_t* const node = (field<int32_t>(vif, 0xc8) == 0) ? field<uint8_t*>(vif, 0x90) : cnx_node_search(eh);
  if(node == nullptr || (field<uint16_t>(node, 0x1a) == 0U && (field<uint32_t>(node, 8) & 0x20000U) != 0U)) { return 1; }
  const bool multicast = (eh[0] & 1U) != 0U;     // read now: the 802.11 header overwrites the Ethernet one
  const bool eapol = classify(eh) == 0U;
  if(!txAllowed(node, eapol)) { return 1; }
  const bool protectEapol = eapol && (field<uint8_t>(p, 13) & pbufFlagProtect) != 0U;
  field<uint8_t*>(vif, 0x90) = node;
  const uint32_t category = classify(eh);
  void* m = esf_buf_alloc(p, 1, 0);
  if(m == nullptr) {
    if(eapol) { sdkPbufFree(p); }
    return 1;
  }
  if(eapol) {
    control(m, 0) |= 0x100U;
    if(field<int32_t>(vif, 0xc8) == 0) { control(m, 4) = 8; }
  }
  m = encap(vif, m, protectEapol);
  if(m == nullptr) { return 1; }

  const bool notStation = staVif() != vif;
  control(m, 0) |= 0x200U;
  control(m, 5) = multicast ? (control(m, 5) | 1U) : (control(m, 5) & ~1U);
  control(m, 1) = (control(m, 1) & 0xff8fffffU) | ((category & 7U) << 20);
  control(m, 1) = (control(m, 1) & 0xfffffff0U) | queueOf(category);
  control(m, 6) = readMacClock();
  control(m, 0) &= ~1U;
  control(m, 0) = (control(m, 0) & ~2U) | (notStation ? 2U : 0U);
  const uint16_t aid = notStation ? field<uint16_t>(node, 0x1a) : 0U;
  field<uint32_t>(m, 0x1c) = rateControl(node, m, aid);
  setDescriptor(m);
  if((control(m, 0) & 0x100U) == 0U) { sdkPbufRef(p); }

  if((field<uint32_t>(node, 8) & 0x10U) != 0U && field<int32_t>(vif, 0xc8) == 1) {
    ieee80211_pwrsave(node, m);
    return 0;
  }
  const int result = sendOrQueue(m);
  if(result != 0) { return result; }
  field<uint32_t>(g_ic, 0x138) = *reinterpret_cast<volatile uint32_t*>(frc2Count);
  return 0;
}

void ieee80211_send_setup(uint8_t* vif, void* m, uint8_t type, int tid, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid) {
  uint8_t* node = field<uint8_t*>(vif, 0x90);
  const int8_t mode = field<int8_t>(vif, 0xc8);
  uint8_t* const wh = field<uint8_t*>(m, 0x10);
  wh[0] = type;
  if((type & 0x0cU) == 8U) {
    if(mode == 0) {
      if(node == nullptr) { node = field<uint8_t*>(vif, 0x94); }
      wh[1] = 1;
      memcpy(wh + 4, bssid, 6);
      memcpy(wh + 10, sa, 6);
      memcpy(wh + 16, da, 6);
    } else if(mode == 1) {
      wh[1] = 2;
      memcpy(wh + 4, da, 6);
      memcpy(wh + 10, bssid, 6);
      memcpy(wh + 16, sa, 6);
    }
  } else {
    if(mode == 0 && node == nullptr) { node = field<uint8_t*>(vif, 0x94); }
    wh[1] = 0;
    memcpy(wh + 4, da, 6);
    memcpy(wh + 10, sa, 6);
    memcpy(wh + 16, bssid, 6);
  }
  wh[2] = 0;
  wh[3] = 0;
  if(node != nullptr) {
    uint16_t& counter = field<uint16_t>(node, 0x7c + 2U * static_cast<uint32_t>(tid));
    field<uint16_t>(wh, 22) = static_cast<uint16_t>(counter << 4);
    ++counter;
  }
  if((da[0] & 1U) != 0U) { control(m, 0) |= 0x10080U; }
  field<uint8_t>(field<uint32_t*>(m, 0x24), 8) = g_ic[0x7d];
}

int ieee80211_mgmt_output(uint8_t* vif, void* m, uint8_t type) {
  uint8_t* const node = field<uint8_t*>(vif, 0x90);
  if(node == nullptr || field<void*>(vif, 0) == nullptr) { return 1; }
  setDescriptor(m);
  const uint8_t* const own = netifAddress(vif);
  if(field<int32_t>(vif, 0xc8) == 0) {
    ieee80211_send_setup(vif, m, type, 0x10, own, node, node);
  } else {
    const uint8_t* const da = ((field<uint16_t>(node, 0x1a) & 0x3fffU) == 0U) ? vif + 0x48 : node;
    ieee80211_send_setup(vif, m, type, 0x10, own, da, own);
  }
  if((control(m, 0) & 0x40U) != 0U) { field<uint8_t*>(m, 0x10)[1] |= 0x40U; }
  return sendOrQueue(m);
}

void ieee80211_tx_mgt_cb() {}

int ieee80211_send_nulldata(uint8_t* vif) {
  uint8_t* const node = field<uint8_t*>(vif, 0x90);
  if(field<void*>(vif, 0) == nullptr || node == nullptr) { return 1; }
  const uint32_t flags = field<uint32_t>(node, 8);
  const uint16_t header = ((flags & 0x42U) != 0U) ? 26U : 24U;
  uint8_t* body = nullptr;
  void* const m = ieee80211_getmgtframe(&body, header, 0);
  if(m == nullptr) { return 1; }
  field<uint16_t>(m, 0x14) = header;
  uint8_t* const wh = field<uint8_t*>(m, 0x10);
  if((flags & 2U) == 0U) {
    ieee80211_send_setup(vif, m, 0x48, 0x10, netifAddress(vif), vif + 0x48, node);
  } else {
    ieee80211_send_setup(vif, m, 0xc8, 0, netifAddress(vif), vif + 0x48, node);
    wh[24] = (node[0x67] != 0U) ? 0x20U : 0U;
    wh[25] = 0;
  }
  if((field<uint32_t>(node, 8) & 0x10U) != 0U) { wh[1] |= 0x10U; }
  const bool notStation = staVif() != vif;
  const uint16_t aid = notStation ? field<uint16_t>(node, 0x1a) : 0U;
  control(m, 1) = (control(m, 1) & 0xff8fffffU) | 0x200000U;
  control(m, 1) &= 0xfffffff0U;
  control(m, 6) = readMacClock();
  control(m, 0) &= ~1U;
  control(m, 0) = (control(m, 0) & ~2U) | (notStation ? 2U : 0U);
  field<uint32_t>(m, 0x1c) = rateControl(node, m, aid);
  return sendOrQueue(m);
}

uint8_t* ieee80211_add_rates(uint8_t* frm, const uint8_t* rates) {
  const int32_t count = static_cast<int32_t>(rateCount());
  const int32_t length = (count < 8) ? count + 1 : 8;
  if(length > 0) {
    frm[0] = ieRates;
    frm[1] = static_cast<uint8_t>(length);
    memcpy(frm + 2, rates + g_ic[0x1fc] + 1, static_cast<size_t>(length));
    frm += length + 2;
  }
  return frm;
}

uint8_t* ieee80211_add_xrates(uint8_t* frm, const uint8_t* rates) {
  const int32_t count = static_cast<int32_t>(rateCount());
  if(count > 7) {
    frm[0] = ieXrates;
    frm[1] = static_cast<uint8_t>(count - 7);
    memcpy(frm + 2, rates + g_ic[0x1fc] + 9, static_cast<size_t>(count - 7));
    frm += count - 5;
  }
  return frm;
}

int ieee80211_send_probereq(void* unused, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid, const uint8_t* ssid, uint32_t ssidLength, uint8_t queueBit) {
  (void)unused;
  uint8_t* const vif = staVif();
  const int32_t count = static_cast<int32_t>(rateCount());
  const uint32_t rates = (count < 7) ? static_cast<uint32_t>(count) + 37U : 44U;
  const uint32_t xrates = (count < 8) ? 0U : static_cast<uint32_t>(count) - 5U;
  const uint32_t simplePair = (simplePairState() == 1) ? 11U : 0U;
  uint8_t* frm = nullptr;
  void* const m = ieee80211_getmgtframe(&frm, 24, static_cast<int>(rates + xrates + keptLength(0x13c) + keptLength(0x150) + manufacturerLength(0x168) + simplePair));
  if(m == nullptr) {
    static const char noBuffer[] = "no buf for probe, ie len %d\n";
    sdkPrintf(noBuffer, static_cast<int>(keptLength(0x13c)));
    return 1;
  }
  field<uint16_t>(m, 0x14) = 24;
  frm = addSsid(frm, ssid, ssidLength);
  frm = ieee80211_add_rates(frm, g_ic + 0x2c);
  frm = ieee80211_add_xrates(frm, g_ic + 0x2c);
  if(field<void*>(g_ic, 0x13c) != nullptr) { frm = addKept(frm, 0x13c); }
  if(field<void*>(g_ic, 0x150) != nullptr) { frm = addKept(frm, 0x150); }
  frm = addManufacturer(frm, 0x168);
  if(simplePair != 0U) { frm = ieee80211_add_ie_vendor_esp_simple_pair(frm, 0U, 0U, 0U, 1U, nullptr, 0U); }
  field<uint16_t>(m, 0x16) = static_cast<uint16_t>(frm - (bufferOf(m) + field<uint16_t>(m, 0x14)));
  setDescriptor(m);
  ieee80211_send_setup(vif, m, 0x40, 0x10, sa, da, bssid);
  control(m, 1) &= 0xff8fffffU;
  control(m, 0) |= 0x400U;
  control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
  control(m, 6) = readMacClock();
  control(m, 0) &= ~1U;
  control(m, 0) &= ~2U;
  field<uint32_t>(m, 0x1c) = ((control(m, 0) & 0x80U) == 0U) ? rc_get_trc_by_index(0) : 0U;
  field<uint8_t>(field<uint32_t*>(m, 0x24), 8) = g_ic[0x7d];
  control(m, 4) = 1U << (queueBit & 0x1fU);
  ppTxPkt(m);
  return 0;
}

uint16_t ieee80211_getcapinfo(const uint8_t* channel) {
  uint8_t* const ap = apVif();
  const uint32_t flags = field<uint32_t>(ap, 0x50);
  const uint32_t channelFlags = field<uint32_t>(const_cast<uint8_t*>(channel), 0);
  uint16_t capability = (field<int32_t>(ap, 0xc8) == 1) ? 1U : 0U;
  if((flags & 0x10U) != 0U) { capability |= 0x10U; }
  if((flags & 0x40000U) != 0U && (channelFlags & 0x80U) != 0U) { capability |= 0x20U; }
  if((flags & 0x400U) != 0U) { capability |= 0x400U; }
  if((channelFlags & 0x100U) != 0U && (flags & 0x40000000U) != 0U) { capability |= 0x100U; }
  return capability;
}

int net80211_send_mgmt(uint8_t* vif, int subtype, uint32_t argument) {
  uint8_t* const node = field<uint8_t*>(vif, 0x90);
  if(node == nullptr) { return 1; }
  void* m = nullptr;
  switch(subtype) {
    case 0x00:
    case 0x20:
      m = buildAssocRequest(vif, node, subtype == 0x20);
      break;
    case 0x10:
    case 0x30:
      m = buildAssocResponse(vif, node, argument);
      break;
    case 0xa0:
    case 0xc0:
      m = buildReason(vif, node, subtype == 0xc0, argument);
      break;
    case 0xb0:
      m = buildAuth(vif, argument);
      break;
    default:
      break;
  }
  if(m == nullptr) { return 1; }
  finishManagement(vif, node, m);
  return ieee80211_mgmt_output(vif, m, static_cast<uint8_t>(subtype));
}

void* ieee80211_alloc_proberesp(uint8_t* vif, int legacy) {
  uint8_t* const channel = currentChannel();
  field<uint8_t*>(vif, 0xd4) = channel;
  const int32_t count = static_cast<int32_t>(rateCount());
  const uint32_t rates = (count < 7) ? static_cast<uint32_t>(count) + 3U : 10U;
  const uint32_t xrates = (count < 8) ? 0U : static_cast<uint32_t>(count) - 5U;
  const uint32_t channelSwitch = (g_ic[0x208] == 1U) ? 5U : 0U;
  const uint32_t simplePair = (simplePairState() == 7) ? 11U : 0U;
  proberespLength = manufacturerLength(0x16c) + simplePair + keptLength(0x140) + field<uint32_t>(g_ic, 0x2bc) + rates + channelSwitch + xrates + 144U + WifiSecurity::Ie::wmmParameterLength;
  uint8_t* frm = nullptr;
  void* const m = ieee80211_getmgtframe(&frm, 24, static_cast<int>(proberespLength));
  if(m == nullptr) { return nullptr; }
  field<uint16_t>(m, 0x14) = 24;
  memset(frm, 0, 8);                            // timestamp, the hardware fills it in
  field<uint16_t>(frm, 8) = field<uint16_t>(g_ic, 0x578);
  field<uint16_t>(frm, 10) = ieee80211_getcapinfo(channel);
  frm += 12;
  frm = addSsid(frm, g_ic + 0x2c0, field<uint32_t>(g_ic, 0x2bc));
  frm = ieee80211_add_rates(frm, g_ic + 0x2c);
  if((~field<uint32_t>(channel, 0) & 0x880U) != 0U) {
    frm[0] = ieDsParams;
    frm[1] = 1;
    frm[2] = ieee80211_chan2ieee(channel);
    frm += 3;
  }
  if(g_ic[0x208] == 1U && g_ic[0x209] != 0U) { frm = addChannelSwitch(frm); }
  frm = ieee80211_add_countryie(frm, g_ic);
  frm = ieee80211_add_xrates(frm, g_ic + 0x2c);
  frm = addFreqAnnouncement(frm);
  frm = addVifElements(frm, vif);
  if(((field<uint32_t>(field<uint8_t*>(vif, 0xd4), 0) >> 16) & 7U) != 0U && legacy != 1 && (field<uint32_t>(vif, 0x50) & 0xc0U) != 0U) {
    frm = ieee80211_add_htcap(frm, vif);
    frm = ieee80211_add_htinfo(frm, vif);
  }
  frm = addWmmParameter(frm);
  if(field<void*>(g_ic, 0x140) != nullptr) { frm = addKept(frm, 0x140); }
  frm = addManufacturer(frm, 0x16c);
  if(simplePair != 0U) { frm = ieee80211_add_ie_vendor_esp_simple_pair(frm, 1U, 0U, 0U, 0U, nullptr, 0U); }
  field<uint16_t>(m, 0x16) = static_cast<uint16_t>(frm - bufferOf(m) - 24);
  return m;
}

int ieee80211_send_proberesp(uint8_t* vif, const uint8_t* da, int legacy) {
  void* const m = ieee80211_alloc_proberesp(vif, legacy);
  if(m == nullptr) { return 1; }
  setDescriptor(m);
  const uint8_t* const own = netifAddress(vif);
  ieee80211_send_setup(vif, m, 0x50, 0x10, own, da, own);
  uint8_t* const node = field<uint8_t*>(vif, 0x90);
  finishOwn(m);
  control(m, 0) |= 0x80000000U;
  field<uint32_t>(m, 0x1c) = rateControl(node, m, (node == nullptr) ? 0U : field<uint16_t>(node, 0x1a));
  if(chm_check_same_channel() == 0) {           // off the channel a probe response is stale: drop it
    esf_buf_recycle(m, recycleType(proberespLength));
    return 0;
  }
  return ppTxPkt(m);
}

void* ieee80211_alloc_deauth(const uint8_t* vif, const uint8_t* da, int reason) {
  (void)vif;
  (void)da;
  uint8_t* frm = nullptr;
  void* const m = ieee80211_getmgtframe(&frm, 24, 2);
  if(m == nullptr) { return nullptr; }
  field<uint16_t>(frm, 0) = static_cast<uint16_t>(reason);
  field<uint16_t>(m, 0x14) = 24;
  field<uint16_t>(m, 0x16) = static_cast<uint16_t>(frm + 2 - bufferOf(m) - 24);
  return m;
}

int ieee80211_send_deauth(uint8_t* vif, const uint8_t* da, int reason) {
  void* const m = ieee80211_alloc_deauth(vif, da, reason);
  if(m == nullptr) { return 1; }
  setDescriptor(m);
  const uint8_t* const own = netifAddress(vif);
  ieee80211_send_setup(vif, m, 0xc0, 0x10, own, da, own);
  uint8_t* const node = field<uint8_t*>(vif, 0x90);
  finishOwn(m);
  field<uint32_t>(m, 0x1c) = rateControl(node, m, (node == nullptr) ? 0U : field<uint16_t>(node, 0x1a));
  return sendOrQueue(m);
}

// wifi_send_pkt_freedom(): a raw data frame, beacon or probe; -4 busy, -3 bad length, -2 a frame
// of another kind, -1 no buffer.
int ieee80211_freedom_output(const uint8_t* vif, const uint8_t* frame, uint32_t length, int sequence) {
  if(g_ic[0x1ff] == 0U) { return -4; }
  if(frame == nullptr || length < 24U || static_cast<int32_t>(length) > 0x578) { return -3; }
  const uint8_t type = frame[0] & 0x0cU;
  const uint8_t subtype = frame[0] & 0xf0U;
  const bool allowed = (frame[1] & 0x40U) == 0U && (type == 8U || (type == 0U && (subtype == 0x80U || subtype == 0x40U || subtype == 0x50U)));
  if(!allowed) { return -2; }
  uint8_t* frm = nullptr;
  void* const m = ieee80211_getmgtframe(&frm, 0, static_cast<int>(length));
  if(m == nullptr) { return -1; }
  memcpy(frm, frame, length);
  field<uint16_t>(m, 0x14) = 24;
  field<uint16_t>(m, 0x16) = static_cast<uint16_t>(frm + length - bufferOf(m) - 24);
  {
    volatile uint32_t* const descriptor = field<uint32_t*>(m, 4);
    *descriptor = (*descriptor & 0x7fffffffU) | 0x80000000U;
    *descriptor = (*descriptor & 0xbfffffffU) | 0x40000000U;
    *descriptor = *descriptor & 0xdfffffffU;
    *descriptor = (*descriptor & 0xff000fffU) | ((static_cast<uint32_t>(frm + length - bufferOf(m)) & 0xfffU) << 12);
  }
  uint8_t* node = nullptr;
  if(vif == staVif()) {
    node = field<uint8_t*>(staVif(), 0x94);
  } else if(vif == apVif()) {
    node = field<uint8_t*>(apVif(), 0x98);
  }
  if(sequence != 0 && node != nullptr) {
    field<uint16_t>(frm, 22) = static_cast<uint16_t>((field<uint16_t>(node, 0x9c) - 1U) * 16U);
    ++field<uint16_t>(node, 0x9c);
  }
  if((frm[4] & 1U) != 0U) { control(m, 0) |= 0x10080U; }
  field<uint8_t>(field<uint32_t*>(m, 0x24), 8) = g_ic[0x7d];
  control(m, 1) &= 0xff8fffffU;
  control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
  field<uint32_t>(field<uint32_t*>(m, 0x24), 0x18) = readMacClock();
  control(m, 1) = (control(m, 1) & 0x007fffffU) | (static_cast<uint32_t>(field<uint16_t>(frm, 2)) << 23);
  control(m, 0) &= ~1U;
  control(m, 0) = (control(m, 0) & ~2U) | ((staVif() != vif) ? 2U : 0U);
  control(m, 4) = 0x100;
  field<uint32_t>(m, 0x1c) = 0;
  g_ic[0x1ff] = 0;
  return ppTxPkt(m);
}

}  // extern "C"

namespace {

  // The beacon body into frm, and where its variable parts are into offsets (0x34 bytes).
  void beaconConstruct(void* m, uint8_t* frm, uint8_t* offsets, uint8_t* vif) {
    uint8_t* const channel = currentChannel();
    field<uint8_t*>(vif, 0xd4) = channel;
    memset(offsets, 0, 0x34);
    memset(frm, 0, 8);
    field<uint16_t>(frm, 8) = field<uint16_t>(g_ic, 0x578);
    field<uint8_t*>(offsets, 4) = frm + 10;
    field<uint16_t>(frm, 10) = ieee80211_getcapinfo(channel);
    frm[12] = ieEssid;
    if((field<uint32_t>(g_ic, 0x1c) & 0x8000000U) == 0U) {
      const uint32_t length = field<uint32_t>(g_ic, 0x2bc);
      frm[13] = static_cast<uint8_t>(length);
      if(g_ic[0x343] == 1U) {                     // hidden: the SSID's length, zeros for its bytes
        memset(frm + 14, 0, length);
      } else {
        memcpy(frm + 14, g_ic + 0x2c0, length);
      }
      frm += length + 14;
    } else {
      frm[13] = 0;
      frm += 14;
    }
    frm = ieee80211_add_rates(frm, g_ic + 0x2c);
    if((~field<uint32_t>(channel, 0) & 0x880U) != 0U) {
      frm[0] = ieDsParams;
      frm[1] = 1;
      frm[2] = ieee80211_chan2ieee(channel);
      frm += 3;
    }
    field<uint8_t*>(offsets, 0x0c) = frm;
    if(field<int32_t>(vif, 0xc8) == 1) {
      frm[0] = ieTim;                             // DTIM count 0, period 2, empty bitmap
      frm[1] = 4;
      frm[2] = 0;
      frm[3] = 2;
      frm[4] = 0;
      frm[5] = 0;
      field<uint16_t>(offsets, 0x18) = 1;
      frm += 6;
    }
    field<uint8_t*>(offsets, 0x14) = frm;
    if(g_ic[0x208] == 1U && g_ic[0x209] != 0U) { frm = addChannelSwitch(frm); }
    frm = ieee80211_add_countryie(frm, g_ic);
    if(erpChannel(field<uint32_t>(channel, 0))) {
      field<uint8_t*>(offsets, 0x1c) = frm;
      frm = addErp(frm, g_ic);
    }
    frm = ieee80211_add_xrates(frm, g_ic + 0x2c);
    field<uint8_t*>(offsets, 0x30) = frm;
    frm = addFreqAnnouncement(frm);
    frm = addManufacturer(frm, 0x164);
    frm = addVifElements(frm, vif);
    if(((field<uint32_t>(field<uint8_t*>(vif, 0xd4), 0) >> 16) & 7U) != 0U) {
      frm = ieee80211_add_htcap(frm, vif);
      field<uint8_t*>(offsets, 0x20) = frm;
      frm = ieee80211_add_htinfo(frm, vif);
    }
    frm = addWmmParameter(frm);
    if(simplePairState() == 7) { frm = ieee80211_add_ie_vendor_esp_simple_pair(frm, 1U, 0U, 0U, 0U, nullptr, 0U); }
    field<uint16_t>(offsets, 0x1a) = static_cast<uint16_t>(frm - field<uint8_t*>(offsets, 0x14));
    field<uint16_t>(m, 0x16) = static_cast<uint16_t>(frm - (bufferOf(m) + field<uint16_t>(m, 0x14)));
  }

}  // namespace

extern "C" void* ieee80211_beacon_alloc(uint8_t* vif, uint8_t* offsets) {
  const int32_t count = static_cast<int32_t>(rateCount());
  const uint32_t rates = (count < 7) ? static_cast<uint32_t>(count) + 3U : 10U;
  const uint32_t xrates = (count < 8) ? 0U : static_cast<uint32_t>(count) - 5U;
  const uint32_t channelSwitch = (g_ic[0x208] == 1U && g_ic[0x209] != 0U) ? 5U : 0U;
  const uint32_t simplePair = (simplePairState() == 7) ? 11U : 0U;
  const uint32_t length = simplePair + channelSwitch + field<uint32_t>(g_ic, 0x2bc) + rates + xrates + manufacturerLength(0x164) + 163U + WifiSecurity::Ie::wmmParameterLength;
  uint8_t* frm = nullptr;
  void* const m = ieee80211_getmgtframe(&frm, 24, static_cast<int>(length));
  if(m == nullptr) { return nullptr; }
  field<uint16_t>(m, 0x14) = 24;
  beaconConstruct(m, frm, offsets, vif);
  setDescriptor(m);
  field<uint8_t*>(vif, 0x90) = field<uint8_t*>(vif, 0x98);
  uint8_t broadcast[6];
  uint8_t own[6];
  memcpy(broadcast, ethbroadcast, sizeof(broadcast));
  wifi_get_macaddr(SOFTAP_IF, own);
  ieee80211_send_setup(vif, m, 0x80, 0x10, own, broadcast, own);
  control(m, 1) &= 0xff8fffffU;
  control(m, 0) |= 0x20000000U;
  control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
  control(m, 6) = readMacClock();
  control(m, 0) &= ~1U;
  control(m, 0) |= 2U;
  field<uint32_t>(m, 0x1c) = 0;
  control(m, 4) = 0x10;
  control(m, 0) |= 0x400U;
  return m;
}

#endif  // ARDUINO_ARCH_ESP8266
