#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_scan.o, in source: every global it defines is defined here, so
// the linker never pulls that member in, and one left out fails the link as a duplicate. The
// decisions are wifiSecurityNet80211Scan's; this is the scan's channel walk, its scan list and
// the station's candidate list feed. Offsets are those of NONOSDK22x_190703.
#ifndef NONOSDK22x_190703
#error "wifiSecurityScan replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "wifiSecurityNet80211Input.hpp"
#include "wifiSecurityNet80211Scan.hpp"

namespace Input = WifiSecurity::Net80211Input;
namespace Scan = WifiSecurity::Net80211Scan;

namespace {

  using ScanDone = void (*)(void* argument, int status);
  using BeaconHook = void (*)(Input::Beacon* params);

  // gScanStruct, as pp.o, ieee80211_sta.o and wl_cnx.o read it. No member initialisers: the SDK
  // sets it up through ieee80211_scan_attach() before any constructor runs.
  // cppcheck-suppress-begin uninitMemberVarNoCtor
  struct ScanState {
    uint32_t type;
    ETSTimer channelTimer;                        // the walk to the next channel
    ETSTimer homeTimer;                           // back from the home channel, for a background scan
    uint32_t passivePeriod;                       // the walk's period for a type of passive channels
    uint32_t activeMin;
    uint32_t activeMax;
    uint32_t passiveDwell;
    ScanDone callback;
    void* argument;
    uint8_t requester;
    uint8_t channelIndex;
    uint8_t state;
    uint8_t reserved;
    Scan::Filter filter;
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor

} // namespace

extern "C" {
#include <ets_sys.h>
#include <user_interface.h>

// Layouts used below, besides those wifiSecurityOutput.cpp and wifiSecuritySta.cpp list:
//  - g_ic + 0 -> + 0 its flags (1 on a home channel between scan channels, 2 start at once),
//    + 4 -> + 0x44 the soft AP's mode, + 0x18 the operating mode (2 joins any BSS), + 0x1c bit 14
//    "scan when the transmitter is idle", + 0x84 the channel table, + 0x12c -> the current
//    channel, + 0x135 the regulatory domain check, + 0x17c / + 0x180 the scan list's head and
//    tail, + 0x1cc / + 0x1d0 the frames held while off the home channel (linked at + 0x20),
//    + 0x1df bit 0 the frequency calibration, + 0x200 / + 0x214 its settings, + 0x218 the
//    configured SSID's length, + 0x21c the SSID, + 0x243 the password, + 0x2a5 the WEP key,
//    + 0x2b5 / + 0x2b6 the configured BSSID, + 0x341 the soft AP's channel;
//  - vif + 0x50 bit 4 "privacy", + 0xd2 the station status;
//  - a candidate (wl_cnx's): + 6 bit 2 "seen in this scan", + 0x22 / + 0x23 the DTIM period and
//    count, + 0x78 its channel, 0x118 bytes; a channel: + 8 bit 2 "a probed SSID", bit 3 "a
//    candidate".
extern uint8_t g_ic[];
extern uint8_t ethbroadcast[6];
extern uint8_t ap_freq_force_to_scan;
extern uint8_t test_freq_val_force_flag;

int sdkPrintf(const char* format, ...) asm("os_printf_plus");
void* pvPortZalloc(size_t size, const char* file, int line);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
int ieee80211_send_probereq(void* unused, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid, const uint8_t* ssid, uint32_t ssidLength, uint8_t queueBit);
int ieee80211_parse_wpa(const Input::Beacon* params);
int ieee80211_parse_rsn(const Input::Beacon* params);
int ieee80211_regdomain_is_active_scan(uint8_t ieee);
int ieee80211_regdomain_chan_in_range(uint8_t ieee);
char* wpa_config_parse_string(const char* text, size_t* length);
int chm_acquire_lock(int requester, ScanDone granted, void* argument);
void chm_release_lock();
void chm_start_op(const uint8_t* channel, uint32_t maxMs, uint32_t minMs, void (*start)(const void*), void (*end)(const void*, int), const void* argument);
void chm_cancel_op();
void chm_return_home_channel();
const uint8_t* chm_get_current_channel();
void chip_v6_set_chan_offset(uint8_t ieee, int offset);
int freq_change_sta_scan_force_enable();
void freq_change_check_scan_start(ScanDone callback, void* argument);
void freq_change_check_scan_done(int status, uint32_t type);
void freq_changle_sta_scan_do_cb(int status);
int pm_is_open();
int pm_is_waked();
void pm_post(int event);
void pm_scan_lock();
void pm_force_scan_unlock();
int fpm_allow_tx();
void fpm_do_wakeup();
int ppTxPkt(void* m);
int ppCheckTxIdle(int interface);
void wDev_SetRxPolicy(int policy, int a, const uint8_t* bssid);
bool wifi_softap_deauth(const uint8_t* mac);
uint8_t* cnx_rc_search(const uint8_t* bssid);
uint8_t* cnx_bss_alloc(const uint8_t* bssid, int rssi, int security);
void cnx_rc_update_rssi(uint8_t* candidate, int rssi, int weight);
void cnx_rc_update_state_metric(uint8_t* candidate, int metric, int a);
void cnx_rc_update_age(uint8_t* candidate, int age, int a);
void cnx_update_bss(uint8_t* candidate, Input::Beacon* params, const uint8_t* wh);
void cnx_update_bss_more(uint8_t* candidate, Input::Beacon* params, int probeResponse);
void cnx_add_rc(uint8_t* candidate);
void cnx_remove_rc(uint8_t* candidate);
void cnx_connect_timeout(void* arg);

ScanState gScanStruct;
uint8_t freq_change_check_softap_link_enable;
uint8_t FreqCalCntForScan;
int16_t TestStaFreqCalValInput;
int16_t TestStaFreqCalValDev;
uint8_t connect_scan_flag;
uint8_t auth_type;                                // the security in use, the one before in the high nibble
uint16_t scannum;                                 // scan list entries ever added
uint8_t TestStaFreqCalValOK = 1U;

void ieee80211_scan_attach(uint8_t* ic);
void freq_changle_enable_softap_link_check(uint8_t on);
void freq_changle_scan_start(int requester, ScanDone callback, void* argument);
int scan_start(uint32_t type, uint8_t requester, ScanDone callback, void* argument);
void scan_pm_channel_op_cb();
void scan_cancel();
void scan_add_bssid(const uint8_t* bssid);
void scan_remove_bssid();
void scan_hidden_ssid(uint8_t on);
void scan_set_act_duration(uint32_t maxMs, uint32_t minMs);
void scan_set_pas_duration(uint32_t ms);
void scan_add_probe_ssid(uint32_t slot, const uint8_t* ssid, uint32_t length, uint8_t mode);
void scan_remove_probe_ssid(uint32_t slot);
void scan_clear_channles();
void scan_set_desChan(uint8_t channel);
uint32_t scan_get_type();
void cannel_scan_connect_state();
void scan_connect_state(void* arg);
int scan_profile_check(const uint8_t* wh, const Input::Beacon* params);
int scan_parse_beacon(void* m, Input::Beacon* params, int probeResponse);
int scan_check_hidden(const uint8_t* ssidIe);
}

static_assert(sizeof(ScanState) == 0x9cU, "the SDK's gScanStruct");
static_assert(offsetof(ScanState, homeTimer) == 0x18U && offsetof(ScanState, activeMin) == 0x30U, "the SDK's gScanStruct");
static_assert(offsetof(ScanState, callback) == 0x3cU && offsetof(ScanState, state) == 0x46U, "the SDK's gScanStruct");
static_assert(offsetof(ScanState, filter) == 0x48U, "the SDK's gScanStruct");
static_assert(sizeof(bss_info) == 0x50U && offsetof(bss_info, esp_mesh_ie) == 0x3cU, "the SDK's scan list entry");

namespace {

  template<typename T>
  T& field(void* base, uint32_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  constexpr uint32_t stateRunning = 0x01U;
  constexpr uint32_t stateOnChannel = 0x02U;
  constexpr uint32_t stateFound = 0x04U;
  constexpr uint32_t stateOpPending = 0x08U;

  constexpr uint32_t typeBackground = 0x0100U;    // back to the home channel between channels
  constexpr uint32_t typePassiveWalk = 0x0200U;
  constexpr uint32_t typeStopOnTarget = 0x0400U;
  constexpr uint32_t typeKeepChannel = 0x1000U;
  constexpr uint32_t typeBroadcastFirst = 0x2000U;
  constexpr uint32_t typePassive = 0x4000U;

  constexpr int requesterUser = 3;
  constexpr int lockRefused = 3;
  constexpr int vifStateRun = 5;
  constexpr uint32_t candidateSize = 0x118U;
  constexpr uint16_t scanWhenIdle = 0x4000U;
  constexpr uint32_t pmWakeRetryMs = 10U;
  constexpr uint32_t homeDwellMs = 30U;
  constexpr uint32_t reconnectDelayMs = 100U;
  constexpr int rssiOffset = 96;
  constexpr uint8_t softApStation = 3U;

  // The radio's scan indication, a bit the SDK sets in a register of the PHY for the scan's span.
  volatile uint32_t& scanRegister() { return *reinterpret_cast<volatile uint32_t*>(0x3ff1fe00U + 0x26cU); }
  constexpr uint32_t scanRegisterBit = 0x10U;
  // The receiver's measured frequency offset, in the high half.
  volatile uint32_t& frequencyRegister() { return *reinterpret_cast<volatile uint32_t*>(0x60000e00U + 0x278U); }
  constexpr int16_t frequencyFallback = -200;

  alignas(4) const char sourceFile[] PROGMEM = "wifiSecurityScan.cpp";
  alignas(4) const char scandoneText[] PROGMEM = "scandone\n";
  alignas(4) const char backgroundText[] PROGMEM = "bg\n";
  alignas(4) const char invalidWepText[] PROGMEM = "Invalid WEP key\n";
  alignas(4) const char apLossText[] PROGMEM = "ap_loss\n";
  alignas(4) const char fallbackText[] PROGMEM = "f -200, ";
  alignas(4) const char zeroText[] PROGMEM = "f 0, ";
  alignas(4) const char measuredText[] PROGMEM = "f r%d, ";

  // A scan_start() put off until power save has woken the radio.
  // cppcheck-suppress-begin uninitMemberVarNoCtor
  struct Deferred {
    uint32_t type;
    uint8_t requester;
    ScanDone callback;
    void* argument;
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor
  Deferred deferred;
  ETSTimer wakeTimer;

  ScanState& scan() { return gScanStruct; }
  uint8_t* stationVif() { return field<uint8_t*>(g_ic, 0x10); }
  ETSTimer* connectTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 4); }
  uint32_t icFlags() { return field<uint32_t>(field<uint8_t*>(g_ic, 0), 0); }
  uint8_t* currentNode() { return field<uint8_t*>(field<uint8_t*>(g_ic, 0), 0x360); }
  uint8_t* channelTable() { return g_ic + 0x84; }
  void*& bssHead() { return field<void*>(g_ic, 0x17c); }
  void*& bssTail() { return field<void*>(g_ic, 0x180); }
  void*& heldHead() { return field<void*>(g_ic, 0x1cc); }
  void*& heldTail() { return field<void*>(g_ic, 0x1d0); }
  bool frequencyChange() { return (g_ic[0x1df] & 1U) != 0U; }
  uint8_t* configBssid() { return g_ic + 0x2b6; }
  uint8_t bssidSet() { return g_ic[0x2b5]; }
  const uint8_t* frameOf(void* m) { return field<uint8_t*>(field<uint8_t*>(m, 4), 4); }

  Scan::Target target() { return { field<uint32_t>(g_ic, 0x218), g_ic + 0x21c, bssidSet(), configBssid() }; }

  bool inState(uint32_t bits) { return (static_cast<uint32_t>(gScanStruct.state) & bits) != 0U; }
  void setState(uint32_t bits) { gScanStruct.state = static_cast<uint8_t>(static_cast<uint32_t>(gScanStruct.state) | bits); }
  void clearState(uint32_t bits) { gScanStruct.state = static_cast<uint8_t>(static_cast<uint32_t>(gScanStruct.state) & ~bits); }

  void armOnce(ETSTimer* timer, uint32_t ms) { ets_timer_arm_new(timer, static_cast<int>(ms), 0, 1); }

  void scanDone(void* unused, int status);
  void scanNextChannel();

  void wakeTimeout(void* arg) {
    (void)arg;
    (void)scan_start(deferred.type, deferred.requester, deferred.callback, deferred.argument);
  }

  void clearBssQueue() {
    while(bssHead() != nullptr) {
      bss_info* const entry = static_cast<bss_info*>(bssHead());
      bssHead() = entry->next.stqe_next;
      if(bssHead() == nullptr) { bssTail() = static_cast<void*>(&bssHead()); }
      if(entry->esp_mesh_ie != nullptr) { vPortFree(entry->esp_mesh_ie, sourceFile, __LINE__); }
      vPortFree(entry, sourceFile, __LINE__);
    }
  }

  bool inBssQueue(const uint8_t* bssid) {
    for(const bss_info* entry = static_cast<const bss_info*>(bssHead()); entry != nullptr; entry = entry->next.stqe_next) {
      if(memcmp(entry->bssid, bssid, 6) == 0) { return true; }
    }
    return false;
  }

  void sendProbe() {
    Scan::Filter& filter = scan().filter;
    const int slot = Scan::takeProbe(filter);
    if(slot < 0) { return; }
    const uint8_t* const sa = field<uint8_t*>(stationVif(), 0) + 0x33;
    if(filter.probeMode[slot] == Scan::probeBroadcast) {
      (void)ieee80211_send_probereq(nullptr, sa, ethbroadcast, ethbroadcast, nullptr, 0U, 1U);
    } else if(filter.probes[slot].length != 0U) {
      (void)ieee80211_send_probereq(nullptr, sa, ethbroadcast, ethbroadcast, filter.probes[slot].ssid, filter.probes[slot].length, 1U);
    }
  }

  void opStart(const void* arg) {
    const uint8_t* const channel = static_cast<const uint8_t*>(arg);
    ScanState& s = scan();
    clearState(stateOpPending);
    setState(stateOnChannel);
    uint32_t flags = 0U;
    memcpy(&flags, channel, sizeof(flags));
    if((s.type & typePassive) == 0U && (flags & Scan::channelPassive) == 0U && ieee80211_regdomain_is_active_scan(channel[6]) != 0) {
      s.filter.nextProbe = ((s.type & typeBroadcastFirst) != 0U) ? 1U : 0U;
      sendProbe();
    }
  }

  // Sends the frames held back while the radio was away from the home channel.
  void releaseHeldFrames() {
    while(heldHead() != nullptr) {
      void* const m = heldHead();
      heldHead() = field<void*>(m, 0x20);
      if(heldHead() == nullptr) { heldTail() = static_cast<void*>(&heldHead()); }
      field<void*>(m, 0x20) = nullptr;
      (void)ppTxPkt(m);
    }
  }

  void opEnd(const void* arg, int aborted) {
    (void)arg;
    ScanState& s = scan();
    if(inState(stateOpPending)) {
      clearState(stateOpPending);
    } else if(inState(stateOnChannel)) {
      clearState(stateOnChannel);
    }
    if(inState(stateFound)) {
      scanDone(nullptr, 0);
    } else if(aborted != 0) {
      ets_timer_disarm(&s.channelTimer);
      clearState(stateFound);
      scanDone(nullptr, 1);
    } else if((s.type & typeBackground) != 0U) {
      ets_timer_disarm(&s.channelTimer);
      chm_return_home_channel();
      armOnce(&s.homeTimer, homeDwellMs);
      releaseHeldFrames();
    } else {
      if((s.type & typePassiveWalk) == 0U) { ets_timer_disarm(&s.channelTimer); }
      if((icFlags() & 1U) != 0U) {
        chm_return_home_channel();
      } else {
        scanDone(nullptr, 0);
      }
    }
  }

  void scanPerform(const uint8_t* channel) {
    const ScanState& s = scan();
    const bool active = (s.type & typePassive) == 0U && ieee80211_regdomain_is_active_scan(channel[6]) != 0;
    setState(stateOpPending);
    chm_start_op(channel, active ? s.activeMax : s.passiveDwell, active ? s.activeMin : s.passiveDwell, opStart, opEnd, channel);
  }

  bool regdomainAllows(uint8_t ieee) { return ieee80211_regdomain_chan_in_range(ieee) != 0; }

  int channelIndexOf(const uint8_t* channel) {
    const uint8_t* const table = channelTable();
    if(channel < table || channel >= table + (Scan::channelCount * Scan::channelEntrySize)) { return -1; }
    const ptrdiff_t offset = channel - table;
    return ((offset % static_cast<ptrdiff_t>(Scan::channelEntrySize)) == 0) ? static_cast<int>(offset / static_cast<ptrdiff_t>(Scan::channelEntrySize)) : -1;
  }

  void scanNextChannel() {
    ScanState& s = scan();
    const int current = channelIndexOf(field<uint8_t*>(g_ic, 0x12c));
    const int desired = (s.filter.desiredChannel == 0xffU) ? -1 : s.filter.desiredChannel;
    const Scan::ChannelAllowed allowed = (g_ic[0x135] == 1U) ? regdomainAllows : nullptr;
    const int next = Scan::nextChannel(channelTable(), s.channelIndex, s.type, current, desired, allowed);
    if(next < 0) {
      scanDone(nullptr, 0);
    } else {
      scanPerform(channelTable() + (static_cast<size_t>(next) * Scan::channelEntrySize));
    }
  }

  void interChannelTimeout(void* arg) {
    (void)arg;
    ScanState& s = scan();
    if(!inState(stateRunning)) { return; }
    if(inState(stateOnChannel | stateOpPending)) {
      armOnce(&s.channelTimer, 0U);
      return;
    }
    if((s.type & typePassiveWalk) != 0U) { armOnce(&s.channelTimer, s.passivePeriod); }
    scanNextChannel();
  }

  void homeTimeout(void* arg) {
    (void)arg;
    scanNextChannel();
  }

  // Whether the soft AP takes the scan's result to follow the station's channel.
  bool softApFollows(bool softApStationMode) { return frequencyChange() && softApStationMode && ap_freq_force_to_scan != 1U; }

  void reportScan(ScanDone callback, int status) {
    ScanState& s = scan();
    if(s.argument == static_cast<void*>(&bssHead())) {
      // The scan list's head stands for the list: the callback gets the first entry.
      scan_hidden_ssid(0U);
      callback(bssHead(), status);
    } else {
      callback(s.argument, status);
    }
  }

  void scanDone(void* unused, int status) {
    (void)unused;
    ScanState& s = scan();
    uint8_t* const vif = stationVif();
    const ScanDone callback = s.callback;
    const uint32_t type = s.type;
    const bool softApStationMode = field<uint8_t*>(g_ic, 4)[0x44] == softApStation;
    sdkPrintf(scandoneText);
    scanRegister() &= ~scanRegisterBit;
    chm_return_home_channel();
    chm_release_lock();
    s.type = 0U;
    clearState(stateRunning | stateFound);
    ets_timer_disarm(&s.channelTimer);
    s.callback = nullptr;
    if(field<int32_t>(vif, 0x44) == vifStateRun) {
      wDev_SetRxPolicy(2, 0, currentNode());
    } else {
      wDev_SetRxPolicy(0, 0, nullptr);
    }
    if(softApFollows(softApStationMode)) { freq_change_check_scan_done(status, type); }
    if(callback != nullptr) {
      if(softApFollows(softApStationMode)) {
        freq_changle_sta_scan_do_cb(status);
      } else {
        reportScan(callback, status);
      }
      clearBssQueue();
      if((connect_scan_flag == 1U || vif[0xd0] == 3U) && status == 0) {
        if(connect_scan_flag == 1U) { connect_scan_flag = 0U; }
        ets_timer_disarm(connectTimer(vif));
        if(connectTimer(vif)->timer_func == nullptr) { ets_timer_setfn(connectTimer(vif), cnx_connect_timeout, nullptr); }
        if(wifi_station_get_reconnect_policy()) { armOnce(connectTimer(vif), reconnectDelayMs); }
      }
    }
    if(wifi_get_opmode() == STATIONAP_MODE && ieee80211_chan2ieee(chm_get_current_channel()) != g_ic[0x341]) { (void)wifi_softap_deauth(nullptr); }
    if(pm_is_open() != 0) { pm_force_scan_unlock(); }
  }

  void addEntry(const uint8_t* wh, const Input::Beacon& beacon, int8_t rssi, int16_t frequencyOffset) {
    bss_info* const entry = static_cast<bss_info*>(pvPortZalloc(sizeof(bss_info), sourceFile, __LINE__));
    if(entry == nullptr) { return; }
    if(beacon.espElement != nullptr) {
      entry->esp_mesh_ie = static_cast<uint8_t*>(pvPortZalloc(Scan::espElementSize, sourceFile, __LINE__));
      if(entry->esp_mesh_ie == nullptr) {
        vPortFree(entry, sourceFile, __LINE__);
        return;
      }
      memcpy(entry->esp_mesh_ie, beacon.espElement, Scan::espElementLength(beacon.espElement));
    }
    entry->simple_pair = beacon.espFlag;
    memcpy(entry->bssid, wh + 10, 6);
    if(Scan::isHidden(beacon.ssid)) {
      entry->is_hidden = 1U;
    } else {
      // The parser takes no SSID over 32 bytes; ssid stays unterminated at 32, as in the SDK.
      strncpy(reinterpret_cast<char*>(entry->ssid), reinterpret_cast<const char*>(beacon.ssid + 2), beacon.ssid[1]);
    }
    entry->ssid_len = beacon.ssid[1];
    entry->channel = beacon.channel;
    entry->rssi = rssi;
    entry->freq_offset = frequencyOffset;
    entry->freqcal_val = static_cast<int16_t>(beacon.espValue);
    const Scan::EntrySecurity security = Scan::entrySecurity(beacon);
    entry->authmode = static_cast<AUTH_MODE>(security.authMode);
    entry->pairwise_cipher = static_cast<CIPHER_TYPE>(security.pairwise);
    entry->group_cipher = static_cast<CIPHER_TYPE>(security.group);
    entry->wps = (beacon.wps != nullptr) ? 1U : 0U;
    const uint32_t phy = Scan::phyModes(beacon.rates, beacon.xrates, beacon.htcap);
    entry->phy_11b = phy & 1U;
    entry->phy_11g = (phy >> 1U) & 1U;
    entry->phy_11n = (phy >> 2U) & 1U;
    ets_intr_lock();
    entry->next.stqe_next = nullptr;
    *static_cast<bss_info**>(bssTail()) = entry;
    bssTail() = entry;
    scannum = static_cast<uint16_t>(scannum + 1U);
    ets_intr_unlock();
  }

  // A candidate that no longer fits the configuration: dropped, or the station leaves it.
  void loseCandidate(uint8_t* candidate) {
    sdkPrintf(apLossText);
    if(field<int32_t>(stationVif(), 0x44) == 0) {
      cnx_remove_rc(candidate);
    } else {
      (void)wifi_station_disconnect();
    }
    candidate[6] = static_cast<uint8_t>(static_cast<uint32_t>(candidate[6]) & ~4U);
    if(wifi_station_get_reconnect_policy()) { cnx_connect_timeout(nullptr); }
  }

  // @return false when there is no room for a new candidate.
  bool updateCandidate(uint8_t* candidate, void* m, Input::Beacon* beacon, const uint8_t* wh, uint8_t* channel, int probeResponse) {
    const ScanState& s = scan();
    // cnx_update_bss_more() copies the WPA or RSN element whole into a 32-byte field of the
    // candidate; a longer one is withheld, as nothing reads that copy.
    Input::Beacon forCandidate = *beacon;
    if(!Scan::fitsCandidate(forCandidate.wpa)) { forCandidate.wpa = nullptr; }
    if(!Scan::fitsCandidate(forCandidate.rsn)) { forCandidate.rsn = nullptr; }
    const int rssi = static_cast<int8_t>(*field<uint8_t*>(m, 0x10)) - rssiOffset;
    const uint8_t* const bssid = wh + 16;
    if(candidate == nullptr) {
      candidate = cnx_bss_alloc(bssid, rssi, static_cast<int>(auth_type & 0xfU));
      if(candidate == nullptr) { return false; }
      memset(candidate, 0, candidateSize);
      channel[8] |= 8U;
      field<uint8_t*>(candidate, 0x78) = channel;
      cnx_rc_update_rssi(candidate, rssi, 2);
      cnx_rc_update_state_metric(candidate, 10, 0);
      cnx_rc_update_age(candidate, 5, 0);
      cnx_update_bss(candidate, beacon, wh);
      cnx_update_bss_more(candidate, &forCandidate, probeResponse);
      cnx_add_rc(candidate);
    } else {
      field<uint8_t*>(candidate, 0x78) = channel;
      cnx_rc_update_rssi(candidate, rssi, 2);
      cnx_rc_update_state_metric(candidate, 6, 1);
      cnx_rc_update_age(candidate, 5, 0);
      if(beacon->tim != nullptr) {
        candidate[0x23] = beacon->tim[2];
        candidate[0x22] = beacon->tim[3];
      }
      cnx_update_bss_more(candidate, &forCandidate, probeResponse);
    }
    if(bssidSet() != 0U && memcmp(configBssid(), bssid, 6) == 0) { setState(stateFound); }
    if((s.type & typeStopOnTarget) != 0U) { setState(stateFound); }
    candidate[6] |= 4U;
    return true;
  }

  // Takes the configured password as the WEP key. @return false when it is no WEP key.
  bool useWepKey() {
    const char* const password = reinterpret_cast<const char*>(g_ic + 0x243);
    size_t length = strlen(password);
    char* const key = wpa_config_parse_string(password, &length);
    if(key == nullptr) {
      sdkPrintf(invalidWepText);
      stationVif()[0xd2] = 2U;
      return false;
    }
    if(length == 5U) {
      g_ic[0x23e] = 7U;
    } else if(length == 13U) {
      g_ic[0x23e] = 8U;
    }
    memset(g_ic + 0x2a5, 0, 16);
    memcpy(g_ic + 0x2a5, key, length);
    free(key);
    return true;
  }

} // namespace

void ieee80211_scan_attach(uint8_t* ic) {
  ScanState& s = scan();
  field<ScanState*>(ic, 4) = &s;
  s.activeMin = 120U;
  s.activeMax = 120U;
  s.passiveDwell = 360U;
  s.filter.desiredChannel = 0xffU;
  ets_timer_setfn(&s.channelTimer, interChannelTimeout, nullptr);
  ets_timer_setfn(&s.homeTimer, homeTimeout, nullptr);
  field<void*>(ic, 0x1cc) = nullptr;
  field<void*>(ic, 0x1d0) = static_cast<void*>(&field<void*>(ic, 0x1cc));
}

void freq_changle_enable_softap_link_check(uint8_t on) { freq_change_check_softap_link_enable = on; }

void freq_changle_scan_start(int requester, ScanDone callback, void* argument) {
  const uint8_t* const settings = g_ic + 0x180;
  if(!frequencyChange()) { return; }
  if(requester == requesterUser && ap_freq_force_to_scan != 1U) {
    FreqCalCntForScan = 0U;
    freq_change_check_scan_start(callback, argument);
  }
  if(settings[0x94] == 3U && settings[0x80] != 0U && freq_change_check_softap_link_enable == 1U) { return; }
  if(stationVif()[0xd2] != 5U && frequencyChange() && freq_change_sta_scan_force_enable() != 1 && ap_freq_force_to_scan != 1U) {
    const uint8_t* const channel = chm_get_current_channel();
    // Each scan tries another offset: the measured one, none, then a fixed one.
    if(FreqCalCntForScan >= 2U) {
      TestStaFreqCalValInput = frequencyFallback;
      test_freq_val_force_flag = 2U;
      sdkPrintf(fallbackText);
      FreqCalCntForScan = 0U;
    } else {
      if(FreqCalCntForScan == 1U) {
        sdkPrintf(zeroText);
        TestStaFreqCalValInput = 0;
        test_freq_val_force_flag = 1U;
      } else {
        test_freq_val_force_flag = 0U;
        TestStaFreqCalValInput = static_cast<int16_t>(frequencyRegister() >> 16U);
        sdkPrintf(measuredText, TestStaFreqCalValInput);
      }
      FreqCalCntForScan = static_cast<uint8_t>(FreqCalCntForScan + 1U);
    }
    TestStaFreqCalValOK = 0U;
    chip_v6_set_chan_offset(channel[6], TestStaFreqCalValInput);
    TestStaFreqCalValDev = TestStaFreqCalValInput;
    TestStaFreqCalValOK = 1U;
  }
  if(requester == requesterUser) { FreqCalCntForScan = 0U; }
}

int scan_start(uint32_t type, uint8_t requester, ScanDone callback, void* argument) {
  ScanState& s = scan();
  ets_timer_disarm(&wakeTimer);
  ets_timer_setfn(&wakeTimer, wakeTimeout, nullptr);
  if(pm_is_open() != 0) {
    if(pm_is_waked() == 0) {
      pm_post(1);
      ets_timer_disarm(&wakeTimer);
      deferred = { type, requester, callback, argument };
      armOnce(&wakeTimer, pmWakeRetryMs);
      return -1;
    }
    pm_scan_lock();
  }
  if(fpm_allow_tx() == 0) { fpm_do_wakeup(); }
  uint8_t* const vif = stationVif();
  if(vif[0xd0] == 1U && inState(stateRunning)) { connect_scan_flag = 1U; }
  ets_timer_disarm(connectTimer(vif));
  ets_timer_setfn(connectTimer(vif), cnx_connect_timeout, nullptr);
  scan_cancel();
  if(chm_acquire_lock(requester, scanDone, nullptr) == lockRefused) { return -1; }
  freq_changle_scan_start(requester, callback, argument);
  scanRegister() |= scanRegisterBit;
  s.requester = requester;
  s.callback = callback;
  s.argument = argument;
  s.state = static_cast<uint8_t>(stateRunning);
  s.type = type;
  if((type & typeKeepChannel) == 0U) { s.channelIndex = ((type & typeBackground) != 0U) ? 0U : s.filter.desiredChannel; }
  clearBssQueue();
  if((icFlags() & 2U) != 0U) { interChannelTimeout(nullptr); }
  return 0;
}

void scan_pm_channel_op_cb() {
  ScanState& s = scan();
  if(!inState(stateRunning)) { return; }
  ets_timer_disarm(&s.channelTimer);
  armOnce(&s.channelTimer, 0U);
}

void scan_cancel() {
  ScanState& s = scan();
  if(!inState(stateRunning)) { return; }
  s.state = 0U;
  chm_cancel_op();
  ets_timer_disarm(&s.homeTimer);
  ets_timer_disarm(&s.channelTimer);
}

void scan_add_bssid(const uint8_t* bssid) {
  memcpy(scan().filter.bssid, bssid, 6);
  scan().filter.bssidOn = 1U;
}

void scan_remove_bssid() { scan().filter.bssidOn = 0U; }

void scan_hidden_ssid(uint8_t on) { scan().filter.hiddenToo = on; }

void scan_set_act_duration(uint32_t maxMs, uint32_t minMs) {
  scan().activeMax = maxMs;
  scan().activeMin = minMs;
}

void scan_set_pas_duration(uint32_t ms) { scan().passiveDwell = ms; }

void scan_add_probe_ssid(uint32_t slot, const uint8_t* ssid, uint32_t length, uint8_t mode) { Scan::setProbe(scan().filter, slot, ssid, length, mode); }

void scan_remove_probe_ssid(uint32_t slot) { Scan::removeProbe(scan().filter, slot); }

void scan_clear_channles() {
  for(uint32_t i = 0U; i < Scan::channelCount; i++) { field<uint32_t>(channelTable(), i * Scan::channelEntrySize) &= ~Scan::channelToScan; }
}

void scan_set_desChan(uint8_t channel) { scan().filter.desiredChannel = static_cast<uint8_t>(channel - 1U); }

uint32_t scan_get_type() { return scan().type; }

void cannel_scan_connect_state() { field<uint32_t>(g_ic, 0x1c) &= ~static_cast<uint32_t>(scanWhenIdle); }

void scan_connect_state(void* arg) {
  const uint32_t type = *static_cast<uint32_t*>(arg);
  if(ppCheckTxIdle(1) == 0) {
    field<uint32_t>(g_ic, 0x1c) &= ~static_cast<uint32_t>(scanWhenIdle);
    sdkPrintf(backgroundText);
    (void)scan_start(type, requesterUser, nullptr, nullptr);
  } else {
    field<uint32_t>(g_ic, 0x1c) |= scanWhenIdle;
  }
}

int scan_check_hidden(const uint8_t* ssidIe) { return Scan::isHidden(ssidIe) ? 1 : 0; }

int scan_profile_check(const uint8_t* wh, const Input::Beacon* params) {
  uint8_t* const vif = stationVif();
  field<uint32_t>(vif, 0x50) &= ~0x10U;
  if(g_ic[0x18] == 2U) { return 1; }
  if(!Scan::profileMatches(target(), *params, wh + 16)) { return 0; }
  g_ic[0x23c] = 1U;
  g_ic[0x23d] = 1U;
  memset(g_ic + 0x23e, 0, 4);
  const uint8_t previous = static_cast<uint8_t>((auth_type & 0x0fU) << 4U);
  auth_type = static_cast<uint8_t>(previous | (auth_type & 0x0fU));
  const uint8_t security = Scan::securityOf(*params);
  if(security == Scan::securityRsn) {
    field<uint32_t>(vif, 0x50) |= 0x10U;
    (void)ieee80211_parse_rsn(params);
  } else if(security == Scan::securityWpa) {
    field<uint32_t>(vif, 0x50) |= 0x10U;
    (void)ieee80211_parse_wpa(params);
  } else if(security == Scan::securityWep) {
    if(!useWepKey()) { return 0; }
    field<uint32_t>(vif, 0x50) |= 0x10U;
  }
  auth_type = static_cast<uint8_t>(previous | security);
  return 1;
}

int scan_parse_beacon(void* m, Input::Beacon* params, int probeResponse) {
  const ScanState& s = scan();
  uint8_t* const channel = field<uint8_t*>(field<uint8_t*>(m, 0x24), 8);
  if(s.filter.hiddenToo == 0U && Scan::isHidden(params->ssid)) { return 0; }
  if(ieee80211_chan2ieee(channel) != params->channel) { return -1; }
  const uint8_t* const wh = frameOf(m);
  if(s.callback != nullptr && s.argument != nullptr && !inBssQueue(wh + 10) && inState(stateRunning) && Scan::listAccepts(s.filter, params->ssid, wh + 10)) {
    addEntry(wh, *params, static_cast<int8_t>(static_cast<int8_t>(*field<uint8_t*>(m, 0x10)) - rssiOffset), field<int16_t>(m, 0x18));
  }
  if(g_ic[0x1de] == 1U) { return 0; }
  BeaconHook* const hook = field<BeaconHook*>(g_ic, 0x1e8);
  if(hook != nullptr && *hook != nullptr) { (*hook)(params); }
  if(field<uint32_t>(g_ic, 0x218) != 0U && s.requester != requesterUser) {
    uint8_t* const candidate = cnx_rc_search(wh + 16);
    if(candidate != nullptr || Scan::isCandidate(target(), params->ssid, wh + 16)) {
      if(scan_profile_check(wh, params) != 0) {
        if(!updateCandidate(candidate, m, params, wh, channel, probeResponse)) { return 0; }
      } else if(candidate != nullptr) {
        loseCandidate(candidate);
      }
    }
  }
  if(Scan::matchesProbe(s.filter, params->ssid)) { channel[8] |= 4U; }
  return 0;
}

#endif // ARDUINO_ARCH_ESP8266
