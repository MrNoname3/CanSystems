#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 wl_cnx.o, in source: every global it defines is defined here, so the
// linker never pulls that member in, and one left out fails the link as a duplicate. The
// decisions are esp8266Net80211CnxRules's; this is the station's connection manager (its
// candidate access points, connecting, timeouts, beacon loss) and the soft AP's station list.
// Offsets are those of NONOSDK22x_190703.
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Cnx replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp8266Net80211Cnx.hpp"
#include "esp8266Net80211CnxRules.hpp"
#include "esp8266Net80211InputRules.hpp"

namespace Cnx = Esp8266Net80211::CnxRules;
namespace Input = Esp8266Net80211::InputRules;

namespace {

  constexpr size_t candidateSize = 0x118U;

  // The connection manager's state; g_ic + 0 points at it, and ieee80211_scan.o and
  // ieee80211_sta.o read it there. cnx_attach() clears it before anything else runs.
  // cppcheck-suppress-begin uninitMemberVarNoCtor
  struct CnxState {
    uint32_t flags;                               // bit 1 attached, bit 4 connecting
    uint32_t options;                             // bit 0 no SSID in the connection's probes
    uint8_t slots[Cnx::candidateSlots][candidateSize];
    uint8_t* list[Cnx::candidateSlots];           // the candidates, in the order they are tried
    uint8_t weights;                              // of CnxRules::utility()
    uint8_t count;
    uint8_t next;                                 // the candidate a probe round goes to next
    uint8_t reserved;
    uint8_t* current;                             // the access point connected to
    uint8_t* left;                                // the one left last, while it may come back
    uint32_t connectStart;                        // the MAC clock when the connection began
    uint32_t joinFlags;                           // 0x140 when it is the access point connected to
    uint8_t reassociate;
    uint8_t tail[7];
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor

  using ScanDone = void (*)(void* argument, int status);

} // namespace

extern "C" {
#include <ets_sys.h>
#include <user_interface.h>

// Layouts used below, besides those esp8266Net80211Output.cpp, esp8266Net80211Sta.cpp and
// esp8266Net80211Scan.cpp list:
//  - g_ic + 0x14 -> the soft AP's interface, + 0x18c + 4 * index -> a key's buffer, + 0x1da the
//    soft AP's AIDs in use, + 0x200 the soft AP follows the station's channel, + 0x204 -> the
//    candidate a soft AP channel switch is for, + 0x214 the operating mode (3 station and soft AP),
//    + 0x215 the connection LED on, + 0x216 / + 0x217 its pin and level, + 0x20c the station configuration (+ 0xc the
//    SSID's length, + 0x10 the SSID, + 0xa9 / + 0xaa the BSSID), + 0x23d / + 0x23e the key
//    management and cipher of the profile (1 / 7 or 8 WEP; 4 WPS), + 0x344 the soft AP's
//    connections at most, + 0x540 bit 19 HT, + 0x57c / + 0x580 the enterprise settings,
//    + 0x6a4 / + 0x6a5 the signal and the security a candidate needs at least;
//  - vif + 0xcc -> + 0x18 -> the authenticator (+ 4 WPA on), + 0x98 + 4 * index -> the soft AP's
//    stations (0 its own node), + 0xd1 / + 0xd2 the connection's status;
//  - a candidate or a station: + 6 bit 0 "in use", bit 1 "left", + 0x24 / + 0x25 the WPA or RSN
//    element kept, 32 bytes, + 0x45 the rates, + 0x55 the WMM parameters, + 0x6e the smoothed
//    signal, + 0x6f its trend, + 0x70 the last reading, + 0x71 the state metric, + 0x73 the age,
//    + 0x74 the boost, + 0x9c the first sequence number, + 0xe4 -> the authenticator's machine,
//    + 0xe8 the key entry (the station's is 4, a soft AP station's its index + 7), + 0xe9 ...
//    + 0xee the key state, + 0xf0 a soft AP station's timer.
extern uint8_t g_ic[];
extern uint8_t ethbroadcast[6] asm("ethbroadcast");   // the glue's symbol: lwIP 2's cc.h renames the plain name
extern uint8_t auth_type;
extern uint8_t BcnEb_update;
extern void* event_cb;
extern uint8_t gScanStruct[];

int sdkPrintf(const char* format, ...) asm("os_printf_plus");
void* pvPortZalloc(size_t size, const char* file, int line);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
int ieee80211_send_probereq(void* node, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid, const uint8_t* ssid, uint32_t ssidLength, uint8_t queueBit);
int ieee80211_send_mgmt(uint8_t* vif, int subtype, uint32_t argument);
int ieee80211_sta_new_state(uint8_t* ic, int state, int argument);
void ieee80211_mlme_connect_bss(uint8_t* node, uint8_t* config, int reassociate, int fresh);
int ieee80211_parse_wmeparams(uint8_t* node, const uint8_t* ie);
void ieee80211_wme_updateparams(uint8_t* node, uint8_t* parameters);
void ieee80211_set_shortslottime(uint8_t* ic, uint32_t on);
void ieee80211_regdomain_update(uint8_t* node, const uint8_t* country);
int ieee80211_setup_rates(uint8_t* node, const uint8_t* rates, const uint8_t* xrates, int flags);
void ieee80211_setup_rateset(uint8_t* set, const uint8_t* rates, const uint8_t* xrates, int flags);
void ieee80211_phy_init(int mode);
int ieee80211_phy_type_get();
void ieee80211_ht_updateparams(uint8_t* vif, const uint8_t* htcap, const uint8_t* htinfo);
void ic_set_sta(int interface, int set, const uint8_t* node, int index, int aid, int phyType, int a, int b);
int chm_acquire_lock(int requester, void (*cancelled)(const void* argument, int status), const void* argument);
void chm_release_lock();
int chm_start_op(const uint8_t* channel, uint32_t maxMs, uint32_t minMs, void (*start)(const void*, int), void (*end)(const void*, int), const void* argument);
void chm_return_home_channel();
const uint8_t* chm_get_current_channel();
int ppRegisterTxCallback(void* callback, int id);
int ppInstallKey(int algorithm, const uint8_t* address, int keyIndex, int setTx, const uint8_t* sequence, int sequenceLength, const uint8_t* key, int keyLength, int entry);
void wDev_remove_KeyEntry(int hardwareIndex);
void wDev_remove_KeyEntry_all_cnx(int interface);
void wDev_SetRxPolicy(int policy, int a, const uint8_t* bssid);
void wpa_config_profile(void* config);
void wpa_config_bss(uint8_t* ic, const uint8_t* bssid);
void* wpa_auth_sta_init(void* authenticator, uint8_t* node);
int wpa_auth_sta_associated(void* authenticator, void* machine);
void wpa_auth_sta_deinit(void* machine);
int wpa_validate_wpa_ie(void* authenticator, void* machine, const uint8_t* element, size_t length);
void pm_keep_active_enable();
void pm_keep_active_disable();
void pwrsave_flushq(uint8_t* node, int all);
void sta_status_set(uint8_t status);
// lwIP 2's cc.h renames these to its own functions; the SDK's versions take its netif.
void sdkNetifSetDown(void* netif) asm("netif_set_down");
void sdkDhcpRelease(void* netif) asm("dhcp_release");
void sdkDhcpStop(void* netif) asm("dhcp_stop");
void sdkDhcpCleanup(void* netif) asm("dhcp_cleanup");
void scan_add_probe_ssid(uint32_t slot, const uint8_t* ssid, uint32_t length, uint8_t mode);
void scan_remove_probe_ssid(uint32_t slot);
void scan_add_bssid(const uint8_t* bssid);
void scan_remove_bssid();
void scan_hidden_ssid(uint8_t on);
void scan_set_desChan(uint8_t channel);
void scan_set_act_duration(uint32_t maxMs, uint32_t minMs);
void scan_set_pas_duration(uint32_t ms);
uint32_t scan_get_type();
int scan_start(uint32_t type, uint8_t requester, ScanDone callback, void* argument);

ETSTimer sta_con_timer;
uint8_t backup_ni_connect_status;
ScanDone g_cnx_probe_rc_list_cb;
uint8_t reconnect_flag;
uint8_t no_ap_found_index;

void cnx_attach(uint8_t* ic);
void cnx_sta_connect_led_timer_cb(void* arg);
void cnx_sta_connect_cmd(const uint8_t* config, uint8_t channel);
void cnx_sta_scan_cmd(const struct scan_config* config, ScanDone callback, void* argument);
void cnx_start_connect(uint32_t type);
int cnx_traverse_rc_list(ScanDone done, int argument);
void cnx_probe_rc(const void* candidate, int status);
void cnx_probe_rc_tx_cb(const uint8_t* m);
void cnx_traverse_rc_lis_done(const void* argument, int status);
void cnx_connect_timeout(void* arg);
void cnx_auth_timeout(void* arg);
void cnx_assoc_timeout(void* arg);
void cnx_handshake_timeout(void* arg);
void cnx_start_handoff_cb(void* argument, int status);
int cnx_do_handoff();
void cnx_csa_fn(void* candidate);
int cnx_connect_to_bss(uint8_t* candidate);
void cnx_connect_op(const void* candidate, int status);
uint8_t* cnx_choose_rc();
uint32_t cnx_cal_rc_util(const uint8_t* candidate);
uint8_t* cnx_bss_alloc(const uint8_t* bssid, int rssi, int security);
uint8_t* cnx_rc_search(const uint8_t* bssid);
uint8_t* cnx_get_next_rc();
int cnx_add_rc(uint8_t* candidate);
void cnx_remove_all_rc();
void cnx_remove_rc(uint8_t* candidate);
void cnx_remove_rc_except(uint8_t* candidate);
void cnx_rc_update_rssi(uint8_t* candidate, int rssi, int average);
void cnx_rc_update_state_metric(uint8_t* candidate, int metric, int mode);
void cnx_rc_update_age(uint8_t* candidate, int age, int mode);
void cnx_update_bss(uint8_t* candidate, const Input::Beacon* params, const uint8_t* wh);
int ieee80211_is_11b_rate(const Input::Beacon* params);
void cnx_update_bss_more(uint8_t* candidate, const Input::Beacon* params, int probeResponse);
void cnx_sta_leave(uint8_t* vif, uint8_t* node);
void send_ap_probe();
void mgd_probe_send_timeout(void* arg);
void cnx_sta_associated(uint8_t* vif, uint8_t* node, bool reassociated);
uint8_t* cnx_node_alloc(const uint8_t* address);
void cnx_node_remove(uint8_t* node);
uint8_t* cnx_node_search(const uint8_t* address);
void cnx_node_leave(uint8_t* vif, uint8_t* node);
bool wifi_softap_staconnected_event_policy(int post);
bool wifi_softap_toomany_deny();
void cnx_node_join(uint8_t* vif, uint8_t* node, int subtype);
void cnx_process_tim(uint8_t* candidate);
void cnx_process_handoff_trigger(uint8_t* candidate, int reason);
}

static_assert(offsetof(CnxState, list) == 0x350U && offsetof(CnxState, weights) == 0x35cU, "the SDK's connection manager");
static_assert(offsetof(CnxState, current) == 0x360U && offsetof(CnxState, joinFlags) == 0x36cU, "the SDK's connection manager");
static_assert(offsetof(CnxState, reassociate) == 0x370U && sizeof(CnxState) == 0x378U, "the SDK's connection manager");
static_assert(offsetof(station_config, bssid_set) == 0x60U, "the SDK's station configuration");
static_assert(sizeof(System_Event_t) == 0x2cU, "the SDK's event");

namespace {

  template<typename T>
  T& field(void* base, uint32_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  template<typename T>
  const T& field(const void* base, uint32_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
  }

  constexpr uint32_t nodeQos = 2U;                // node + 8: the station associated with WMM
  constexpr int lockRefused = 3;
  constexpr int requesterConnect = 2;
  constexpr int requesterChannel = 3;
  constexpr uint32_t typeConnect = 0x10fU;        // scan_start() types: every channel, once
  constexpr uint32_t typeDesiredOnly = 0x8000U;
  constexpr uint32_t typeNoProbeSsid = 0xc000U;
  constexpr uint32_t typePassive = 0x4000U;
  constexpr uint32_t flagAttached = 0x02U;
  constexpr uint32_t flagConnecting = 0x10U;
  constexpr uint32_t joinedFlags = 0x140U;
  constexpr uint8_t slotInUse = 0x01U;
  constexpr uint8_t slotLeft = 0x02U;
  constexpr uint32_t channelPassive = 0x200U;
  constexpr uint16_t aidMask = 0x3fffU;
  constexpr uint16_t aidFlags = 0xc000U;
  constexpr uint8_t keyMgmtWep = 1U;
  constexpr uint8_t keyMgmtWps = 4U;
  constexpr uint8_t cipherWep40 = 7U;
  constexpr uint8_t cipherWep104 = 8U;
  constexpr int stationKeyEntry = 4;
  constexpr int statusUnspecified = 17;           // an association refused: no room
  constexpr int noApFoundLimit = 5;
  constexpr uint8_t noApFoundReason = 201U;
  constexpr int eventTask = 0x15;
  constexpr uint32_t handshakeMs = 10000U;
  constexpr uint32_t enterpriseMs = 40000U;
  constexpr uint32_t wpsMs = 30000U;
  constexpr uint32_t retryMs = 1000U;
  constexpr uint32_t apProbeMs = 500U;
  constexpr uint8_t apProbesUnicast = 3U;
  constexpr uint8_t apProbesMax = 5U;
  constexpr uint32_t beaconWatchIntervals = 30U;
  constexpr uint32_t ledPeriodMs = 50U;
  constexpr uint8_t channelHintMax = 13U;

  // Soft AP event flags: bit 0 inside the "station connected" callback, bit 1 the callback asked
  // to refuse the station, bit 2 the event goes through the event task.
  uint8_t softApEvents = 4U;
  constexpr uint8_t eventInCallback = 1U;
  constexpr uint8_t eventDeny = 2U;
  constexpr uint8_t eventPost = 4U;

  CnxState state;
  ETSTimer channelSwitchTimer;

  alignas(4) const char sourceFile[] PROGMEM = "esp8266Net80211Cnx.cpp";
  alignas(4) const char stopScanText[] PROGMEM = "Station stop, stop scan\n";
  alignas(4) const char reconnectText[] PROGMEM = "reconnect\n";
  alignas(4) const char noApText[] PROGMEM = "no %s found, reconnect after 1s\n";
  alignas(4) const char switchText[] PROGMEM = "switch to channel %d\n";
  alignas(4) const char beaconTimeoutText[] PROGMEM = "bcn_timout,ap_probe_send_start\n";
  alignas(4) const char probeOverText[] PROGMEM = "ap_probe_send over, rest wifi status to disassoc\n";
  alignas(4) const char leaveText[] PROGMEM = "station: %02x:%02x:%02x:%02x:%02x:%02x leave, AID = %d\n";
  alignas(4) const char maxConnectionText[] PROGMEM = "max connection!\n";
  alignas(4) const char alreadyText[] PROGMEM = "err already associed!\n";
  alignas(4) const char joinText[] PROGMEM = "station: %02x:%02x:%02x:%02x:%02x:%02x join, AID = %d\n";

  uint8_t* stationVif() { return field<uint8_t*>(g_ic, 0x10); }
  uint8_t* softApVif() { return field<uint8_t*>(g_ic, 0x14); }
  uint8_t* stationConfig() { return g_ic + 0x20c; }
  const uint8_t* configuredSsid() { return g_ic + 0x21c; }
  uint8_t configuredSsidLength() { return g_ic[0x218]; }
  ETSTimer* connectTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 4); }
  ETSTimer* beaconTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 0x18); }
  uint8_t*& vifNode(uint8_t* vif) { return field<uint8_t*>(vif, 0x90); }
  const uint8_t* channelOf(const uint8_t* candidate) { return field<const uint8_t*>(candidate, 0x78); }
  uint8_t*& keyBuffer(uint32_t index) { return field<uint8_t*>(g_ic, 0x18c + index * 4U); }
  uint8_t*& softApStation(uint32_t index) { return field<uint8_t*>(softApVif(), 0x98 + index * 4U); }
  uint8_t softApMax() { return g_ic[0x344]; }
  uint16_t& softApAids() { return field<uint16_t>(g_ic, 0x1da); }
  uint8_t scanState() { return gScanStruct[0x46]; }

  // The channel the station last connected on, kept in an RTC register for a quick reconnect:
  // 1 in the high half when it is valid.
  volatile uint32_t& channelHint() { return *reinterpret_cast<volatile uint32_t*>(0x60000e00U + 0x3f4U); }
  constexpr uint32_t channelHintValid = 0x10000U;
  volatile uint32_t& scanRegister() { return *reinterpret_cast<volatile uint32_t*>(0x3ff1fe00U + 0x26cU); }
  constexpr uint32_t scanRegisterBit = 0x10U;
  volatile uint32_t& macClock() { return *reinterpret_cast<volatile uint32_t*>(0x60000600U + 0x24U); }

  bool isZeroAddress(const uint8_t* address) {
    for(size_t i = 0U; i < 6U; i++) {
      // cppcheck-suppress useStlAlgorithm ; the loop is shorter than std::all_of here
      if(address[i] != 0U) { return false; }
    }
    return true;
  }

  void armOnce(ETSTimer* timer, ETSTimerFunc* fn, void* arg, uint32_t ms) {
    ets_timer_disarm(timer);
    ets_timer_setfn(timer, fn, arg);
    ets_timer_arm_new(timer, static_cast<int>(ms), 0, 1);
  }

  bool reconnectPolicy() { return wifi_station_get_reconnect_policy(); }

  void connectAgainIn(uint8_t* vif, uint32_t ms) { armOnce(connectTimer(vif), cnx_connect_timeout, nullptr, ms); }

  // Hands an event to the application through the event task; it is freed if the task's queue
  // refuses it.
  void postEvent(uint32_t id, System_Event_t* event, int line) {
    if(ets_post(eventTask, id, reinterpret_cast<ETSParam>(event))) { vPortFree(event, sourceFile, line); }
  }

  System_Event_t* newEvent(uint32_t id, int line) {
    if(event_cb == nullptr) { return nullptr; }
    System_Event_t* const event = static_cast<System_Event_t*>(pvPortZalloc(sizeof(System_Event_t), sourceFile, line));
    if(event != nullptr) { event->event = id; }
    return event;
  }

  void setCurrentChannel(const uint8_t* channel) {
    ets_intr_lock();
    if(field<const uint8_t*>(g_ic, 0x12c) != channel) { BcnEb_update = 1U; }
    field<const uint8_t*>(g_ic, 0x12c) = channel;
    ets_intr_unlock();
  }

  void cnxBeaconTimeout(void* /*arg*/) {
    uint8_t* const vif = stationVif();
    sdkPrintf(beaconTimeoutText);
    vif[0x40] = 0U;
    ets_timer_setfn(beaconTimer(vif), mgd_probe_send_timeout, nullptr);
    send_ap_probe();
  }

  void softApStationEvent(uint32_t id, const uint8_t* node, int line) {
    System_Event_t* const event = newEvent(id, line);
    if(event == nullptr) { return; }
    memcpy(event->event_info.sta_connected.mac, node, 6);
    event->event_info.sta_connected.aid = static_cast<uint8_t>(field<uint16_t>(node, 0x1a));
    postEvent(id, event, line);
  }

  // The WPA or RSN element is kept only when the profile is of its kind and it fits the
  // candidate's field.
  void keepSecurityElement(uint8_t* candidate, const Input::Beacon* params) {
    const uint8_t keyProfile = g_ic[0x23d];
    const uint8_t* element = nullptr;
    if(params->rsn != nullptr && (keyProfile == 4U || keyProfile == 5U || keyProfile == 7U)) {
      element = params->rsn;
    } else if(params->wpa != nullptr && (keyProfile == 2U || keyProfile == 3U || keyProfile == 6U)) {
      element = params->wpa;
    }
    const uint8_t length = (element != nullptr) ? Cnx::elementLength(element) : 0U;
    if(length != 0U) { memcpy(candidate + 0x25, element, length); }
    candidate[0x24] = length;
  }

  // Reports a change of the access point's security, and, while not scanning, connects again.
  void followSecurityChange() {
    const uint8_t security = auth_type & 0x0fU;
    const uint8_t before = auth_type >> 4U;
    if(security == before) { return; }
    System_Event_t* const event = newEvent(EVENT_STAMODE_AUTHMODE_CHANGE, __LINE__);
    if(event != nullptr) {
      event->event_info.auth_change.old_mode = before;
      event->event_info.auth_change.new_mode = security;
      postEvent(EVENT_STAMODE_AUTHMODE_CHANGE, event, __LINE__);
    }
    if((scanState() & 1U) == 0U && reconnectPolicy() && field<uint32_t>(g_ic, 0x580) == 0U) { connectAgainIn(stationVif(), retryMs); }
  }

} // namespace

void cnx_attach(uint8_t* ic) {
  memset(&state, 0, sizeof(state));
  field<CnxState*>(ic, 0) = &state;
  state.weights = Cnx::weighAll;
  state.flags |= flagAttached;
  (void)ppRegisterTxCallback(reinterpret_cast<void*>(cnx_probe_rc_tx_cb), 0);
}

void cnx_sta_connect_led_timer_cb(void* /*arg*/) {
  const uint32_t pin = g_ic[0x216] & 0x1fU;
  const uint32_t level = g_ic[0x217];
  const uint32_t off = ((level & 1U) == 0U) ? 1U : 0U;
  gpio_output_set(level << pin, off << pin, static_cast<uint32_t>(1U) << pin, 0U);
  g_ic[0x217] = static_cast<uint8_t>(off);
}

void cnx_sta_connect_cmd(const uint8_t* config, uint8_t channel) {
  if(g_ic[0x215] == 1U && g_ic[0x214] == 1U) {
    ets_timer_disarm(&sta_con_timer);
    ets_timer_setfn(&sta_con_timer, cnx_sta_connect_led_timer_cb, nullptr);
    ets_timer_arm_new(&sta_con_timer, static_cast<int>(ledPeriodMs), 1, 1);
  }
  scanRegister() |= scanRegisterBit;
  if(config[0xa9] != 0U) {
    wDev_SetRxPolicy(2, 0, config + 0xaa);
  } else {
    wDev_SetRxPolicy(0, 0, nullptr);
  }
  scan_remove_bssid();
  uint32_t type = typeConnect;
  if(channel != 0U) {
    scan_set_desChan(channel);
    type = typeDesiredOnly;
  }
  if((state.options & 1U) != 0U) {
    type |= typeNoProbeSsid;
  } else {
    scan_add_probe_ssid(0U, config + 0x10, config[0xc], 1U);
  }
  cnx_start_connect(type);
}

void cnx_sta_scan_cmd(const struct scan_config* config, ScanDone callback, void* argument) {
  if((field<uint32_t>(stationVif(), 0xd0) & 0x2000000U) == 0U) {
    sdkPrintf(stopScanText);
    return;
  }
  scan_remove_probe_ssid(0U);
  if(config == nullptr) {
    scan_add_probe_ssid(1U, nullptr, 0U, 2U);
    scan_remove_bssid();
    scan_hidden_ssid(0U);
    wDev_SetRxPolicy(0, 0, nullptr);
    (void)scan_start(typeConnect, 3U, callback, argument);
    return;
  }
  if(config->ssid != nullptr) {
    // The length goes as a byte; scan_add_probe_ssid() keeps no more than an SSID's 32 of it.
    scan_add_probe_ssid(1U, config->ssid, static_cast<uint8_t>(strlen(reinterpret_cast<const char*>(config->ssid))), 1U);
  } else {
    scan_add_probe_ssid(1U, nullptr, 0U, 2U);
  }
  if(config->bssid != nullptr) {
    scan_add_bssid(config->bssid);
  } else {
    scan_remove_bssid();
  }
  uint32_t type = typeConnect;
  if(config->channel != 0U && config->channel <= channelHintMax) {
    scan_set_desChan(config->channel);
    type = typeDesiredOnly;
  }
  scan_hidden_ssid((config->show_hidden != 0U) ? 1U : 0U);
  if(config->scan_type == WIFI_SCAN_TYPE_PASSIVE) {
    type |= typePassive;
    scan_set_pas_duration((config->scan_time.passive != 0U) ? config->scan_time.passive : 360U);
  } else {
    type &= ~typePassive;
    if(config->scan_type == WIFI_SCAN_TYPE_ACTIVE && config->scan_time.active.max != 0U) {
      scan_set_act_duration(config->scan_time.active.min, config->scan_time.active.max);
    } else {
      scan_set_act_duration(60U, 120U);
    }
  }
  (void)scan_start(type, 3U, callback, argument);
}

void cnx_start_connect(uint32_t type) {
  uint8_t* const vif = stationVif();
  backup_ni_connect_status = vif[0xd2];
  if(vif[0xd1] == 0U) { vif[0xd2] = 1U; }
  vif[0xd0] = 1U;
  field<uint32_t>(vif, 0x50) &= ~0x40U;
  state.flags |= flagConnecting;
  scan_hidden_ssid(0U);
  if(type == 0U) {
    (void)cnx_traverse_rc_list(cnx_start_handoff_cb, 0);
  } else {
    (void)scan_start(type, requesterConnect, cnx_start_handoff_cb, nullptr);
  }
}

int cnx_traverse_rc_list(ScanDone done, int /*argument*/) {
  g_cnx_probe_rc_list_cb = done;
  if(chm_acquire_lock(requesterConnect, cnx_traverse_rc_lis_done, nullptr) != 0) { return 1; }
  const uint8_t* const candidate = cnx_get_next_rc();
  if(candidate == nullptr) {
    cnx_traverse_rc_lis_done(nullptr, 0);
  } else {
    cnx_probe_rc(candidate, 0);
  }
  return 2;
}

void cnx_probe_rc(const void* candidateArg, int /*status*/) {
  const uint8_t* const candidate = static_cast<const uint8_t*>(candidateArg);
  const uint8_t* const netif = field<const uint8_t*>(stationVif(), 0);
  if(chm_get_current_channel() == channelOf(candidate)) {
    (void)ieee80211_send_probereq(const_cast<uint8_t*>(candidate), netif + 0x33, candidate, candidate, configuredSsid(), configuredSsidLength(), 0U);
  } else {
    (void)chm_start_op(channelOf(candidate), 0U, 0U, cnx_probe_rc, nullptr, candidate);
  }
}

void cnx_probe_rc_tx_cb(const uint8_t* m) {
  const uint8_t* const wh = field<const uint8_t*>(m, 0x10);
  uint8_t* const candidate = cnx_rc_search(wh + 0x10);
  if(candidate != nullptr) {
    if(field<const uint8_t*>(m, 0x24)[0xf] == 1U) {
      cnx_rc_update_age(candidate, 5, Cnx::metricSet);
    } else {
      cnx_rc_update_state_metric(candidate, -3, Cnx::metricAdd);
    }
  }
  const uint8_t* const next = cnx_get_next_rc();
  if(next == nullptr) {
    cnx_traverse_rc_lis_done(nullptr, 0);
  } else {
    cnx_probe_rc(next, 0);
  }
}

void cnx_traverse_rc_lis_done(const void* /*argument*/, int status) {
  state.next = 0U;
  const ScanDone done = g_cnx_probe_rc_list_cb;
  chm_return_home_channel();
  chm_release_lock();
  if(done != nullptr) { done(nullptr, status); }
}

void cnx_connect_timeout(void* /*arg*/) {
  uint8_t* const vif = stationVif();
  sdkPrintf(reconnectText);
  if(field<uint32_t>(vif, 0x44) != 0U) {
    reconnect_flag = 1U;
    (void)ieee80211_sta_new_state(g_ic, 0, 0);
    reconnect_flag = 0U;
  }
  const uint32_t hint = channelHint();
  const uint8_t channel = static_cast<uint8_t>(hint & 0xffU);
  cnx_sta_connect_cmd(stationConfig(), ((hint >> 16U) == 1U && channel <= channelHintMax) ? channel : 0U);
}

void cnx_auth_timeout(void* /*arg*/) {
  (void)ieee80211_sta_new_state(g_ic, 0, 2);
  if(reconnectPolicy()) { cnx_connect_timeout(nullptr); }
}

void cnx_assoc_timeout(void* /*arg*/) {
  (void)ieee80211_sta_new_state(g_ic, 0, 4);
  if(reconnectPolicy()) { cnx_connect_timeout(nullptr); }
}

void cnx_handshake_timeout(void* /*arg*/) {
  if(g_ic[0x1de] == 4U) {
    g_ic[0x1de] = 0U;
    const uint8_t* const hooks = field<const uint8_t*>(g_ic, 0x1e4);
    if(hooks != nullptr && field<void (*)()>(hooks, 0x10) != nullptr) { field<void (*)()>(hooks, 0x10)(); }
  }
  (void)ieee80211_sta_new_state(g_ic, 0, 2);
  if(reconnectPolicy()) { cnx_connect_timeout(nullptr); }
}

void cnx_start_handoff_cb(void* /*argument*/, int status) {
  if(status == 0) { (void)cnx_do_handoff(); }
}

int cnx_do_handoff() {
  uint8_t* const vif = stationVif();
  state.flags |= flagConnecting;
  uint8_t* const candidate = cnx_choose_rc();
  if(candidate == nullptr) {
    no_ap_found_index++;
    if(no_ap_found_index == noApFoundLimit) {
      // A configured BSSID that keeps not being found is given up for this session.
      struct station_config config;
      (void)wifi_station_get_config(&config);
      if(config.bssid_set == 1U) {
        config.bssid_set = 0U;
        (void)wifi_station_set_config_current(&config);
      }
    }
    System_Event_t* const event = newEvent(EVENT_STAMODE_DISCONNECTED, __LINE__);
    if(event != nullptr) {
      Event_StaMode_Disconnected_t& info = event->event_info.disconnected;
      memset(info.bssid, 0, sizeof(info.bssid));
      memcpy(info.ssid, configuredSsid(), 32);
      info.ssid_len = configuredSsidLength();
      info.reason = noApFoundReason;
      postEvent(noApFoundReason, event, __LINE__);
    }
    if(vif[0xd0] != 0U || vif[0xd2] != 0U) {
      if(vif[0xd2] != 2U) {
        sta_status_set(3U);
        if(reconnectPolicy()) { sdkPrintf(noApText, configuredSsid()); }
      }
      channelHint() = channelHintValid;
      if(reconnectPolicy()) { connectAgainIn(vif, retryMs); }
    }
    return 0;
  }
  cnx_remove_rc_except(candidate);
  if(vif[0xd2] == 3U) {
    vif[0xd2] = 1U;
    vif[0xd1] = 0U;
  }
  const int result = cnx_connect_to_bss(candidate);
  if(result == 0) {
    state.flags &= ~flagConnecting;
  } else if(result == 1) {
    state.joinFlags |= joinedFlags;
  }
  return result;
}

void cnx_csa_fn(void* candidate) {
  sdkPrintf(switchText, g_ic[0x20a]);
  if(candidate != nullptr) {
    (void)cnx_connect_to_bss(static_cast<uint8_t*>(candidate));
  } else {
    if(chm_acquire_lock(requesterChannel, nullptr, nullptr) != 0) { return; }
    // receiveChannelSwitch() takes only a channel of the table, 1 to 14.
    const uint8_t* const channel = g_ic + 0x78 + 12U * g_ic[0x20a];
    if(chm_start_op(channel, 0U, 0U, nullptr, nullptr, nullptr) == 0) { setCurrentChannel(channel); }
  }
  g_ic[0x208] = 0U;
}

int cnx_connect_to_bss(uint8_t* candidate) {
  if(state.current != nullptr && candidate == state.current && channelOf(candidate) == chm_get_current_channel()) {
    state.joinFlags |= joinedFlags;
    stationVif()[0xd2] = backup_ni_connect_status;
    return 0;
  }
  if(candidate == nullptr) { return 1; }
  ets_intr_lock();
  if(g_ic[0x214] == 3U && g_ic[0x200] != 0U && g_ic[0x208] != 1U && chm_get_current_channel() != channelOf(candidate)) {
    // The soft AP announces the station's channel to its own stations before following it.
    g_ic[0x208] = 1U;
    g_ic[0x209] = 3U;
    field<uint8_t*>(g_ic, 0x204) = candidate;
    g_ic[0x20a] = ieee80211_chan2ieee(channelOf(candidate));
    ets_intr_unlock();
    armOnce(&channelSwitchTimer, cnx_csa_fn, candidate, (g_ic[0x209] + 1U) * field<uint16_t>(candidate, 0x1c));
    return 0;
  }
  ets_intr_unlock();
  field<uint16_t>(candidate, 0x1a) = 0U;
  uint16_t sequence = 0U;
  while(sequence == 0U) { sequence = static_cast<uint16_t>(os_random() & 0xfffU); }
  field<uint16_t>(candidate, 0x9c) = sequence;
  candidate[0xe8] = stationKeyEntry;
  setCurrentChannel(channelOf(candidate));
  state.connectStart = macClock();
  if(chm_get_current_channel() == channelOf(candidate)) {
    cnx_connect_op(candidate, 0);
    return 2;
  }
  if(chm_acquire_lock(requesterChannel, cnx_connect_op, candidate) != 0) { return 1; }
  (void)chm_start_op(channelOf(candidate), 0U, 0U, cnx_connect_op, cnx_connect_op, candidate);
  return 2;
}

void cnx_connect_op(const void* candidateArg, int status) {
  uint8_t* const candidate = static_cast<uint8_t*>(const_cast<void*>(candidateArg));
  const uint8_t sequence[8] = {};
  chm_release_lock();
  if(status != 0) { return; }
  constexpr int keyEntries[] = { 2, 3, 6, 7, 8, 9 };
  for(const int entry : keyEntries) { wDev_remove_KeyEntry(entry); }
  if(g_ic[0x23d] == keyMgmtWep) {
    const uint8_t cipher = g_ic[0x23e];
    if(cipher == cipherWep40 || cipher == cipherWep104) {
      const int algorithm = (cipher == cipherWep40) ? 1 : 5;
      const int length = (cipher == cipherWep40) ? 5 : 13;
      (void)ppInstallKey(algorithm, candidate, 0, 1, sequence, sizeof(sequence), g_ic + 0x2a5, length, 5);
      (void)ppInstallKey(algorithm, candidate, 1, 1, sequence, sizeof(sequence), g_ic + 0x2a5, length, 6);
      candidate[0xe9] = 4U;
    }
  } else {
    wpa_config_profile(g_ic);
    wpa_config_bss(g_ic, candidate);
    candidate[0xe9] = 0xffU;
    memset(candidate + 0xeb, 0xff, 4);
  }
  (void)scan_get_type();
  const bool reassociate = state.left != nullptr && !isZeroAddress(state.left);
  ieee80211_mlme_connect_bss(candidate, stationConfig(), reassociate ? 1 : 0, (reassociate && state.reassociate != 0U) ? 0 : 1);
}

uint8_t* cnx_choose_rc() {
  uint32_t utilities[Cnx::candidateSlots] = {};
  bool bssidMatches[Cnx::candidateSlots] = {};
  const size_t count = (state.count < Cnx::candidateSlots) ? state.count : Cnx::candidateSlots;
  for(size_t i = 0U; i < count; i++) {
    bssidMatches[i] = g_ic[0x2b5] != 0U && memcmp(g_ic + 0x2b6, state.list[i], 6) == 0;
    utilities[i] = cnx_cal_rc_util(state.list[i]);
  }
  const int chosen = Cnx::choose(utilities, bssidMatches, count);
  return (chosen < 0) ? nullptr : state.list[chosen];
}

uint32_t cnx_cal_rc_util(const uint8_t* candidate) {
  return Cnx::utility(state.weights, static_cast<int8_t>(candidate[0x6e]), static_cast<int8_t>(candidate[0x6f]), static_cast<int8_t>(candidate[0x71]), candidate[0x74]);
}

uint8_t* cnx_bss_alloc(const uint8_t* /*bssid*/, int rssi, int security) {
  if(rssi < static_cast<int8_t>(g_ic[0x6a4]) || static_cast<uint32_t>(security) < g_ic[0x6a5]) { return nullptr; }
  bool free[Cnx::candidateSlots] = {};
  bool current[Cnx::candidateSlots] = {};
  uint32_t utilities[Cnx::candidateSlots] = {};
  for(size_t i = 0U; i < Cnx::candidateSlots; i++) {
    const uint8_t* const slot = state.slots[i];
    free[i] = isZeroAddress(slot);
    current[i] = slot == state.current;
    utilities[i] = cnx_cal_rc_util(slot);
  }
  const int chosen = Cnx::evict(free, current, utilities, Cnx::candidateSlots);
  if(chosen < 0) { return nullptr; }
  uint8_t* const slot = state.slots[chosen];
  if(!isZeroAddress(slot)) { cnx_remove_rc(slot); }
  slot[6] |= slotInUse;
  return slot;
}

uint8_t* cnx_rc_search(const uint8_t* bssid) {
  for(size_t i = 0U; i < state.count && i < Cnx::candidateSlots; i++) {
    if(state.list[i] != nullptr && memcmp(state.list[i], bssid, 6) == 0) { return state.list[i]; }
  }
  return nullptr;
}

uint8_t* cnx_get_next_rc() {
  while(state.next < state.count && state.next < Cnx::candidateSlots) {
    uint8_t* const candidate = state.list[state.next];
    state.next++;
    if((field<uint32_t>(channelOf(candidate), 0) & channelPassive) == 0U) { return candidate; }
  }
  return nullptr;
}

int cnx_add_rc(uint8_t* candidate) {
  const void* channels[Cnx::candidateSlots] = {};
  for(size_t i = 0U; i < state.count && i < Cnx::candidateSlots; i++) { channels[i] = channelOf(state.list[i]); }
  const int position = Cnx::insertPosition(channels, state.count, channelOf(candidate));
  if(position < 0) { return -1; }
  for(size_t i = state.count; i > static_cast<size_t>(position); i--) { state.list[i] = state.list[i - 1U]; }
  state.list[position] = candidate;
  state.count++;
  return 0;
}

void cnx_remove_all_rc() {
  for(size_t i = 0U; i < state.count && i < Cnx::candidateSlots; i++) {
    memset(state.list[i], 0, candidateSize);
    state.list[i] = nullptr;
  }
  state.count = 0U;
}

void cnx_remove_rc(uint8_t* candidate) {
  size_t i = 0U;
  for(; i < state.count; i++) {
    if(state.list[i] == candidate) {
      memset(candidate, 0, candidateSize);
      state.list[i] = nullptr;
      state.count--;
      break;
    }
  }
  for(; i < state.count && i + 1U < Cnx::candidateSlots; i++) { state.list[i] = state.list[i + 1U]; }
}

void cnx_remove_rc_except(uint8_t* candidate) {
  for(size_t i = 0U; i < state.count && i < Cnx::candidateSlots; i++) {
    if(state.list[i] != candidate) {
      memset(state.list[i], 0, candidateSize);
      state.list[i] = nullptr;
    }
  }
  state.list[0] = candidate;
  state.count = 1U;
}

void cnx_rc_update_rssi(uint8_t* candidate, int rssi, int average) {
  candidate[0x70] = static_cast<uint8_t>(rssi);
  int8_t smoothed = static_cast<int8_t>(candidate[0x6e]);
  int8_t trend = static_cast<int8_t>(candidate[0x6f]);
  Cnx::updateRssi(smoothed, trend, rssi, average != 0);
  candidate[0x6e] = static_cast<uint8_t>(smoothed);
  candidate[0x6f] = static_cast<uint8_t>(trend);
  if(smoothed == 0) { cnx_process_handoff_trigger(candidate, 4); }
  if(trend < 0) { cnx_process_handoff_trigger(candidate, 8); }
}

void cnx_rc_update_state_metric(uint8_t* candidate, int metric, int mode) {
  const bool current = candidate == state.current;
  const int8_t value = Cnx::nextStateMetric(static_cast<int8_t>(candidate[0x71]), metric, mode, current);
  candidate[0x71] = static_cast<uint8_t>(value);
  if(value != 0) { return; }
  if(current) {
    cnx_process_handoff_trigger(candidate, 2);
  } else {
    cnx_remove_rc(candidate);
  }
}

void cnx_rc_update_age(uint8_t* candidate, int age, int mode) {
  const int8_t value = Cnx::nextAge(static_cast<int8_t>(candidate[0x73]), age, mode);
  candidate[0x73] = static_cast<uint8_t>(value);
  if(value == 0) { cnx_process_handoff_trigger(candidate, 1); }
}

void cnx_update_bss(uint8_t* candidate, const Input::Beacon* params, const uint8_t* wh) {
  memcpy(candidate, wh + 0x10, 6);
  ieee80211_setup_rateset(candidate + 0x45, params->rates, params->xrates, 0xf);
}

int ieee80211_is_11b_rate(const Input::Beacon* params) { return Input::only11bRates(params->rates, params->xrates) ? 1 : 0; }

void cnx_update_bss_more(uint8_t* candidate, const Input::Beacon* params, int probeResponse) {
  const bool current = state.current == candidate;
  field<uint16_t>(candidate, 0x1c) = params->interval;
  if(probeResponse == 0 && params->tim != nullptr) {
    if(current) { cnx_process_tim(candidate); }
    candidate[0x23] = params->tim[2];
    candidate[0x22] = params->tim[3];
  }
  field<uint16_t>(candidate, 0x20) = params->erp;
  memcpy(candidate + 0x10, params->timestamp, 8);
  const uint32_t capability = params->capability;
  if(((static_cast<uint32_t>(field<uint16_t>(candidate, 0x1e)) ^ capability) & 0x400U) != 0U && current) { ieee80211_set_shortslottime(g_ic, capability & 0x400U); }
  field<uint16_t>(candidate, 0x1e) = params->capability;
  if(params->wme != nullptr) {
    if(ieee80211_parse_wmeparams(candidate, params->wme) > 0 && current) { ieee80211_wme_updateparams(candidate, candidate + 0x55); }
  } else if(candidate[0x55] != 0U) {
    memset(candidate + 0x55, 0, 25);
  }
  keepSecurityElement(candidate, params);
  ieee80211_regdomain_update(candidate, params->country);
  (void)ieee80211_setup_rates(candidate, params->rates, params->xrates, 0);
  ieee80211_phy_init((ieee80211_is_11b_rate(params) != 0 || wifi_get_phy_mode() == PHY_MODE_11B) ? 1 : 2);
  if(params->htcap != nullptr && params->htinfo != nullptr && (field<uint32_t>(g_ic, 0x540) & 0x80000U) != 0U) {
    uint8_t* const vif = stationVif();
    field<const uint8_t*>(vif, 0xd4) = channelOf(candidate);
    ieee80211_ht_updateparams(vif, params->htcap, params->htinfo);
  }
  followSecurityChange();
}

void cnx_sta_leave(uint8_t* vif, uint8_t* node) {
  uint8_t* const netif = field<uint8_t*>(vif, 0);
  pm_keep_active_disable();
  if(field<uint16_t>(node, 0x1a) != 0U) { ic_set_sta(0, 0, node, 0, static_cast<int>(field<uint16_t>(node, 0x1a) & 0xfffU), ieee80211_phy_type_get(), 0, 0); }
  sdkNetifSetDown(netif);
  if((netif[0x39] & 8U) != 0U) {
    sdkDhcpRelease(netif);
    sdkDhcpStop(netif);
    sdkDhcpCleanup(netif);
  }
  memset(netif + 4, 0, 12);                       // the address, the mask and the gateway
  wDev_remove_KeyEntry_all_cnx(0);
  const uint32_t buffers[] = { node[0xe8], 0U, 1U };
  for(const uint32_t index : buffers) {
    if(keyBuffer(index) != nullptr) {
      vPortFree(keyBuffer(index), sourceFile, __LINE__);
      keyBuffer(index) = nullptr;
    }
  }
  wDev_SetRxPolicy(0, 0, nullptr);
  state.flags = flagAttached;
  if((node[6] & slotLeft) != 0U) {
    node[6] &= static_cast<uint8_t>(~slotLeft);
    cnx_rc_update_state_metric(node, -7, Cnx::metricAdd);
    state.left = node;
  }
  cnx_remove_rc(node);
  state.current = nullptr;
  field<uint32_t>(node, 8) &= ~1U;
  vifNode(vif) = nullptr;
}

void send_ap_probe() {
  uint8_t* const vif = stationVif();
  const uint8_t* const netif = field<const uint8_t*>(vif, 0);
  uint8_t* const node = vifNode(vif);
  if(netif == nullptr || node == nullptr) {
    vif[0x40] = apProbesMax;
  } else {
    const uint8_t* const to = (vif[0x40] < apProbesUnicast) ? node : ethbroadcast;
    (void)ieee80211_send_probereq(node, netif + 0x33, to, to, configuredSsid(), configuredSsidLength(), 0U);
  }
  vif[0x40]++;
  ets_timer_disarm(beaconTimer(vif));
  ets_timer_arm_new(beaconTimer(vif), static_cast<int>(apProbeMs), 0, 1);
}

void mgd_probe_send_timeout(void* /*arg*/) {
  uint8_t* const vif = stationVif();
  const uint8_t probes = vif[0x40];
  if(probes == 0U) {
    // The access point answered: back to watching its beacons.
    armOnce(beaconTimer(vif), cnxBeaconTimeout, nullptr, beaconWatchIntervals * field<uint16_t>(vifNode(vif), 0x1c));
  } else if(probes < apProbesMax) {
    ets_timer_setfn(beaconTimer(vif), mgd_probe_send_timeout, nullptr);
    send_ap_probe();
  } else {
    ets_timer_setfn(beaconTimer(vif), cnxBeaconTimeout, nullptr);
    sdkPrintf(probeOverText);
    (void)ieee80211_sta_new_state(g_ic, 0, 1);
    if((scanState() & 1U) != 0U) {
      vif[0xd0] = 3U;
      vif[0xd2] = 3U;
      vif[0xd1] = 0U;
    } else {
      vif[0xd0] = 0U;
      vif[0xd2] = 0U;
      vif[0xd1] = 0U;
      if(reconnectPolicy()) { cnx_sta_connect_cmd(stationConfig(), 0U); }
    }
  }
}

void cnx_sta_associated(uint8_t* vif, uint8_t* node, bool /*reassociated*/) {
  ic_set_sta(0, 1, node, 0, static_cast<int>(field<uint16_t>(node, 0x1a) & 0xfffU), ieee80211_phy_type_get(), 0, 0);
  pm_keep_active_enable();
  channelHint() = channelOf(node)[6] | channelHintValid;
  ets_timer_disarm(beaconTimer(vif));
  ets_timer_setfn(beaconTimer(vif), cnxBeaconTimeout, nullptr);
  ETSTimer* const handshake = connectTimer(vif);
  ets_timer_disarm(handshake);
  ets_timer_setfn(handshake, cnx_handshake_timeout, nullptr);
  const uint8_t* const wpsHooks = field<const uint8_t*>(g_ic, 0x1e4);
  if(field<uint32_t>(g_ic, 0x57c) != 0U && field<uint32_t>(g_ic, 0x580) == 1U) {
    ets_timer_arm_new(handshake, static_cast<int>(enterpriseMs), 0, 1);
    const uint8_t* const hooks = field<const uint8_t*>(g_ic, 0x1e8);
    if(hooks != nullptr && field<void (*)()>(hooks, 0xc) != nullptr) { field<void (*)()>(hooks, 0xc)(); }
  } else if(g_ic[0x23d] == keyMgmtWps) {
    if(wpsHooks == nullptr || field<int (*)()>(wpsHooks, 0xc) == nullptr) { return; }
    if(field<int (*)()>(wpsHooks, 0xc)() != 0) {
      ets_timer_arm_new(handshake, static_cast<int>(retryMs), 0, 1);
      return;
    }
    ets_timer_arm_new(handshake, static_cast<int>(wpsMs), 0, 1);
    if(field<void (*)()>(wpsHooks, 4) != nullptr) { field<void (*)()>(wpsHooks, 4)(); }
  } else {
    ets_timer_arm_new(handshake, static_cast<int>(handshakeMs), 0, 1);
  }
}

uint8_t* cnx_node_alloc(const uint8_t* address) {
  for(uint32_t index = 1U; index <= softApMax() + 1U; index++) {
    uint8_t*& slot = softApStation(index);
    if(slot != nullptr) { continue; }
    slot = static_cast<uint8_t*>(pvPortZalloc(candidateSize, sourceFile, __LINE__));
    if(slot == nullptr) { return nullptr; }
    slot[0xe8] = static_cast<uint8_t>(index + 7U);
    memcpy(slot, address, 6);
    return slot;
  }
  return nullptr;
}

void cnx_node_remove(uint8_t* node) {
  for(uint32_t index = 1U; index <= softApMax() + 1U; index++) {
    uint8_t*& slot = softApStation(index);
    if(slot != node) { continue; }
    wDev_remove_KeyEntry(node[0xe8] + 2);
    wpa_auth_sta_deinit(field<void*>(node, 0xe4));
    vPortFree(keyBuffer(node[0xe8]), sourceFile, __LINE__);
    keyBuffer(node[0xe8]) = nullptr;
    pwrsave_flushq(node, 1);
    vPortFree(node, sourceFile, __LINE__);
    slot = nullptr;
    return;
  }
}

uint8_t* cnx_node_search(const uint8_t* address) {
  // A group address is the soft AP's own node.
  if((address[0] & 1U) != 0U) { return softApStation(0); }
  for(uint32_t index = 0U; index <= softApMax() + 1U; index++) {
    uint8_t* const node = softApStation(index);
    if(node != nullptr && memcmp(address, node, 6) == 0) { return node; }
  }
  return nullptr;
}

void cnx_node_leave(uint8_t* vif, uint8_t* node) {
  ets_timer_disarm(&field<ETSTimer>(node, 0xf0));
  if(field<uint8_t*>(vif, 0x98) == node) { return; }
  const uint16_t aid = field<uint16_t>(node, 0x1a);
  if((aid & aidMask) == 0U) {
    sdkPrintf(maxConnectionText);
  } else {
    sdkPrintf(leaveText, node[0], node[1], node[2], node[3], node[4], node[5], aid & aidMask);
  }
  if(aid != 0U) {
    softApStationEvent(EVENT_SOFTAPMODE_STADISCONNECTED, node, __LINE__);
    ic_set_sta(1, 0, node, static_cast<int>(aid & 0xfffU), static_cast<int>(aid & 0xfffU), ieee80211_phy_type_get(), 0, 0);
    softApAids() &= static_cast<uint16_t>(~(1U << (aid & 0x1fU)));
    field<uint16_t>(node, 0x1a) = 0U;
  }
  cnx_node_remove(node);
}

bool wifi_softap_staconnected_event_policy(int post) {
  if(post == 1) {
    softApEvents |= eventPost;
  } else if(post == 0) {
    softApEvents &= static_cast<uint8_t>(~eventPost);
  } else {
    return false;
  }
  return true;
}

bool wifi_softap_toomany_deny() {
  const uint8_t mode = wifi_get_opmode();
  if(mode != STATION_MODE && mode != NULL_MODE && (softApEvents & eventInCallback) != 0U) {
    softApEvents |= eventDeny;
    return true;
  }
  return false;
}

void Esp8266Net80211::Cnx::joinStation(uint8_t* vif, uint8_t* node, int subtype, const uint8_t* element, size_t length) {
  auto refuse = [vif, node, subtype]() -> void {
    (void)ieee80211_send_mgmt(vif, subtype, statusUnspecified);
    cnx_node_leave(vif, node);
  };
  if(memcmp(node, ethbroadcast, 6) == 0) {
    (void)ieee80211_send_mgmt(vif, subtype, statusUnspecified);
    sdkPrintf(maxConnectionText);
    cnx_node_leave(vif, node);
    return;
  }
  uint32_t aids = softApAids();
  if(((aids >> (static_cast<uint32_t>(field<uint16_t>(node, 0x1a)) & 0x1fU)) & 1U) != 0U) {
    sdkPrintf(alreadyText);
    refuse();
    return;
  }
  if(field<uint16_t>(node, 0x1a) == 0U) {
    uint32_t aid = 1U;
    while(aid <= softApMax() && ((aids >> aid) & 1U) != 0U) { aid++; }
    if(aid > softApMax()) {
      refuse();
      return;
    }
    field<uint16_t>(node, 0x1a) = static_cast<uint16_t>(aid | aidFlags);
    aids |= static_cast<uint32_t>(1U) << aid;
    softApAids() = static_cast<uint16_t>(aids);
    ic_set_sta(1, 1, node, static_cast<int>(aid), static_cast<int>(aid), ieee80211_phy_type_get(), 0, 0);
  }
  sdkPrintf(joinText, node[0], node[1], node[2], node[3], node[4], node[5], field<uint16_t>(node, 0x1a) & aidMask);
  if(event_cb != nullptr) {
    // The callback may call wifi_softap_toomany_deny() to refuse the station.
    softApEvents |= eventInCallback;
    System_Event_t* const event = static_cast<System_Event_t*>(pvPortZalloc(sizeof(System_Event_t), sourceFile, __LINE__));
    if(event != nullptr) {
      event->event = EVENT_SOFTAPMODE_STACONNECTED;
      memcpy(event->event_info.sta_connected.mac, node, 6);
      event->event_info.sta_connected.aid = static_cast<uint8_t>(field<uint16_t>(node, 0x1a));
      if((softApEvents & eventPost) != 0U) {
        postEvent(EVENT_SOFTAPMODE_STACONNECTED, event, __LINE__);
      } else {
        reinterpret_cast<wifi_event_handler_cb_t>(event_cb)(event);
        vPortFree(event, sourceFile, __LINE__);
      }
    }
  }
  const bool deny = (softApEvents & eventDeny) != 0U;
  softApEvents &= eventPost;
  if(deny) {
    refuse();
    return;
  }
  // The response goes out as the access point's own node, with the station's address, AID and
  // WMM flag for the time it takes.
  uint8_t* const own = vifNode(vif);
  const uint32_t ownFlags = field<uint32_t>(own, 8);
  memcpy(own, node, 6);
  field<uint16_t>(own, 0x1a) = field<uint16_t>(node, 0x1a);
  field<uint32_t>(own, 8) = (ownFlags & ~nodeQos) | (field<uint32_t>(node, 8) & nodeQos);
  (void)ieee80211_send_mgmt(vif, subtype, 0U);
  memset(own, 0xff, 6);
  field<uint16_t>(own, 0x1a) = 0U;
  field<uint32_t>(own, 8) = ownFlags;
  const uint8_t* const elements = field<const uint8_t*>(vif, 0xcc);
  if(elements == nullptr) { return; }
  void* const authenticator = field<void*>(elements, 0x18);
  if(field<uint32_t>(authenticator, 4) != 0U) {
    wpa_auth_sta_deinit(field<void*>(node, 0xe4));
    field<void*>(node, 0xe4) = wpa_auth_sta_init(authenticator, node);
    if(field<void*>(node, 0xe4) == nullptr) { return; }
    if(wpa_validate_wpa_ie(authenticator, field<void*>(node, 0xe4), element, length) != 0) { return; }
  }
  (void)wpa_auth_sta_associated(authenticator, field<void*>(node, 0xe4));
  node[0x18] = 1U;                                // EAPOL only until the 4-way handshake
}

void cnx_node_join(uint8_t* vif, uint8_t* node, int subtype) { Esp8266Net80211::Cnx::joinStation(vif, node, subtype, node + 0x25, node[0x24]); }

void cnx_process_tim(uint8_t* /*candidate*/) {}

void cnx_process_handoff_trigger(uint8_t* /*candidate*/, int /*reason*/) {}

#endif // ARDUINO_ARCH_ESP8266
