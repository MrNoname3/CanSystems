#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211.o, ieee80211_ets.o, ieee80211_phy.o and ieee80211_regdomain.o,
// in source: every global they define is defined here, so the linker never pulls those members
// in, and one left out fails the link as a duplicate (ieee80211_getmgtframe is
// wifiSecurityEsp8266.cpp's, in front of net80211_getmgtframe). This is the 802.11 layer's state
// (g_ic), its channel table, the attach sequence, the virtual interfaces of each operating mode,
// the management frame allocator, the rate table of the PHY mode and the regulatory domain. Offsets and signatures
// are those of NONOSDK22x_190703 (wifiSecurityOutput.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "wifiSecurityIeee80211 replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

  // Layouts used below, besides those wifiSecurityOutput.cpp lists: g_ic + 0x10 / + 0x14 -> the
  // station's and the soft AP's interface (0x2a0 bytes, + 0x94 / + 0x98 its own node of 0x118
  // bytes, + 0x9c in that node the sequence number), + 0x28 the beacon interval, + 0x80 the
  // number of channels and + 0x84 their records of 12 bytes (+ 0 flags, + 4 the frequency, + 6
  // the IEEE number, + 7 the regulatory power, + 9 the power), + 0x158 / + 0x164 ... + 0x178 /
  // + 0x1e0 the user elements, + 0x1ec / + 0x1ff the raw frame callback and its done flag,
  // + 0x2c the rate set (its length, then the rates), + 0x7c ... + 0x7f the PHY's rate limits,
  // + 0x130 the configured country (two letters, the environment, the first channel, the number
  // of channels, the policy: 0 the access point's, 1 the configured one), + 0x1f9 / + 0x1fa /
  // + 0x1fe the rate references, + 0x1fc / + 0x1fd the first and last rate of the PHY mode's
  // table, + 0x200 the regulatory state, + 0x540 / + 0x550 the HT state and the PHY mode; a node
  // + 0x10c the access point's country, as the configured one, valid when its first channel is set.
  constexpr size_t channelCount = 14U;
  constexpr uint32_t channelFlags = 0x83U;        // 2 GHz, CCK and OFDM
  constexpr size_t vifSize = 0x2a0U;
  constexpr size_t nodeSize = 0x118U;
  constexpr uint32_t freedomCallbackId = 8U;
  constexpr uint8_t phyModeB = 1U;
  constexpr uint8_t countryAuto = 0U;
  constexpr uint8_t countryConfigured = 1U;
  constexpr uint32_t vifRunning = 5U;
  // The rates of each PHY mode, in the order the SDK's tables hold them.
  alignas(4) const uint8_t rates11b[] PROGMEM = { 0x8bU, 0x96U, 0x82U, 0x84U };
  alignas(4) const uint8_t rates11g[] PROGMEM = { 0x8bU, 0x96U, 0x82U, 0x84U, 0x0cU, 0x18U, 0x30U, 0x60U, 0x6cU, 0x12U, 0x24U, 0x48U };
  volatile uint32_t* const randomRegister = reinterpret_cast<volatile uint32_t*>(0x3ff20e44U);

  alignas(4) const char sourceFile[] PROGMEM = "wifiSecurityIeee80211.cpp";
  alignas(4) const char modeText[] PROGMEM = "mode : ";
  alignas(4) const char nullText[] PROGMEM = "null";
  alignas(4) const char stationText[] PROGMEM = "sta";
  alignas(4) const char accessPointText[] PROGMEM = "softAP";
  alignas(4) const char bothText[] PROGMEM = " + ";
  alignas(4) const char addressText[] PROGMEM = "(%02x:%02x:%02x:%02x:%02x:%02x)";
  alignas(4) const char newlineText[] PROGMEM = "\n";

  template<typename T>
  T& field(void* base, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset); }

} // namespace

extern "C" {

extern uint8_t info[];                          // + 0x18 the soft AP's address, + 0x1e the station's
extern uint8_t ethbroadcast[6] asm("ethbroadcast");   // the glue's symbol: lwIP 2's cc.h renames the plain name
extern uint32_t adc_rand_noise;

int sdkPrintf(const char* format, ...) asm("os_printf_plus");
void* pvPortZalloc(size_t size, const char* file, int line);
void* esf_buf_alloc(void* p, int type, int size);
uint32_t roundup2(uint32_t value, uint32_t multiple);   // the ROM's
int ppRegisterTxCallback(void (*callback)(void* m), int id);
void ieee80211_crypto_attach(uint8_t* ic);
void ieee80211_proto_attach(uint8_t* ic);
void ieee80211_ht_attach(uint8_t* ic);
void chm_init(uint8_t* ic);
void ieee80211_scan_attach(uint8_t* ic);
int ieee80211_action_vendor_spec_attach();
void ieee80211_rfid_locp_recv_reset();

uint8_t g_ic[1704] __attribute__((aligned(4)));
// The operation capabilities, in flash: the SDK reads them with word loads.
extern const uint32_t ieee80211_opcap[2];
alignas(4) const uint32_t ieee80211_opcap[2] PROGMEM = { 1U, 0x400U };

int ieee80211_mhz2ieee(uint32_t frequency, uint32_t flags);
void ieee80211_regdomain_attach(uint8_t* ic);

namespace {

  // The 2.4 GHz channels 1 to 14, their IEEE numbers and power limits where none are set yet.
  void chanInit(uint8_t* ic) {
    field<uint32_t>(ic, 0x80) = channelCount;
    for(size_t i = 0U; i < field<uint32_t>(ic, 0x80); ++i) {
      uint8_t* const channel = ic + 0x84U + (12U * i);
      field<uint32_t>(channel, 0) = channelFlags;
      if(i < channelCount) { field<uint16_t>(channel, 4) = static_cast<uint16_t>((i == channelCount - 1U) ? 2484U : 2412U + (5U * i)); }
      if(channel[6] == 0U) { channel[6] = static_cast<uint8_t>(ieee80211_mhz2ieee(field<uint16_t>(channel, 4), channelFlags)); }
      if(channel[7] == 0U) { channel[7] = static_cast<uint8_t>(static_cast<int8_t>(channel[9]) * 2); }
    }
  }

  // A virtual interface of this mode (0 station, 1 soft AP) and its own node, which starts out
  // with the broadcast address. Returns null, with nothing allocated, when memory runs out.
  uint8_t* newVif(uint32_t mode, size_t nodeOffset, int vifLine, int nodeLine, int freeLine) {
    uint8_t* const vif = static_cast<uint8_t*>(pvPortZalloc(vifSize, sourceFile, vifLine));
    if(vif == nullptr) { return nullptr; }
    field<uint32_t>(vif, 0xc8) = mode;
    if(mode == 0U) { field<uint32_t>(vif, 0x44) = 0U; }
    uint8_t* const node = static_cast<uint8_t*>(pvPortZalloc(nodeSize, sourceFile, nodeLine));
    if(node == nullptr) {
      vPortFree(vif, sourceFile, freeLine);
      return nullptr;
    }
    field<uint8_t*>(vif, nodeOffset) = node;
    memcpy(node, ethbroadcast, 6U);
    return vif;
  }

  void freeVif(size_t slot, size_t nodeOffset, int line) {
    uint8_t*& vif = field<uint8_t*>(g_ic, slot);
    if(vif == nullptr) { return; }
    vPortFree(field<uint8_t*>(vif, nodeOffset), sourceFile, line);
    vPortFree(vif, sourceFile, line + 1);
    vif = nullptr;
  }

  void printAddress(const uint8_t* address) { sdkPrintf(addressText, address[0], address[1], address[2], address[3], address[4], address[5]); }

} // namespace

// A management frame's buffer, `headroom` bytes for the header and `length` for the body, from
// the pool its size falls in; `*body` is where the body goes.
void* net80211_getmgtframe(uint8_t** body, int headroom, int length) {
  const uint32_t size = roundup2(static_cast<uint32_t>(headroom + length), 4U);
  int type = 5;                                   // up to 64 bytes
  if(size > 256U) {
    type = 6;
  } else if(size >= 65U) {
    type = 4;
  }
  uint8_t* const m = static_cast<uint8_t*>(esf_buf_alloc(nullptr, type, static_cast<int>(size)));
  if(m != nullptr) {
    uint8_t* const buffer = reinterpret_cast<uint8_t*>(reinterpret_cast<uint32_t* const*>(m + 4)[0][1]);
    *body = buffer + headroom;
  }
  return m;
}

int ieee80211_mhz2ieee(uint32_t frequency, uint32_t flags) {
  if(frequency == 2484U) { return 14; }
  if(frequency <= 2483U) { return (static_cast<int>(frequency) - 2407) / 5; }
  if((flags & 0x80U) != 0U) { return static_cast<int>((frequency - 2512U) / 20U) + 15; }
  return -1;
}

uint32_t ieee80211_ieee2mhz(uint32_t ieee, uint32_t flags) {
  if(ieee == 14U) { return 2484U; }
  if(ieee <= 13U) { return (5U * ieee) + 2407U; }
  if(((flags & 0x80U) != 0U) || (ieee <= 26U)) { return (5U * ieee) + 2212U; }
  return (5U * ieee) + 5000U;
}

uint32_t ieee80211_chan2ieee(const uint8_t* channel) {
  if(channel == nullptr) { return 0U; }
  if(channel == reinterpret_cast<const uint8_t*>(0xffffU)) { return 0xffffU; }   // "any channel"
  return channel[6];
}

uint8_t* ieee80211_find_channel(uint8_t* ic, uint32_t frequency, uint32_t flags) {
  for(int32_t i = 0; i < field<int32_t>(ic, 0x80); ++i) {
    uint8_t* const channel = ic + 0x84 + (12 * i);
    if((field<uint16_t>(channel, 4) == frequency) && ((field<uint32_t>(channel, 0) & flags) != 0U)) { return channel; }
  }
  return nullptr;
}

uint8_t* ieee80211_find_channel_byieee(uint8_t* ic, uint32_t ieee, uint32_t flags) {
  for(int32_t i = 0; i < field<int32_t>(ic, 0x80); ++i) {
    uint8_t* const channel = ic + 0x84 + (12 * i);
    if((channel[6] == ieee) && ((field<uint32_t>(channel, 0) & flags) != 0U)) { return channel; }
  }
  return nullptr;
}

void ieee80211_rate_ref_init() {
  g_ic[0x1fa] = 0U;
  g_ic[0x1fe] = 0U;
  g_ic[0x1f9] = 1U;
}

// Sent: tells the raw frame sender's callback whether the frame left (0) or not (1).
void ieee80211_freedom_inside_cb(void* m) {
  g_ic[0x1ff] = 1U;
  using Done = void (*)(int failed);
  const Done done = field<Done>(g_ic, 0x1ec);
  if(m == nullptr) { return; }
  const uint8_t* const status = field<uint8_t*>(static_cast<uint8_t*>(m), 0x24);
  if((status != nullptr) && (done != nullptr)) { done((status[15] != 1U) ? 1 : 0); }
}

void ieee80211_freedom_init() {
  g_ic[0x1ff] = 1U;
  field<uint32_t>(g_ic, 0x1ec) = 0U;
  (void)ppRegisterTxCallback(ieee80211_freedom_inside_cb, freedomCallbackId);
}

void ieee80211_user_ie_init() {
  for(size_t offset = 0x164U; offset <= 0x178U; offset += 4U) { field<uint32_t>(g_ic, offset) = 0U; }
  field<uint32_t>(g_ic, 0x1e0) = 0U;
}

void ieee80211_ifattach(uint8_t* ic) {
  ieee80211_regdomain_attach(ic);
  chanInit(ic);
  ic[0x200] = 0U;
  field<uint16_t>(ic, 0x28) = 100U;
  ieee80211_crypto_attach(ic);
  ieee80211_proto_attach(ic);
  field<uint32_t>(ic, 0x540) = 0U;
  if(field<uint32_t>(ic, 0x550) == 3U) { ieee80211_ht_attach(ic); }
  chm_init(g_ic);
  ieee80211_rate_ref_init();
  ieee80211_scan_attach(ic);
  (void)ieee80211_action_vendor_spec_attach();
  field<uint32_t>(g_ic, 0x158) = 0U;
  ieee80211_user_ie_init();
  ieee80211_freedom_init();
  ieee80211_rfid_locp_recv_reset();
}

// The hardware random number generator, mixed with the radio's noise.
uint32_t esp_random() { return adc_rand_noise ^ *randomRegister; }

namespace {

  // The station interface of modes 1 and 3, its first sequence number never 0; false when memory
  // runs out.
  bool setStationMode(uint32_t mode) {
    sdkPrintf(stationText);
    printAddress(info + 0x1e);
    bool ok = true;
    if(field<uint8_t*>(g_ic, 0x10) == nullptr) {
      uint8_t* const vif = newVif(0U, 0x94, 569, 575, 584);
      field<uint8_t*>(g_ic, 0x10) = vif;
      if(vif == nullptr) {
        ok = false;
      } else {
        uint8_t* const node = field<uint8_t*>(vif, 0x94);
        do {
          field<uint16_t>(node, 0x9c) = static_cast<uint16_t>(esp_random() & 0xfffU);
        } while(field<uint16_t>(node, 0x9c) == 0U);
      }
    }
    if(mode == 1U) {
      freeVif(0x14, 0x98, 594);
    } else {
      sdkPrintf(bothText);
    }
    return ok;
  }

  // The soft AP interface of modes 2 and 3; false when memory runs out.
  bool setAccessPointMode(uint32_t mode) {
    sdkPrintf(accessPointText);
    printAddress(info + 0x18);
    bool ok = true;
    if(field<uint8_t*>(g_ic, 0x14) == nullptr) {
      uint8_t* const vif = newVif(1U, 0x98, 607, 613, 619);
      field<uint8_t*>(g_ic, 0x14) = vif;
      if(vif == nullptr) { ok = false; }
    }
    if(mode == 2U) { freeVif(0x10, 0x94, 630); }
    return ok;
  }

} // namespace

// The interfaces of operating mode `mode` (0 none, 1 station, 2 soft AP, 3 both): those the mode
// has are allocated if they are not yet, the other one is freed. Returns 0 when memory runs out;
// a mode past 3 changes nothing.
int wifi_mode_set(uint32_t mode) {
  sdkPrintf(modeText);
  int ok = 1;
  if(mode == 0U) {
    sdkPrintf(nullText);
  } else if(mode <= 3U) {
    if(mode != 2U && !setStationMode(mode)) { ok = 0; }
    if(mode != 1U && !setAccessPointMode(mode)) { ok = 0; }
  }
  sdkPrintf(newlineText);
  return ok;
}

void ieee80211_setup_ratetable(uint32_t mode) {
  const bool b = mode == phyModeB;
  const uint8_t* const rates = b ? rates11b : rates11g;
  const size_t count = b ? sizeof(rates11b) : sizeof(rates11g);
  g_ic[0x1fc] = 0U;
  g_ic[0x1fd] = static_cast<uint8_t>(count - 1U);
  g_ic[0x2c] = static_cast<uint8_t>(count);
  for(size_t i = 0U; i < count; ++i) { g_ic[0x2d + i] = pgm_read_byte(rates + i); }
}

void ieee80211_phy_init(uint32_t mode) {
  ieee80211_setup_ratetable(mode);
  g_ic[0x7d] = 0U;
  g_ic[0x7e] = 0U;
  g_ic[0x7f] = 4U;
  g_ic[0x7c] = (mode == phyModeB) ? 3U : 12U;
}

uint32_t ieee80211_phy_type_get() { return (field<uint32_t>(g_ic, 0x550) != phyModeB) ? 1U : 0U; }

void ieee80211_regdomain_attach(uint8_t* ic) {
  ic[0x130] = 'C';
  ic[0x131] = 'N';
  ic[0x132] = 0U;
  ic[0x133] = 1U;
  ic[0x134] = 13U;
  ic[0x135] = countryAuto;
}

// The country in force: the access point's, once the station is connected to one that announced
// it, unless the configured country is to be kept.
const uint8_t* ieee80211_regdomain_get_country() {
  const uint8_t* const configured = g_ic + 0x130;
  if(g_ic[0x135] != countryAuto) { return configured; }
  uint8_t* const vif = field<uint8_t*>(g_ic, 0x10);
  if((vif == nullptr) || (field<uint32_t>(vif, 0x44) != vifRunning)) { return configured; }
  const uint8_t* const node = field<uint8_t*>(vif, 0x90);
  if((node == nullptr) || (node[0x10f] == 0U)) { return configured; }
  return node + 0x10c;
}

// The Country element of the country in force, with a single subband; returns the end of it.
uint8_t* ieee80211_add_countryie(uint8_t* frm) {
  const uint8_t* const country = ieee80211_regdomain_get_country();
  frm[0] = 7U;
  frm[1] = 6U;
  memcpy(frm + 2, country, 5U);
  frm[7] = 20U;                                   // dBm
  return frm + 8;
}

uint8_t ieee80211_regdomain_max_chan() {
  const uint8_t* const country = ieee80211_regdomain_get_country();
  return static_cast<uint8_t>(country[3] + country[4] - 1U);
}

uint8_t ieee80211_regdomain_min_chan() { return ieee80211_regdomain_get_country()[3]; }

uint32_t ieee80211_regdomain_chan_in_range(uint32_t ieee) {
  if(ieee80211_regdomain_max_chan() < ieee) { return 0U; }
  return (ieee >= ieee80211_regdomain_min_chan()) ? 1U : 0U;
}

// Whether a probe request may go out on this channel: one of the country's, and, until the
// station has a country from an access point, one of the channels 1 to 11 that every country has.
uint32_t ieee80211_regdomain_is_active_scan(uint32_t ieee) {
  const uint8_t* const vif = field<uint8_t*>(g_ic, 0x10);
  uint8_t last = ieee80211_regdomain_max_chan();
  if((g_ic[0x135] == countryAuto) && (vif != nullptr) && (field<uint32_t>(const_cast<uint8_t*>(vif), 0x44) != vifRunning) && (last >= 12U)) { last = 11U; }
  if(last < ieee) { return 0U; }
  return (ieee80211_regdomain_chan_in_range(ieee) != 0U) ? 1U : 0U;
}

// The access point's country from its Country element `ie` (null without one) into `node`.
// Returns 1 when the configured country stays in force or the element gave one, 0 otherwise; an
// element with more than one subband, or one past channel 14, gives none.
uint32_t ieee80211_regdomain_update(uint8_t* node, const uint8_t* ie) {
  if(g_ic[0x135] == countryConfigured) { return 1U; }
  if(node == nullptr) { return 0U; }
  uint8_t* const country = node + 0x10c;
  memset(country, 0, 6U);
  if(ie == nullptr) { return 0U; }
  const int subbands = (static_cast<int>(ie[1]) - 3) / 3;
  if(static_cast<uint8_t>(subbands) >= 2U) { return 0U; }
  uint8_t parsed[6] = { ie[2], ie[3], ie[4], 0U, 0U, 0U };
  for(int i = 0; i < subbands; ++i) {
    const uint8_t first = ie[5 + (3 * i)];
    const uint8_t count = ie[6 + (3 * i)];
    if((first <= 14U) && ((first + count) < 16)) {
      parsed[3] = first;
      parsed[4] = count;
    }
  }
  if(parsed[3] == 0U) { return 0U; }
  if(memcmp(country, parsed, sizeof(parsed)) != 0) { memcpy(country, parsed, sizeof(parsed)); }
  return 1U;
}

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
