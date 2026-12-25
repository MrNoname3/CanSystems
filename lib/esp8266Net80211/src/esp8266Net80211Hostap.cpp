#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_hostap.o, in source: every global it defines is defined here, so
// the linker never pulls that member in, and one left out fails the link as a duplicate
// (hostap_input is esp8266Wpa.cpp's receive filter in front of net80211_hostap_input). The
// parsing is esp8266Net80211HostapRules's; this is the soft AP's receive path, its beacon, its
// start and stop, and the tracking of its frequency offset.
// Offsets and signatures are those of NONOSDK22x_190703 (esp8266Net80211Output.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Hostap replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp8266Net80211Cnx.hpp"
#include "esp8266Net80211HostapRules.hpp"
#include "esp8266Net80211InputRules.hpp"

namespace Hostap = Esp8266Net80211::HostapRules;
namespace Input = Esp8266Net80211::InputRules;

extern "C" {
#include <ets_sys.h>
#include <user_interface.h>

// Layouts used below, besides those esp8266Net80211Output.cpp lists:
//  - vif + 0x54 the authentication it runs (2 shared key, 3 WPA), + 0x98 the access point's own
//    node, + 0xc0 the noise floor of the last frame, + 0xcc -> its hostapd block (+ 4 -> the
//    configuration, + 0x18 -> the authenticator), + 0xd0 bit 24 "started";
//  - a soft AP station: + 8 bit 5 "authenticated", bit 17, + 0x9e + 2 * record the last sequence
//    control received (HostapRules::sequenceRecord()), + 0xc0 its power-save queue (+ 0 the
//    count, + 0xc the head, + 0x10 the tail, + 0x14 the total), + 0xea set from authentication to
//    the first frame after it, + 0xf0 its timer, + 0x104 the FRC2 count it was last heard at;
//  - g_ic + 0x158 -> the mesh settings, + 0x178 the Espressif element callback, + 0x17c the scan
//    argument, + 0x1dc the TIM bitmap's first byte, + 0x1de the sleep type (2 light), + 0x1df
//    bit 0 frequency tracking on, + 0x200 the station's connection count, + 0x214 the operating mode,
//    + 0x215 ... + 0x217 the beacon pin, + 0x2e0 the access point's password, + 0x341 its channel,
//    + 0x342 its authentication mode, + 0x344 its stations at most;
//  - info + 0x18 the access point's MAC.
extern uint8_t g_ic[];
extern uint8_t info[];
extern uint8_t ethbroadcast[6] asm("ethbroadcast");   // the glue's symbol: lwIP 2's cc.h renames the plain name
extern void* event_cb;
extern uint8_t timer2_ms_flag;
extern uint8_t total_buffed_eb_num;
extern uint16_t NoiseTimerInterval;
extern int16_t TestStaFreqCalValInput;
extern int16_t TestStaFreqCalValDev;
extern int16_t TestStaFreqCalValFilter;
extern uint8_t TestStaFreqCalValOK;
extern uint8_t test_freq_val_force_flag;
extern uint8_t test_freq_val_first;
extern int16_t AvgFreqOffsetInOneChk;
extern int16_t PktsNumInOneChk;
extern int32_t AllFreqOffsetInOneChk;
extern ETSTimer resend_eapol;

int sdkPrintf(const char* format, ...) asm("os_printf_plus");
void* pvPortZalloc(size_t size, const char* file, int line);
void ppRecycleRxPkt(void* m);
int ppTxPkt(void* m);
int ppRegisterTxCallback(void* callback, int id);
void esf_buf_recycle(void* m, int type);
// lwIP 2's cc.h renames these and the netif calls below to its own functions; the SDK's versions
// take its pbuf and netif.
void* sdkPbufAlloc(int layer, uint16_t length, int type) asm("pbuf_alloc");
uint8_t sdkPbufFree(void* p) asm("pbuf_free");
int ieee80211_output_pbuf(void* netif, void* p);
int ieee80211_send_mgmt(uint8_t* vif, int subtype, uint32_t argument);
int ieee80211_send_deauth(uint8_t* vif, const uint8_t* da, int reason);
int ieee80211_send_nulldata(uint8_t* vif);
int ieee80211_send_proberesp(uint8_t* vif, const uint8_t* da, int legacy);
void* ieee80211_beacon_alloc(uint8_t* vif, uint8_t* offsets);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
int ieee80211_crypto_decap(uint8_t* vif, void* m, uint32_t headerLength);
void* ieee80211_decap(void* m, const uint8_t* wh, uint32_t length, uint32_t headerLength);
int ieee80211_parse_beacon(void* m, Input::Beacon* params, int probeResponse, int rssi);
int ieee80211_recv_action(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm);
int ieee80211_setup_rates(uint8_t* node, const uint8_t* rates, const uint8_t* xrates, int flags);
void ieee80211_rfid_locp_recv(const uint8_t* frame, int length, int rssi);
void ieee80211_node_pwrsave(uint8_t* node, int enable);
void ieee80211_set_tim(uint8_t* node, int set);
void ieee80211_psq_init(void* queue, int length);
int ieee80211_mesh_quick_get(const uint8_t* settings, uint32_t which, void* value);
void wpa_receive(void* authenticator, void* machine, uint8_t* data, size_t length);
void* wpa_init(const uint8_t* address, const void* config, void* callbacks);
int hostapd_setup_wpa_psk(const void* config);
uint8_t* cnx_node_alloc(const uint8_t* address);
uint8_t* cnx_node_search(const uint8_t* address);
void cnx_node_leave(uint8_t* vif, uint8_t* node);
void cnx_node_join(uint8_t* vif, uint8_t* node, int subtype);
void pwrsave_flushq(uint8_t* node, int all);
int chm_check_same_channel();
void chm_set_current_channel(const uint8_t* channel);
const uint8_t* chm_get_current_channel();
void ic_bss_info_update(int interface, uint8_t* node, int a, int b);
void ic_set_vif(int interface, int on, const uint8_t* mac, int a, int b);
void* eagle_lwip_if_alloc(void* vif, const uint8_t* mac, void* info);
void eagle_lwip_if_free(void* vif);
void sdkNetifSetUp(void* netif) asm("netif_set_up");
void sdkNetifSetDown(void* netif) asm("netif_set_down");
void sdkNetifSetDefault(void* netif) asm("netif_set_default");
void wDev_Reset_TBTT();
uint32_t wDev_Get_Next_TBTT();
void wDev_Set_Beacon_Int(uint32_t us);
void wDevDisableRx();
void ets_delay_us(uint32_t us);
void wDev_EnableUcRx(int interface);
void wDev_DisableUcRx(int interface);
void wDev_remove_KeyEntry_all_cnx(int interface);
void wDev_SetRxPolicy(int policy, int a, const uint8_t* bssid);
int fpm_is_open();
void fpm_open();
void fpm_close();
void fpm_do_sleep(uint32_t us);
void noise_check_loop(int a, int b);
void pp_disable_noise_timer();
void reset_noise_timer(uint16_t interval);
void periodic_cal_top(int a);
void HdlAllBuffedEb(int a);
void chip_v6_set_chan_offset(int channel, int offset);
using ScanDone = void (*)(void* argument, int status);
int scan_start(uint32_t type, uint8_t requester, ScanDone callback, void* argument);

uint32_t net80211_hostap_input(uint8_t* vif, void* m, int rssi, int nf);
void hostap_handle_timer(void* node);
void freqcal_scan_done(void* argument, int status);
void ieee80211_hostap_attach(uint8_t* ic);
bool wifi_softap_start(int light);
bool wifi_softap_stop(int light);

uint8_t BcnEb_update;
uint8_t BcnWithMcastSendStart;
uint8_t BcnWithMcastSendCnt;
uint8_t PendFreeBcnEb;
uint8_t ap_freq_force_to_scan;
ETSTimer ApFreqCalTimer;
uint32_t APRecvBcnStartTick;
uint8_t TmpSTAAPCloseAP = 1U;
}

namespace {

  template<typename T>
  T& field(void* base, uint32_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  template<typename T>
  const T& field(const void* base, uint32_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
  }

  const char sourceFile[] = "ieee80211_hostap.c";
  const char freqJumpText[] PROGMEM = "ap freq jump0 to %d\n";
  const char freqTraceText[] PROGMEM = "ap trace %d\n";

  constexpr uint8_t typeManagement = 0x00U;
  constexpr uint8_t typeControl = 0x04U;
  constexpr uint8_t typeData = 0x08U;
  constexpr uint32_t nodeQos = 2U;                // node + 8: the station associated with WMM
  constexpr uint8_t subtypeAssocRequest = 0x00U;
  constexpr uint8_t subtypeAssocResponse = 0x10U;
  constexpr uint8_t subtypeReassocRequest = 0x20U;
  constexpr uint8_t subtypeReassocResponse = 0x30U;
  constexpr uint8_t subtypeProbeRequest = 0x40U;
  constexpr uint8_t subtypeProbeResponse = 0x50U;
  constexpr uint8_t subtypeBeacon = 0x80U;
  constexpr uint8_t subtypeDisassoc = 0xa0U;
  constexpr uint8_t subtypeAuth = 0xb0U;
  constexpr uint8_t subtypeDeauth = 0xc0U;
  constexpr uint8_t subtypeAction = 0xd0U;
  constexpr uint8_t subtypePsPoll = 0xa0U;
  constexpr uint8_t subtypeNull = 0x40U;
  constexpr uint8_t subtypeQosNull = 0xc0U;
  constexpr uint32_t dropped = 0xffU;
  constexpr int reasonInactivity = 4;
  constexpr int reasonLeaving = 2;
  constexpr int reasonNotAuthenticated = 6;
  constexpr int reasonNotAssociated = 7;
  constexpr uint16_t etherTypeEapol = 0x888eU;
  constexpr uint16_t aidMask = 0x3fffU;
  constexpr uint32_t privacy = 0x10U;
  constexpr uint32_t authorized = 0x01U;
  constexpr uint32_t powerSave = 0x10U;
  constexpr uint32_t frc2Count = 0x60000624U;
  constexpr uint32_t macClock = 0x3ff20c00U;      // 0x3ff20a00 + 0x200
  constexpr uint32_t macRxControl = 0x3ff20c94U;  // 0x3ff20a00 + 0x294
  constexpr uint32_t freqCalControl = 0x3ff2006cU; // 0x3ff1fe00 + 0x26c
  constexpr uint32_t freqOffsetRegister = 0x60001078U; // 0x60000e00 + 0x278
  constexpr uint32_t freqCalOn = 0x1000U;
  constexpr uint32_t inactiveMs = 0x493dfU;
  constexpr int flushAgeMs = 0xfa000;
  constexpr uint32_t freqCalMs = 5000U;
  constexpr uint32_t periodicCalMs = 600000U;
  constexpr uint32_t lightSleepMarginUs = 3000U;
  constexpr uint32_t rxSettleUs = 15000U;
  constexpr uint32_t started = 0x01000000U;
  constexpr int espElementType = 3;
  constexpr int espProbeType = 1;
  constexpr int probeEvent = 7;
  constexpr int eventTask = 0x15;
  constexpr int beaconTxCallback = 4;
  constexpr uint32_t freqCalScanType = 0x10fU;
  constexpr uint8_t freqCalRequester = 3U;
  constexpr int16_t freqStep = 40;
  constexpr int16_t freqLowest = -320;
  constexpr int16_t freqProbe = -200;
  constexpr uint8_t freqCalCycle = 12U;

  volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  // The beacon and its timing, the hostap's own block behind the globals above.
  struct BeaconState {
    void* beacon = nullptr;                         // the beacon packet, rebuilt on BcnEb_update
    uint8_t* announcement = nullptr;                // its frequency announcement element
    uint8_t timOffset = 0U;                         // the TIM element past the header and the SSID
    uint8_t flags = 0U;                             // beaconInFlight, startDeferred
    ETSTimer timer = {};
    uint32_t intervalMs = 0U;
    uint8_t freqCalArmed = 0U;
    uint32_t periodicCount = 0U;
    uint8_t freqCalCount = 0U;
  };
  BeaconState beacon;
  constexpr uint8_t beaconInFlight = 0x01U;
  constexpr uint8_t startDeferred = 0x02U;

  uint8_t* softApVif() { return field<uint8_t*>(g_ic, 0x14); }
  uint8_t* stationVif() { return field<uint8_t*>(g_ic, 0x10); }
  uint8_t*& vifNode(uint8_t* vif) { return field<uint8_t*>(vif, 0x90); }
  uint8_t* bssNode(uint8_t* vif) { return field<uint8_t*>(vif, 0x98); }
  const uint8_t* ownAddress(uint8_t* vif) { return field<uint8_t*>(vif, 0) + 0x33; }
  uint8_t*& hostapd(uint8_t* vif) { return field<uint8_t*>(vif, 0xcc); }
  const uint8_t* softApMac() { return info + 0x18; }
  bool lightSleep() { return g_ic[0x1de] == 2U; }

  uint8_t* frameOf(void* m) { return field<uint8_t*>(field<uint8_t*>(m, 4), 4); }
  uint16_t& headerLengthOf(void* m) { return field<uint16_t>(m, 0x14); }
  uint16_t& bodyLengthOf(void* m) { return field<uint16_t>(m, 0x16); }

  // The receive length, FCS included, sits in one of two places chosen by bits 14-15.
  uint16_t receivedLength(void* m) {
    const uint32_t* const rx = field<uint32_t*>(m, 0x10);
    return static_cast<uint16_t>((((rx[0] >> 14U) & 3U) == 0U) ? ((rx[0] >> 16U) & 0xfffU) : (rx[1] >> 8U));
  }

  // The receive state of the packet: 0 or 0xf5 for one the soft AP takes.
  bool receivedWhole(void* m) {
    const uint8_t state = static_cast<uint8_t>(field<uint32_t*>(m, 0x10)[2]);
    return state == 0U || state == 0xf5U;
  }

  uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((static_cast<uint32_t>(p[0]) << 8U) | p[1]); }

  uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U)); }

  uint32_t frc2() { return reg(frc2Count); }

  int recycleType(void* m) {
    const uint32_t control = *field<uint32_t*>(m, 0x24);
    if(((control >> 20U) & 1U) != 0U) { return 4; }
    return (((control >> 30U) & 1U) != 0U) ? 6 : 0;
  }

  // The soft AP's home channel when the station does not hold the radio on another.
  void followHomeChannel(bool* changed) {
    bool own = true;
    if(wifi_get_opmode() == STATIONAP_MODE) { own = stationVif() == nullptr || field<uint32_t>(stationVif(), 0x44) < 2U; }
    if(!own) { return; }
    const uint32_t index = static_cast<uint8_t>(g_ic[0x341] - 1U);
    ets_intr_lock();
    uint8_t* const channel = g_ic + index * 12U + 0x84U;
    if(field<uint8_t*>(g_ic, 0x12c) != channel) { *changed = true; }
    field<uint8_t*>(g_ic, 0x12c) = channel;
    ets_intr_unlock();
    chm_set_current_channel(channel);
  }

  void armBeaconTimer() {
    ets_timer_disarm(&beacon.timer);
    if(!lightSleep()) { beacon.intervalMs = wDev_Get_Next_TBTT(); }
    ets_timer_arm_new(&beacon.timer, static_cast<int>(beacon.intervalMs), 0, 1);
  }

  void beaconSent(void* /*m*/) {
    beacon.flags &= static_cast<uint8_t>(~beaconInFlight);
    if(TmpSTAAPCloseAP != 0U) {
      PendFreeBcnEb = 1U;
      HdlAllBuffedEb(1);
      if((beacon.flags & startDeferred) != 0U) {
        beacon.flags &= static_cast<uint8_t>(~startDeferred);
        (void)wifi_softap_start(lightSleep() ? 1 : 0);
      }
      return;
    }
    armBeaconTimer();
    if(BcnWithMcastSendStart != 0U && ++BcnWithMcastSendCnt > 1U) { HdlAllBuffedEb(0); }
    if(lightSleep() && fpm_is_open() != 0) {
      beacon.periodicCount++;
      noise_check_loop(1, 1);
      if(periodicCalMs / beacon.intervalMs <= beacon.periodicCount) {
        periodic_cal_top(0);
        beacon.periodicCount = 0U;
      }
      fpm_do_sleep(beacon.intervalMs * 1000U - lightSleepMarginUs);
    }
  }

  void rebuildBeacon() {
    BcnEb_update = 0U;
    // Null when building the last beacon failed.
    if(beacon.beacon != nullptr) { esf_buf_recycle(beacon.beacon, recycleType(beacon.beacon)); }
    uint8_t offsets[0x34];
    beacon.beacon = ieee80211_beacon_alloc(softApVif(), offsets);
    if(beacon.beacon != nullptr) {
      beacon.announcement = field<uint8_t*>(offsets, 0x30);
      beacon.timOffset = static_cast<uint8_t>(field<uint8_t*>(offsets, 0x0c) - field<uint8_t*>(beacon.beacon, 0x10) - field<uint32_t>(g_ic, 0x2bc) - 24U);
    }
    if(!lightSleep()) { wDev_Reset_TBTT(); }
    bool changed = false;
    followHomeChannel(&changed);
    if(changed) { BcnEb_update = 1U; }
  }

  // The beacon pin, when set, toggles with every beacon.
  void toggleBeaconPin() {
    if(g_ic[0x215] != 1U) { return; }
    const uint32_t pin = g_ic[0x216] & 0x1fU;
    const uint32_t level = g_ic[0x217];
    gpio_output_set(level << pin, static_cast<uint32_t>((level & 1U) == 0U) << pin, static_cast<uint32_t>(1U) << pin, 0U);
    g_ic[0x217] = static_cast<uint8_t>((level & 1U) == 0U);
  }

  uint8_t meshState() {
    int8_t value = -1;
    (void)ieee80211_mesh_quick_get(field<uint8_t*>(g_ic, 0x158) + 2, 0U, &value);
    return static_cast<uint8_t>(value);
  }

  void sendBeacon(void* /*argument*/) {
    if(BcnEb_update == 1U || g_ic[0x208] == 1U) { rebuildBeacon(); }
    if(beacon.beacon == nullptr) {
      armBeaconTimer();
      if(lightSleep() && fpm_is_open() != 0) {
        noise_check_loop(1, 1);
        fpm_do_sleep(beacon.intervalMs * 1000U - lightSleepMarginUs);
      }
      return;
    }
    uint8_t* const wh = field<uint8_t*>(beacon.beacon, 0x10);
    uint8_t* const own = bssNode(softApVif());
    uint16_t& sequence = field<uint16_t>(own, 0x9c);
    field<uint16_t>(wh, 22) = static_cast<uint16_t>((sequence - 1U) << 4U);
    sequence++;
    uint8_t* const tim = wh + field<uint32_t>(g_ic, 0x2bc) + beacon.timOffset + 24U;
    toggleBeaconPin();
    tim[5] = g_ic[0x1dc];
    tim[2] = static_cast<uint8_t>(((tim[2] == 0U) ? tim[3] : tim[2]) - 1U);
    if(total_buffed_eb_num == 0U) {
      BcnWithMcastSendStart = 0U;
      BcnWithMcastSendCnt = 0U;
      tim[4] &= 0xfeU;
    } else {
      BcnWithMcastSendStart = 1U;
      tim[4] |= 1U;
    }
    if(field<uint8_t*>(g_ic, 0x158) != nullptr) {
      const bool slow = meshState() == 2U;
      field<uint16_t>(wh, 0x20) = slow ? 300U : 100U;
      wDev_Set_Beacon_Int(slow ? 0x4b000U : 0x19000U);
      field<uint16_t>(g_ic, 0x578) = slow ? 300U : 100U;
    }
    tim[-1] = ieee80211_chan2ieee(field<uint8_t*>(g_ic, 0x12c));
    g_ic[0x341] = ieee80211_chan2ieee(field<uint8_t*>(g_ic, 0x12c));
    const int16_t offset = TestStaFreqCalValInput;
    const uint32_t now = reg(macClock);
    field<uint32_t*>(beacon.beacon, 0x24)[6] = now;
    field<uint32_t>(wh, 0x18) = now;
    field<uint32_t>(wh, 0x1c) = 0U;
    beacon.announcement[8] = (offset != 0) ? 0xffU : 0U;
    beacon.announcement[7] = static_cast<uint8_t>(offset != 0);
    beacon.announcement[9] = static_cast<uint8_t>(static_cast<uint16_t>(offset));
    beacon.announcement[10] = static_cast<uint8_t>(static_cast<uint16_t>(offset) >> 8U);
    if(chm_check_same_channel() == 0) {
      armBeaconTimer();
      if(lightSleep() && fpm_is_open() != 0) {
        noise_check_loop(1, 1);
        fpm_do_sleep(beacon.intervalMs * 1000U - lightSleepMarginUs);
      }
      return;
    }
    beacon.flags |= beaconInFlight;
    if(field<uint8_t*>(g_ic, 0x158) != nullptr && meshState() == 3U) {
      beaconSent(nullptr);
      return;
    }
    (void)ppTxPkt(beacon.beacon);
    if(g_ic[0x208] == 1U && g_ic[0x209] != 0U) { g_ic[0x209]--; }
  }

  void hostapInit() {
    uint8_t* const vif = softApVif();
    uint8_t* const block = static_cast<uint8_t*>(pvPortZalloc(0x1c, sourceFile, __LINE__));
    hostapd(vif) = block;
    if(block == nullptr) { return; }
    uint8_t* const conf = static_cast<uint8_t*>(pvPortZalloc(0xcc, sourceFile, __LINE__));
    field<uint8_t*>(block, 4) = conf;
    // The receive path reads the authenticator through vif + 0xcc, so a freed block is not left there.
    if(conf == nullptr) {
      vPortFree(block, sourceFile, __LINE__);
      hostapd(vif) = nullptr;
      return;
    }
    uint32_t* const settings = static_cast<uint32_t*>(pvPortZalloc(0x4c, sourceFile, __LINE__));
    if(settings == nullptr) {
      vPortFree(conf, sourceFile, __LINE__);
      vPortFree(block, sourceFile, __LINE__);
      hostapd(vif) = nullptr;
      return;
    }
    const uint8_t mode = g_ic[0x342];
    if(mode == AUTH_WPA_PSK) { settings[0] = 1U; }
    if(mode == AUTH_WPA2_PSK) { settings[0] = 2U; }
    if(mode == AUTH_WPA_WPA2_PSK) { settings[0] = 3U; }
    settings[1] = 2U;
    settings[2] = 10U;
    settings[3] = 2U;
    settings[8] = 10U;
    settings[10] = 2U;
    const uint32_t ssidLength = field<uint32_t>(g_ic, 0x2bc);
    memcpy(conf + 0x10, g_ic + 0x2c0, ssidLength);
    field<uint32_t>(conf, 0x30) = ssidLength;
    // A 64-character passphrase has no terminator in its slot: the copy is bounded and terminated.
    uint8_t* const password = static_cast<uint8_t*>(pvPortZalloc(0x41, sourceFile, __LINE__));
    field<uint8_t*>(conf, 0x3c) = password;
    if(password != nullptr) { memcpy(password, g_ic + 0x2e0, strnlen(reinterpret_cast<const char*>(g_ic + 0x2e0), 0x40)); }
    field<uint32_t>(conf, 0xb4) = 300U;
    vif[0x54] = 3U;
    field<uint32_t>(vif, 0x50) |= privacy;
    field<uint32_t>(bssNode(vif), 8) |= authorized;
    (void)hostapd_setup_wpa_psk(conf);
    uint8_t mac[6];
    wifi_get_macaddr(SOFTAP_IF, mac);
    field<void*>(block, 0x18) = wpa_init(mac, settings, nullptr);
    vPortFree(settings, sourceFile, __LINE__);
  }

  void freeIfSet(void* p, int line) {
    if(p != nullptr) { vPortFree(p, sourceFile, line); }
  }

  void hostapDeinit() {
    uint8_t* const vif = softApVif();
    vif[0x54] = 0U;
    field<uint32_t>(vif, 0x50) &= ~privacy;
    field<uint32_t>(bssNode(vif), 8) = 0U;
    uint8_t* const block = hostapd(vif);
    if(block == nullptr) { return; }
    void** const authenticator = field<void**>(block, 0x18);
    if(authenticator != nullptr) {
      freeIfSet(authenticator[0x14], __LINE__);
      freeIfSet(authenticator[0], __LINE__);
      vPortFree(static_cast<void*>(authenticator), sourceFile, __LINE__);
    }
    uint8_t* const conf = field<uint8_t*>(block, 4);
    if(conf != nullptr) {
      freeIfSet(field<void*>(conf, 0x38), __LINE__);
      freeIfSet(field<void*>(conf, 0x3c), __LINE__);
      vPortFree(conf, sourceFile, __LINE__);
    }
    vPortFree(block, sourceFile, __LINE__);
    hostapd(vif) = nullptr;
    ets_timer_disarm(&resend_eapol);
  }

  void deliverData(void* m) {
    // Without heap for the pbuf the frame is dropped.
    void* const p = sdkPbufAlloc(3, bodyLengthOf(m), 2);
    if(p == nullptr) {
      ppRecycleRxPkt(m);
      return;
    }
    field<uint8_t*>(p, 4) = frameOf(m);
    field<void*>(m, 0) = p;
    field<void*>(p, 0x10) = m;
    (void)ets_post(0x1d, 0, reinterpret_cast<ETSParam>(p));
  }

  void authOpen(uint8_t* vif, const uint8_t* wh, int sequence) {
    if(vif[0x54] == 2U) {
      freeIfSet(field<void*>(vif, 0x5c), __LINE__);
      field<void*>(vif, 0x5c) = nullptr;
      return;
    }
    if(sequence != 1) { return; }
    (void)ieee80211_send_mgmt(vif, subtypeAuth, 2U);
    uint8_t* node = cnx_node_search(wh + 10);
    if(node == nullptr) { node = cnx_node_alloc(wh + 10); }
    if(node == nullptr) { return; }
    node[0xea] = 1U;
    memcpy(node, wh + 10, 6);
    ieee80211_psq_init(node + 0xc0, 0);
    ETSTimer* const timer = &field<ETSTimer>(node, 0xf0);
    ets_timer_disarm(timer);
    ets_timer_setfn(timer, hostap_handle_timer, node);
    ets_timer_arm_new(timer, 2000, 1, 1);
    uint32_t flags = field<uint32_t>(node, 8) | 0x20U | 0x20000U;
    flags = (vif[0x54] == 3U) ? (flags & ~0x11U) : (flags | authorized);
    field<uint32_t>(node, 8) = flags;
  }

  struct Vendor {
    int type;
    const uint8_t* from;
    int rssi;
  };

  // cppcheck-suppress constParameterCallback ; the visitor's context is the caller's to write
  void espElement(const uint8_t* element, void* context) {
    using Callback = void (*)(int, const uint8_t*, const uint8_t*, const uint8_t*, uint8_t, int);
    const Callback callback = field<Callback>(g_ic, 0x178);
    const Vendor* const vendor = static_cast<const Vendor*>(context);
    if(callback != nullptr) { callback(vendor->type, vendor->from, element + 7, element + Hostap::vendorHeader, static_cast<uint8_t>(element[1] - 8U), vendor->rssi); }
  }

  void receiveAssociation(uint8_t* vif, uint8_t* node, const uint8_t* wh, const uint8_t* end, uint8_t subtype, int rssi) {
    if(field<int32_t>(vif, 0x44) != 5 || memcmp(wh + 16, ownAddress(vif), 6) != 0) { return; }
    const bool reassociation = subtype == subtypeReassocRequest;
    const size_t fixed = reassociation ? 10U : 4U;
    const size_t body = static_cast<size_t>(end - wh) - 24U;
    if(body < fixed) { return; }
    const int response = reassociation ? subtypeReassocResponse : subtypeAssocResponse;
    Vendor vendor = { espElementType, wh + 10, rssi - 0x60 };
    Hostap::Elements elements;
    if(!Hostap::parseAssociation(wh + 24 + fixed, body - fixed, elements, espElement, &vendor)) { return; }
    if(!Hostap::associationAcceptable(elements)) { return; }
    // A station not authenticated speaks as the access point's own node: refused before its
    // element and rates can reach that node.
    if(node == bssNode(vif)) {
      vifNode(vif) = bssNode(vif);
      cnx_node_join(vif, node, response);
      return;
    }
    // The node keeps 32 bytes of the element before its rates; the authenticator checks the
    // whole element, PMKIDs included, from the frame.
    const size_t kept = Hostap::keptElementLength(elements.security);
    node[0x24] = static_cast<uint8_t>(kept);
    if(kept != 0U) { memcpy(node + 0x25, elements.security, kept); }
    const uint32_t rates = static_cast<uint32_t>(ieee80211_setup_rates(node, elements.rates, elements.xrates, 0xf));
    if(((rates >> 7U) & 1U) != 0U) { return; }
    if((field<uint32_t>(g_ic, 0x1c) & 0x20U) != 0U && (rates & 0xffU) <= 0x2fU) { return; }
    vifNode(vif) = bssNode(vif);
    // Every beacon offers WMM, so a station that answers with its WMM element gets QoS data.
    field<uint32_t>(node, 8) = (elements.wmm != nullptr) ? (field<uint32_t>(node, 8) | nodeQos) : (field<uint32_t>(node, 8) & ~nodeQos);
    const size_t securityLength = (elements.security != nullptr) ? elements.security[1] + 2U : 0U;
    Esp8266Net80211::Cnx::joinStation(vif, node, response, elements.security, securityLength);
  }

  void receiveProbe(uint8_t* vif, const uint8_t* wh, const uint8_t* end, int rssi) {
    if(field<int32_t>(vif, 0x44) != 5) { return; }
    Hostap::Elements elements;
    if(end - wh >= 26) {
      Vendor vendor = { espProbeType, wh + 10, rssi - 0x60 };
      if(!Hostap::parseProbe(wh + 24, static_cast<size_t>(end - wh) - 24U, elements, espElement, &vendor)) { return; }
    }
    if(!Hostap::probeAcceptable(elements) || elements.ssid == nullptr) { return; }
    const uint32_t ssidLength = elements.ssid[1];
    if(ssidLength == 0U) {
      if(g_ic[0x343] == 1U) { return; }
    } else if(field<uint32_t>(g_ic, 0x2bc) != ssidLength || memcmp(elements.ssid + 2, g_ic + 0x2c0, ssidLength) != 0) {
      return;
    }
    if((field<uint32_t>(g_ic, 0x1c) & 0x8000000U) != 0U && ssidLength == 0U) { return; }
    vifNode(vif) = bssNode(vif);
    if(event_cb != nullptr) {
      System_Event_t* const event = static_cast<System_Event_t*>(pvPortZalloc(sizeof(System_Event_t), sourceFile, __LINE__));
      if(event != nullptr) {
        event->event = probeEvent;
        event->event_info.ap_probereqrecved.rssi = rssi - 0x60;
        memcpy(event->event_info.ap_probereqrecved.mac, wh + 10, 6);
        if(ets_post(eventTask, probeEvent, reinterpret_cast<ETSParam>(event))) { vPortFree(event, sourceFile, __LINE__); }
      }
    }
    if(field<uint8_t*>(g_ic, 0x158) != nullptr) {
      const uint8_t state = meshState();
      if(state != 0U && state != 1U && elements.mesh == nullptr) { return; }
    }
    (void)ieee80211_send_proberesp(vif, wh + 10, Input::only11bRates(elements.rates, elements.xrates) ? 1 : 0);
  }

  void receiveManagement(uint8_t* vif, void* m, uint8_t subtype, int rssi) {
    uint8_t* const node = vifNode(vif);
    const uint8_t* const wh = frameOf(m);
    const uint8_t* const end = wh + 24 + bodyLengthOf(m);
    switch(subtype) {
      case subtypeProbeResponse:
      case subtypeBeacon: {
        if((field<uint32_t>(g_ic, 0x1c) & 0x80U) == 0U && subtype == subtypeProbeResponse) { return; }
        Input::Beacon params;
        (void)ieee80211_parse_beacon(m, &params, (subtype == subtypeProbeResponse) ? 1 : 0, rssi);
        return;
      }
      case subtypeAuth: {
        if(field<int32_t>(vif, 0x44) != 5 || memcmp(wh + 16, ownAddress(vif), 6) != 0 || end - (wh + 24) < 6) { return; }
        if((field<uint32_t>(g_ic, 0x1c) & 0x4000000U) != 0U) { return; }
        vifNode(vif) = bssNode(vif);
        if(le16(wh + 24) != 0U) { return; }       // open authentication only; shared key is refused
        authOpen(vif, wh, le16(wh + 26));
        return;
      }
      case subtypeAction:
        (void)ieee80211_recv_action(vif, wh, wh + 24, end);
        return;
      case subtypeDisassoc:
      case subtypeDeauth:
        if(field<int32_t>(vif, 0x44) != 5 || memcmp(wh + 4, ownAddress(vif), 6) != 0 || end - (wh + 24) < 2) { return; }
        cnx_node_leave(vif, node);
        return;
      case subtypeAssocRequest:
      case subtypeReassocRequest:
        receiveAssociation(vif, node, wh, end, subtype, rssi);
        return;
      case subtypeProbeRequest:
        receiveProbe(vif, wh, end, rssi);
        return;
      default:
        return;
    }
  }

  void receivePsPoll(uint8_t* vif, void* m) {
    uint8_t* const node = vifNode(vif);
    if(node == nullptr || (field<uint16_t>(node, 0x1a) & aidMask) == 0U) {
      (void)ieee80211_send_mgmt(vif, subtypeDeauth, reasonNotAssociated);
      return;
    }
    if((field<uint16_t>(node, 0x1a) & aidMask) != (le16(frameOf(m) + 2) & aidMask)) { return; }
    uint8_t* const head = field<uint8_t*>(node, 0xcc);
    if(head == nullptr) {
      (void)ieee80211_send_nulldata(vif);
      ieee80211_set_tim(node, 0);
      return;
    }
    const int32_t left = --field<int32_t>(node, 0xc0);
    if(left == 0) {
      field<void*>(node, 0xd0) = nullptr;
      field<void*>(node, 0xcc) = nullptr;
    } else {
      field<void*>(node, 0xcc) = field<void*>(head, 0x20);
    }
    field<int32_t>(node, 0xd4)--;
    // "More data" and the off-channel queue concern the frame taken off the queue, not the PS-Poll.
    if(left == 0) {
      ieee80211_set_tim(node, 0);
    } else {
      uint32_t& control = *field<uint32_t*>(head, 0x24);
      control = (control & 0x3fU) | (((control >> 6U) | 0x10000U) << 6U);
    }
    if(chm_check_same_channel() != 0) {
      (void)ppTxPkt(head);
      return;
    }
    field<void*>(head, 0x20) = nullptr;
    void**& tail = field<void**>(g_ic, 0x1d0);
    *tail = head;
    tail = &field<void*>(head, 0x20);
  }

  // EAPOL goes to the authenticator; before authorization a port open only to EAPOL drops the
  // rest. @return whether the frame went no further.
  bool toAuthenticator(uint8_t* vif, const uint8_t* node, void* m, uint8_t* eh) {
    const bool eapol = be16(eh + 12) == etherTypeEapol;
    void* const authenticator = (hostapd(vif) != nullptr) ? field<void*>(hostapd(vif), 0x18) : nullptr;
    void* const machine = field<void*>(vifNode(vif), 0xe4);
    if((field<uint32_t>(node, 8) & authorized) == 0U) {
      if(node[0x18] != 1U) { return false; }
      if(eapol && authenticator != nullptr) { wpa_receive(authenticator, machine, eh + 14, bodyLengthOf(m) - 14U); }
      return true;
    }
    if(!eapol || hostapd(vif) == nullptr) { return false; }
    wpa_receive(authenticator, machine, eh + 14, bodyLengthOf(m) - 14U);
    return true;
  }

  // A frame for another station, or for all of them, goes out again as a copy.
  void relay(uint8_t* vif, void* m, const uint8_t* eh) {
    void* const p = sdkPbufAlloc(3, bodyLengthOf(m), 0);
    if(p == nullptr) { return; }
    memcpy(field<void*>(p, 4), eh, bodyLengthOf(m));
    field<uint16_t>(p, 0xe)--;
    if(ieee80211_output_pbuf(field<void*>(vif, 0), p) == 1) {
      field<uint16_t>(p, 0xe)++;
      (void)sdkPbufFree(p);
    }
  }

  // A data frame from a station: decrypted, made an Ethernet frame, passed to the authenticator,
  // relayed to another station or handed to lwIP. @return whether m was handed on.
  bool receiveData(uint8_t* vif, void*& m, uint8_t* node, uint8_t* wh, uint16_t length) {
    const uint32_t header = Hostap::headerSize(wh[0], wh[1]);
    headerLengthOf(m) = static_cast<uint16_t>(header);
    bodyLengthOf(m) = static_cast<uint16_t>(length - header - 4U);
    if(header > length || (wh[1] & 3U) != 1U) { return false; }
    if(field<uint16_t>(node, 0x1a) == 0U) {
      (void)ieee80211_send_mgmt(vif, subtypeDisassoc, reasonNotAssociated);
      return false;
    }
    if((wh[1] & powerSave) != (field<uint32_t>(node, 8) & powerSave)) { ieee80211_node_pwrsave(node, static_cast<int>(wh[1] & powerSave)); }
    if((wh[1] & 0x40U) == 0U) {
      field<uint8_t*>(field<uint8_t*>(m, 4), 4) += headerLengthOf(m);
    } else {
      if((field<uint32_t>(vif, 0x50) & privacy) == 0U || ieee80211_crypto_decap(vif, m, header) == 0) { return false; }
      wh[1] &= 0xbfU;
    }
    const uint8_t subtype = wh[0] & 0xf0U;
    m = ieee80211_decap(m, wh, length, header);
    if(m == nullptr || subtype == subtypeNull || subtype == subtypeQosNull) { return false; }
    uint8_t* const eh = frameOf(m);
    if(toAuthenticator(vif, node, m, eh)) { return false; }
    const bool group = (eh[0] & 1U) != 0U;
    const bool toUs = !group && memcmp(eh, ownAddress(vif), 6) == 0;
    if(!toUs) { relay(vif, m, eh); }
    if(!group && !toUs) { return false; }
    deliverData(m);
    return true;
  }

  void freqCalibrate(void* argument);

  void setFrequencyOffset(const uint8_t* channel, int16_t offset) {
    TestStaFreqCalValOK = 0U;
    chip_v6_set_chan_offset(channel[6], offset);
    TestStaFreqCalValDev = offset;
    TestStaFreqCalValOK = 1U;
  }

  void startFreqCalScan(const uint8_t* channel, uint8_t count, uint8_t force, int16_t offset) {
    beacon.freqCalArmed = 1U;
    beacon.freqCalCount = count;
    TestStaFreqCalValOK = 0U;
    test_freq_val_force_flag = force;
    chip_v6_set_chan_offset(channel[6], offset);
    TestStaFreqCalValDev = offset;
    TestStaFreqCalValOK = 1U;
    reg(freqCalControl) |= freqCalOn;
    (void)scan_start(freqCalScanType, freqCalRequester, freqcal_scan_done, g_ic + 0x17c);
  }

  // No packets measured: every 12th round the station's channel is scanned at offset 0, the
  // next one at -200, to measure again; between them the offset in use is restored.
  void freqCalIdle(const uint8_t* channel) {
    const uint8_t count = static_cast<uint8_t>(beacon.freqCalCount + 1U);
    const uint8_t phase = count % freqCalCycle;
    if(phase == 0U) {
      ap_freq_force_to_scan = 1U;
      startFreqCalScan(channel, count, 1U, 0);
    } else if(phase == 1U && ap_freq_force_to_scan == 1U) {
      startFreqCalScan(channel, count, 2U, freqProbe);
    } else {
      beacon.freqCalArmed = 0U;
      if(ap_freq_force_to_scan == 1U) {
        reg(freqCalControl) &= ~freqCalOn;
        ap_freq_force_to_scan = 0U;
        beacon.freqCalCount = 0U;
        setFrequencyOffset(channel, TestStaFreqCalValInput);
      } else {
        beacon.freqCalCount = count;
      }
    }
  }

  // Packets measured: their average, filtered, moves the offset in steps of 40 within -320 ... 0.
  // @return whether the offset moved.
  bool freqCalTrack(const uint8_t* channel) {
    const int average = AvgFreqOffsetInOneChk;
    int filtered = average;
    if(test_freq_val_first == 1U) {
      test_freq_val_first = 0U;
    } else {
      filtered = TestStaFreqCalValFilter;
    }
    const int16_t next = static_cast<int16_t>(filtered / 4 + (average * 3) / 4);
    TestStaFreqCalValFilter = next;
    const int difference = next - TestStaFreqCalValDev;
    int16_t offset = 0;
    if(test_freq_val_force_flag == 0U) {
      if(difference > freqStep) {
        offset = static_cast<int16_t>(TestStaFreqCalValInput + freqStep);
      } else if(difference < -freqStep) {
        offset = static_cast<int16_t>(TestStaFreqCalValInput - freqStep);
      } else {
        return false;
      }
    } else {
      test_freq_val_force_flag = 0U;
      if(difference > -(freqStep + 1) && difference < freqStep + 1) { return false; }
      offset = static_cast<int16_t>((next / freqStep) * freqStep);
    }
    if(offset < freqLowest) { offset = freqLowest; }
    if(offset > 0) { offset = 0; }
    TestStaFreqCalValInput = offset;
    TestStaFreqCalValOK = 0U;
    sdkPrintf(freqTraceText, offset);
    setFrequencyOffset(channel, offset);
    reg(freqOffsetRegister) = (reg(freqOffsetRegister) & 0xffffU) | (static_cast<uint32_t>(static_cast<uint16_t>(offset)) << 16U);
    return true;
  }

  void freqCalRearm() {
    AvgFreqOffsetInOneChk = 0;
    PktsNumInOneChk = 0;
    AllFreqOffsetInOneChk = 0;
    ets_timer_disarm(&ApFreqCalTimer);
    ets_timer_arm_new(&ApFreqCalTimer, static_cast<int>(freqCalMs), 0, 1);
    APRecvBcnStartTick = reg(macClock);
    reg(freqCalControl) |= freqCalOn;
  }

  void freqCalibrate(void* /*argument*/) {
    const uint8_t* const channel = chm_get_current_channel();
    if(beacon.freqCalArmed == 0U) {
      ets_timer_disarm(&ApFreqCalTimer);
      ets_timer_arm_new(&ApFreqCalTimer, 1000, 0, 1);
      reg(freqCalControl) &= ~freqCalOn;
      beacon.freqCalArmed = 1U;
      return;
    }
    const uint8_t mode = g_ic[0x214];
    const uint8_t status = stationVif()[0xd2];
    if((mode == STATIONAP_MODE || mode == STATION_MODE) && (status == 1U || status == 5U)) {
      beacon.freqCalArmed = 0U;
      reg(freqCalControl) &= ~freqCalOn;
      if(ap_freq_force_to_scan == 1U) {
        TestStaFreqCalValOK = 0U;
        sdkPrintf(freqJumpText, TestStaFreqCalValInput);
        setFrequencyOffset(channel, TestStaFreqCalValInput);
      }
      ap_freq_force_to_scan = 0U;
      test_freq_val_force_flag = 0U;
      beacon.freqCalCount = 0U;
      ets_timer_arm_new(&ApFreqCalTimer, static_cast<int>(freqCalMs), 0, 1);
      return;
    }
    if(PktsNumInOneChk == 0) {
      if(mode == STATIONAP_MODE && g_ic[0x200] == 0U) {
        freqCalIdle(channel);
        freqCalRearm();
        return;
      }
      beacon.freqCalArmed = 0U;
      test_freq_val_force_flag = 0U;
      setFrequencyOffset(channel, TestStaFreqCalValInput);
    } else {
      beacon.freqCalArmed = 0U;
      (void)freqCalTrack(channel);
    }
    ap_freq_force_to_scan = 0U;
    beacon.freqCalCount = 0U;
    freqCalRearm();
  }

  bool forUs(uint8_t* vif, const uint8_t* bssid) { return memcmp(bssid, ownAddress(vif), 6) == 0 || memcmp(bssid, ethbroadcast, 6) == 0; }

  // The node a frame comes from: the sender's, or for a management or control frame of a station
  // the soft AP does not know, its own node. A data frame from one is answered with a
  // deauthentication. @return nullptr for a frame to drop.
  uint8_t* senderNode(uint8_t* vif, void* m, const uint8_t* bssid, bool& known) {
    const uint8_t* const wh = frameOf(m);
    const uint8_t type = wh[0] & 0x0cU;
    uint8_t* const node = cnx_node_search(wh + 10);
    known = node != nullptr;
    if(node != nullptr) {
      if(!receivedWhole(m)) { return nullptr; }
      field<uint32_t>(node, 0x104) = frc2();
      if(type != typeManagement || (wh[0] & 0xf0U) != subtypeAuth) { node[0xea] = 0U; }
      return node;
    }
    if(type == typeData) {
      uint8_t* const own = cnx_node_search(ethbroadcast);
      if(own != nullptr) {
        vifNode(vif) = own;
        (void)ieee80211_send_deauth(vif, wh + 10, reasonNotAuthenticated);
      }
      return nullptr;
    }
    if(!receivedWhole(m) || !forUs(vif, bssid)) { return nullptr; }
    return cnx_node_search(ethbroadcast);
  }

  // Records the frame's sequence control, and drops a retry of one already taken from a known
  // station. Espressif's own action frames and an authentication restarting are not checked.
  // @return false for a frame to drop.
  bool takeSequence(uint8_t* vif, uint8_t* node, const uint8_t* wh, uint16_t length, bool known) {
    const uint8_t type = wh[0] & 0x0cU;
    const uint8_t subtype = wh[0] & 0xf0U;
    if((type & typeControl) != 0U || subtype == subtypeProbeRequest) { return true; }
    bool check = known;
    if(type == typeManagement && subtype == subtypeAction) {
      const uint8_t* const action = wh + (((wh[1] & 0x40U) != 0U) ? 32U : 24U);
      if(length < static_cast<size_t>(action + 8 - wh)) { return false; }
      if(action[0] == 0x7fU && action[1] == 0x18U && action[2] == 0xfeU && action[3] == 0x34U) { return true; }
    } else if(type == typeManagement && subtype == subtypeAuth && bssNode(vif) != node && node[0xea] == 0U) {
      check = false;
    }
    const uint16_t sequence = le16(wh + 22);
    uint16_t& last = field<uint16_t>(node, 0x9e + 2U * Hostap::sequenceRecord(wh));
    if(check && Hostap::repeats((wh[1] & 8U) != 0U, sequence, last)) { return false; }
    last = sequence;
    return true;
  }

  // A management frame's header and body lengths; a protected one is only an authentication
  // frame, decrypted here. @return false for a frame to drop.
  bool managementHeader(uint8_t* vif, void* m, uint16_t length) {
    const uint8_t* const wh = frameOf(m);
    const uint32_t header = Hostap::headerSize(wh[0], wh[1]);
    headerLengthOf(m) = static_cast<uint16_t>(header);
    bodyLengthOf(m) = static_cast<uint16_t>(length - header - 4U);
    if((wh[1] & 3U) != 0U || length < 24U || (wh[10] & 1U) != 0U) { return false; }
    const uint8_t subtype = wh[0] & 0xf0U;
    if((wh[1] & 0x40U) == 0U || subtype == subtypeAction) { return true; }
    if(subtype != subtypeAuth || (field<uint32_t>(vif, 0x50) & privacy) == 0U || ieee80211_crypto_decap(vif, m, header) == 0) { return false; }
    frameOf(m)[1] &= 0xbfU;
    return true;
  }

  void sendLeave(uint8_t* vif, uint8_t* node) {
    uint8_t* const saved = vifNode(vif);
    vifNode(vif) = node;
    (void)ieee80211_send_mgmt(vif, subtypeDisassoc, reasonInactivity);
    (void)ieee80211_send_mgmt(vif, subtypeDeauth, reasonLeaving);
    vifNode(vif) = saved;
    cnx_node_leave(vif, node);
  }

}  // namespace

extern "C" {

// A soft AP station's timer, every 2 s: one not heard from for five minutes is sent away, else its
// power-save queue drops what has waited too long.
void hostap_handle_timer(void* nodeArg) {
  uint8_t* const node = static_cast<uint8_t*>(nodeArg);
  const uint32_t ticksPerMs = (timer2_ms_flag == 0U) ? 5000U : 0x138U;
  const uint32_t idleMs = (frc2() - field<uint32_t>(node, 0x104)) / ticksPerMs;
  if(idleMs > inactiveMs) {
    sendLeave(softApVif(), node);
  } else {
    pwrsave_flushq(node, flushAgeMs);
  }
}

uint32_t net80211_hostap_input(uint8_t* vif, void* m, int rssi, int nf) {
  uint32_t result = dropped;
  const uint16_t length = receivedLength(m);
  uint8_t* const wh = frameOf(m);
  auto finish = [&m, &result]() -> uint32_t {
    if(m != nullptr) { ppRecycleRxPkt(m); }
    return result;
  };
  if(length < 16U || (wh[0] & 3U) != 0U) { return finish(); }
  const uint8_t type = wh[0] & 0x0cU;
  const uint8_t subtype = wh[0] & 0xf0U;
  result = type;
  if(type == typeData && (wh[1] & 3U) == 3U && (wh[4] & 1U) != 0U) {
    ieee80211_rfid_locp_recv(wh, length - 4, rssi - 0x60);
    return finish();
  }
  const uint8_t* bssid = wh + 4;
  if((wh[1] & 3U) == 0U && type != typeControl) {
    if(length < 24U) { return finish(); }
    bssid = wh + 16;
  }
  bool known = false;
  uint8_t* const node = senderNode(vif, m, bssid, known);
  if(node == nullptr) { return finish(); }
  vifNode(vif) = node;
  const bool probe = type == typeManagement && subtype == subtypeProbeRequest;
  if(!probe && !forUs(vif, bssid)) { return finish(); }
  vif[0xc0] = static_cast<uint8_t>(nf);
  if(!takeSequence(vif, node, wh, length, known)) { return finish(); }
  memcpy(vif + 0x48, wh + 10, 6);
  if(type == typeManagement) {
    if(managementHeader(vif, m, length)) { receiveManagement(vif, m, subtype, rssi); }
  } else if(type == typeControl) {
    if(subtype == subtypePsPoll) { receivePsPoll(vif, m); }
  } else if(type == typeData && receiveData(vif, m, node, wh, length)) {
    return typeData;
  }
  return finish();
}

void freqcal_scan_done(void* /*argument*/, int /*status*/) { freqCalibrate(nullptr); }

void ieee80211_hostap_attach(uint8_t* ic) {
  uint8_t* const vif = field<uint8_t*>(ic, 0x14);
  if(ic[0x342] > AUTH_WEP && ic[0x342] < AUTH_MAX) { hostapInit(); }
  uint8_t mac[6];
  wifi_get_macaddr(SOFTAP_IF, mac);
  ic_bss_info_update(1, mac, 2, 100);
  field<uint16_t>(ic, 0x1da) = 0U;
  field<int32_t>(vif, 0x44) = 5;
  (void)ppRegisterTxCallback(reinterpret_cast<void*>(beaconSent), beaconTxCallback);
  uint8_t offsets[0x34];
  beacon.beacon = ieee80211_beacon_alloc(vif, offsets);
  if(beacon.beacon != nullptr) {
    beacon.announcement = field<uint8_t*>(offsets, 0x30);
    beacon.timOffset = static_cast<uint8_t>(field<uint8_t*>(offsets, 0x0c) - field<uint8_t*>(beacon.beacon, 0x10) - field<uint32_t>(g_ic, 0x2bc) - 24U);
  }
  ets_timer_disarm(&beacon.timer);
  ets_timer_setfn(&beacon.timer, sendBeacon, nullptr);
  if(lightSleep()) {
    beacon.intervalMs = field<uint16_t>(ic, 0x578);
  } else {
    wDev_Reset_TBTT();
    beacon.intervalMs = wDev_Get_Next_TBTT();
  }
  ets_timer_arm_new(&beacon.timer, static_cast<int>(beacon.intervalMs), 0, 1);
}

bool wifi_softap_start(int light) {
  uint8_t* const vif = softApVif();
  if(vif == nullptr) { return false; }
  if((field<uint32_t>(vif, 0xd0) & started) != 0U) { return true; }
  if((beacon.flags & beaconInFlight) != 0U) {
    beacon.flags |= startDeferred;
    return true;
  }
  ic_set_vif(1, 1, softApMac(), 1, 0);
  if(light == 0) {
    if(field<void*>(vif, 0) == nullptr) { field<void*>(vif, 0) = eagle_lwip_if_alloc(vif, softApMac(), info); }
    sdkNetifSetUp(field<void*>(vif, 0));
    sdkNetifSetDefault(field<void*>(vif, 0));
  } else {
    wDevDisableRx();
    ets_delay_us(rxSettleUs);
    reg(macRxControl) &= ~1U;
    if(fpm_is_open() == 0) { fpm_open(); }
    pp_disable_noise_timer();
  }
  bool changed = false;
  followHomeChannel(&changed);
  if(changed) { BcnEb_update = 1U; }
  if(light == 0 && (g_ic[0x1df] & 1U) != 0U) {
    ets_timer_setfn(&ApFreqCalTimer, freqCalibrate, nullptr);
    beacon.freqCalArmed = 1U;
    ets_timer_disarm(&ApFreqCalTimer);
    ets_timer_arm_new(&ApFreqCalTimer, 1000, 0, 1);
  }
  wDev_EnableUcRx(1);
  ieee80211_hostap_attach(g_ic);
  TmpSTAAPCloseAP = 0U;
  field<uint32_t>(vif, 0xd0) |= started;
  return true;
}

bool wifi_softap_stop(int light) {
  uint8_t* const vif = softApVif();
  if(vif == nullptr) { return false; }
  if((field<uint32_t>(vif, 0xd0) & started) == 0U) { return true; }
  uint8_t closed = 1U;
  if(light == 0) {
    for(uint32_t index = 1U; index < g_ic[0x344] + 2U; index++) {
      uint8_t* const station = field<uint8_t*>(vif, 0x98 + 4U * index);
      if(station != nullptr) { sendLeave(vif, station); }
    }
    sdkNetifSetDown(field<void*>(vif, 0));
    eagle_lwip_if_free(vif);
  } else {
    wDevDisableRx();
    ets_delay_us(rxSettleUs);
    reg(macRxControl) |= 1U;
    if(fpm_is_open() != 0) { fpm_close(); }
    reset_noise_timer(NoiseTimerInterval);
  }
  TmpSTAAPCloseAP = closed;
  ets_timer_disarm(&beacon.timer);
  ic_bss_info_update(1, const_cast<uint8_t*>(softApMac()), 2, 0);
  wDev_remove_KeyEntry_all_cnx(1);
  freeIfSet(field<void*>(g_ic, 0x194), __LINE__);
  field<void*>(g_ic, 0x194) = nullptr;
  freeIfSet(field<void*>(g_ic, 0x198), __LINE__);
  field<void*>(g_ic, 0x198) = nullptr;
  ic_set_vif(1, 0, nullptr, 1, 0);
  wDev_SetRxPolicy(0, 1, nullptr);
  wDev_DisableUcRx(1);
  if(light == 0 && (g_ic[0x1df] & 1U) != 0U) {
    ets_timer_disarm(&ApFreqCalTimer);
    reg(freqCalControl) &= ~freqCalOn;
  }
  hostapDeinit();
  if((beacon.flags & beaconInFlight) == 0U && beacon.beacon != nullptr) {
    esf_buf_recycle(beacon.beacon, recycleType(beacon.beacon));
    beacon.beacon = nullptr;
  }
  field<uint32_t>(vif, 0xd0) &= ~started;
  return true;
}

}  // extern "C"

#endif
