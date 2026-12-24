#ifdef ARDUINO_ARCH_ESP8266

// The wifi half of the SDK's libmain user_interface.o, in source: the wifi_* calls over the system
// parameters (live at g_ic + 0x20c, saved to the parameter sectors), the station's five AP slots
// and their PMK cache, the soft AP configuration, DHCP, the user IEs, rates, channel, country,
// promiscuous mode, and the event task that hands System_Event_t to the user's callback. The
// lwIP calls take the SDK's own netif, so they go to the core's lwIP 1.4 glue by their bare names.
#ifndef NONOSDK22x_190703
#error "esp8266MainWifi replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266MainInterface.hpp"

extern "C" {

uint8_t dhcps_flag = 1U;
uint8_t dhcpc_flag = 1U;
uint8_t reconnect_internal = 1U;
wifi_event_handler_cb_t event_cb;
uint8_t status_led_output_level;
uint8_t default_interface;
uint8_t OpmodChgIsOnGoing;
wifi_promiscuous_cb_t promiscuous_cb;
ETSEvent event_TaskQueue[32];
extern const char default_ssid[];
alignas(4) const char default_ssid[] PROGMEM = "ESP-%02X%02X%02X";

extern uint8_t user_init_flag;
extern uint8_t BcnEb_update;
extern uint8_t no_ap_found_index;
extern uint16_t scannum;
extern char* wifi_station_hostname;
extern uint8_t wifi_station_default_hostname;
extern ETSTimer sta_con_timer;
extern uint8_t deep_sleep_flag;

void wifi_station_set_default_hostname(const uint8_t* mac);
bool wifi_station_restore_config();
bool wifi_station_ap_check(uint8_t count);
void wifi_station_save_pmk2cache();
void wifi_station_save_bssid();
bool wifi_softap_cacl_mac(uint8_t* destination, const uint8_t* source);
bool wifi_softap_set_default_ssid();
bool wifi_softap_set_station_info(const uint8_t* mac, const uint32_t* address);
bool wifi_softap_deauth(const uint8_t* mac);
bool wifi_softap_get_beacon_only_mode();
bool wifi_softap_set_beacon_only_mode(bool enable);
uint32_t* wifi_get_user_ie(uint8_t type);
void wifi_enable_6m_rate(uint8_t enable);
void wifi_station_dhcpc_event();
bool wifi_adjust_ap_chan();
bool system_overclock();
bool system_restoreclock();
bool system_get_string_from_flash(const char* source, char* destination, uint16_t size);

void* eagle_lwip_getif(uint32_t index);
void eagle_lwip_if_free(void* vif);
void wifi_station_start();
void wifi_station_stop();
void wifi_softap_start(uint32_t restart);
void wifi_softap_stop(uint32_t restart);
void wifi_mode_set(uint8_t mode);
int get_fpm_auto_sleep_flag();
void cnx_sta_connect_cmd(void* config, uint32_t channel);
void cnx_sta_scan_cmd(scan_config* config, scan_done_cb_t callback, void* argument);
void cnx_node_leave(void* vif, void* node);
void scan_cancel();
void ieee80211_sta_new_state(void* ic, int state, int argument);
void ic_set_vif(int a, int b, int c, int d, int e);
int8_t ic_get_rssi(int interface, const uint8_t* node);
int ieee80211_send_mgmt(void* vif, int subtype, int argument);
int ieee80211_freedom_output(void* vif, uint8_t* buffer, int length, bool systemSequence);
void ieee80211_phy_init(uint32_t mode);
void ieee80211_ht_attach(void* ic);
uint8_t ieee80211_regdomain_max_chan();
uint8_t ieee80211_regdomain_min_chan();
bool ieee80211_regdomain_chan_in_range(uint8_t channel);
const void* ieee80211_regdomain_get_country();
int ieee80211_rfid_locp_recv_open();
void ieee80211_rfid_locp_recv_close();
int register_ieee80211_rfid_locp_recv_cb(rfid_locp_cb_t callback);
void unregister_ieee80211_rfid_locp_recv_cb();
int rc_set_rate_limit_id(uint8_t mode, uint8_t interface, uint8_t maximum, uint8_t minimum);
const uint8_t* chm_get_current_channel();
void chm_set_current_channel(void* channel);
void wDev_Set_Beacon_Int(uint32_t interval);
void wDev_SetMacAddress(int index, const uint8_t* mac);
void wDevDisableRx();
void wDevEnableRx();
void wdev_go_sniffer();
void wdev_exit_sniffer();
void pm_set_sleep_type_from_upper(uint8_t type);
sleep_type_t pm_get_sleep_type();
void pm_set_gpio_wakeup_pin(uint32_t pin, GPIO_INT_TYPE type);
void pm_clear_gpio_wakeup_pin();
int hexstr2bin(const char* hex, uint8_t* buffer, size_t length);
int pbkdf2_sha1(const char* passphrase, const uint8_t* ssid, size_t ssidLength, int iterations, uint8_t* buffer, size_t length);
}

int sdkDhcpStart(void* netif) asm("dhcp_start");
void sdkDhcpStop(void* netif) asm("dhcp_stop");
void sdkDhcpCleanup(void* netif) asm("dhcp_cleanup");
void sdkDhcpsStart(ip_info* info) asm("dhcps_start");
void sdkDhcpsStop() asm("dhcps_stop");
void sdkNetifSetDefault(void* netif) asm("netif_set_default");
void sdkNetifSetAddr(void* netif, const ip_addr_t* address, const ip_addr_t* netmask, const ip_addr_t* gateway) asm("netif_set_addr");
extern void* sdkNetifDefault asm("netif_default");

// Laid out as app_main.c defines it: the soft AP's and the station's address, then their MACs.
struct InterfaceAddresses {
  ip_info accessPoint;
  ip_info station;
  uint8_t accessPointMac[6] = {};
  uint8_t stationMac[6] = {};
};
extern "C" InterfaceAddresses info;

using namespace esp8266MainInterface;

namespace {

  inline volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  // The system parameters, by offset. The station keeps its current AP at kSsid on, and up to five
  // AP slots (kSlot, its BSSID at kSlotBssidSet and its PMK at kSlotPmk); the soft AP's own
  // configuration starts at kApSsidLength.
  constexpr size_t kOpmode = 8U;
  constexpr size_t kSsidLength = 12U;
  constexpr size_t kSsid = 16U;
  constexpr size_t kPmkInvalid = 54U;
  constexpr size_t kPassword = 55U;
  constexpr size_t kPasswordEnd = 119U;
  constexpr size_t kPmk = 120U;
  constexpr size_t kBssidSet = 169U;
  constexpr size_t kBssid = 170U;
  constexpr size_t kApSsidLength = 0xb0U;
  constexpr size_t kApSsid = 0xb4U;
  constexpr size_t kApPassword = 0xd4U;
  constexpr size_t kApPasswordEnd = 0x114U;
  constexpr size_t kApPsk = 0x115U;
  constexpr size_t kApChannel = 0x135U;
  constexpr size_t kApAuthmode = 0x136U;
  constexpr size_t kApHidden = 0x137U;
  constexpr size_t kApMaxConnection = 0x138U;
  constexpr size_t kApNumber = 0x13cU;
  constexpr size_t kCurrentAp = 0x13dU;
  constexpr size_t kSlot = 0x140U;
  constexpr size_t kSlotSize = 100U;
  constexpr size_t kSlotSsid = 4U;
  constexpr size_t kSlotPassword = 36U;
  constexpr size_t kAutoConnect = 0x340U;
  constexpr size_t kPhyMode = 0x344U;
  constexpr size_t kSlotBssidSet = 0x348U;
  constexpr size_t kSlotBssidSize = 7U;
  constexpr size_t kBeaconInterval = 0x36cU;
  constexpr size_t kSlotPmk = 0x3e4U;
  constexpr size_t kRssiThreshold = 0x498U;
  constexpr size_t kAuthThreshold = 0x499U;
  constexpr size_t kPhyHt = 0x334U;
  constexpr uint8_t apSlots = 5U;
  constexpr uint8_t emptySlot = 0xffU;

  // g_ic: the station's and the soft AP's vif, the live system parameters, and the special mode
  // (1 promiscuous, 2 beacon only) the radio is in.
  constexpr size_t gStation = 16U;
  constexpr size_t gAccessPoint = 20U;
  constexpr size_t gChannels = 120U;
  constexpr size_t gChannel = 0x12cU;
  constexpr size_t gCountry = 0x130U;
  constexpr size_t gUserIe = 0x164U;
  constexpr size_t gUserIeCallback = 0x178U;
  constexpr size_t gScan = 0x17cU;
  constexpr size_t gStationList = 0x184U;
  constexpr size_t gStationListLast = 0x188U;
  constexpr size_t gSpecialMode = 0x1deU;
  constexpr size_t gFreedomCallback = 0x1ecU;
  constexpr size_t g6mRate = 0x1f9U;
  constexpr size_t gFixedRateMask = 0x1faU;
  constexpr size_t gFixedRate = 0x1fbU;
  constexpr size_t gSupRateMin = 0x1fcU;
  constexpr size_t gSupRateMax = 0x1fdU;
  constexpr size_t gLimitRateMask = 0x1feU;
  constexpr size_t gParams = 0x20cU;
  constexpr size_t gOpmode = 0x214U;
  constexpr size_t gLedInstalled = 0x215U;
  constexpr size_t gLedPin = 0x216U;
  constexpr size_t gLedOn = 0x217U;

  // A vif: its netif, its connect state at + 210, the nodes of its associated stations at
  // + 152 by AID (0 the BSS). A node has its MAC at 0, its AID at + 26 and its address at + 0x108.
  constexpr size_t vifTimer = 4U;
  constexpr size_t vifTimer2 = 24U;
  constexpr size_t vifBss = 68U;
  constexpr size_t vifDestination = 72U;
  constexpr size_t vifNode = 144U;
  constexpr size_t vifNodes = 152U;
  constexpr size_t vifState = 208U;
  constexpr size_t vifState2 = 209U;
  constexpr size_t vifStatus = 210U;
  constexpr size_t nodeFlags = 8U;
  constexpr size_t nodeAid = 26U;
  constexpr size_t nodeAddress = 0x108U;
  constexpr size_t netifAddress = 4U;
  constexpr size_t netifHostname = 44U;
  constexpr size_t netifMac = 51U;
  constexpr size_t netifFlags = 57U;

  constexpr uint32_t rtcChannelHint = 0x600011f4U;
  constexpr uint32_t rtcDhcpTries = 0x600011e0U;
  constexpr uint32_t wdevFilter = 0x3ff2006cU;
  constexpr uint8_t eventTaskPriority = 21U;
  constexpr uint8_t eventQueueLength = 32U;
  constexpr uint16_t defaultBeaconInterval = 100U;
  constexpr uint16_t maximumBeaconInterval = 60000U;
  constexpr uint8_t maximumConnections = 8U;
  constexpr uint8_t defaultSsidLength = 10U;
  constexpr int pskIterations = 4096;
  constexpr uint8_t maximumUserIe = 247U;
  constexpr int deauthenticate = 0xc0;
  constexpr int reasonLeaving = 2;

  alignas(4) const char errorParameterText[] PROGMEM = "error parameter\n";
  alignas(4) const char currentRouterText[] PROGMEM = "current_router_id is %d\n";
  alignas(4) const char nullCountryText[] PROGMEM = "null country\n";

  bool stationConfigSave;
  bool eventTaskReady;
  uint8_t nextSlot;

  uint8_t* liveParams() { return &g_ic[gParams]; }

  uint8_t* stationVif() { return field<uint8_t*>(g_ic, gStation); }
  uint8_t* accessPointVif() { return field<uint8_t*>(g_ic, gAccessPoint); }

  bool specialMode() { return g_ic[gSpecialMode] != 0U; }

  bool hasStation(uint8_t mode) { return mode == STATION_MODE || mode == STATIONAP_MODE; }
  bool hasAccessPoint(uint8_t mode) { return mode == SOFTAP_MODE || mode == STATIONAP_MODE; }

  // The saved parameters, read into a heap copy; nullptr without the memory for it.
  uint8_t* loadParams(int line) {
    uint8_t* const params = static_cast<uint8_t*>(pvPortMalloc(sysParamSize, sourceFile, line));
    if(params != nullptr) { system_param_load(paramSector(), 0U, params, sysParamSize); }
    return params;
  }

  void saveParams(uint8_t* params) { system_param_save_with_protect(paramSector(), params, sysParamSize); }

  void freeParams(uint8_t* params, int line) { vPortFree(params, sourceFile, line); }

  // Posts an event to the event task, which frees it after the user's callback.
  void postEvent(uint32_t* event, uint32_t type, int line) {
    event[0] = type;
    if(etsPost(eventTaskPriority, type, reinterpret_cast<uint32_t>(event)) != 0U) { vPortFree(event, sourceFile, line); }
  }

  uint32_t* allocEvent(int line) { return static_cast<uint32_t*>(pvPortZalloc(sizeof(System_Event_t), sourceFile, line)); }

  void* stationNetif() { return *reinterpret_cast<void**>(stationVif()); }

  void setChannel(uint8_t* channel) {
    ets_intr_lock();
    if(field<uint8_t*>(g_ic, gChannel) != channel) { BcnEb_update = 1U; }
    field<uint8_t*>(g_ic, gChannel) = channel;
    ets_intr_unlock();
    chm_set_current_channel(channel);
  }

  // The opmode the saved parameters (current false) or the running SDK (true) hold; above 3, 2.
  uint8_t readOpmode(bool current) {
    uint8_t* const params = current ? liveParams() : loadParams(0x704);
    if(params == nullptr) { return 0U; }
    uint8_t mode = params[kOpmode];
    if(mode >= 4U) { mode = SOFTAP_MODE; }
    if(!current) { freeParams(params, 0x70e); }
    return mode;
  }

  // Stops the interfaces mode leaves out and starts those it has.
  void switchOpmode(uint8_t mode) {
    if(mode >= 4U) { mode = SOFTAP_MODE; }
    if(mode == STATION_MODE || mode == NULL_MODE) { wifi_softap_stop(0U); }
    if(mode == SOFTAP_MODE || mode == NULL_MODE) { wifi_station_stop(); }
    wifi_mode_set(mode);
    if(hasStation(mode)) { wifi_station_start(); }
    if(hasAccessPoint(mode)) { wifi_softap_start(0U); }
    if(mode == STATION_MODE) { sdkNetifSetDefault(stationNetif()); }
  }

  uint8_t* slot(uint8_t* params, uint32_t index) { return params + kSlot + (index * kSlotSize); }
  uint8_t* slotBssid(uint8_t* params, uint32_t index) { return params + kSlotBssidSet + (index * kSlotBssidSize); }
  uint8_t* slotPmk(uint8_t* params, uint32_t index) { return params + kSlotPmk + (index * 32U); }

  // Makes AP slot index the station's current AP: its SSID and password, the PMK cached for them,
  // the BSSID the station is held to, and the scan threshold.
  void useSlot(uint8_t* params, const station_config* config, uint8_t index, bool save) {
    params[kCurrentAp] = index;
    uint32_t length = static_cast<uint32_t>(ets_strlen(reinterpret_cast<const char*>(config->ssid)));
    if(length > 32U) { length = 32U; }
    uint8_t* const entry = slot(params, index);
    field<uint32_t>(entry, 0) = length;
    ets_memcpy(entry + kSlotSsid, config->ssid, 32U);
    ets_memcpy(entry + kSlotPassword, config->password, 64U);
    if(ets_memcmp(params + kSsid, config->ssid, 32U) == 0 && ets_memcmp(params + kPassword, config->password, 64U) == 0) {
      if(slotPmk(params, index)[0] != emptySlot) {
        ets_memcpy(params + kPmk, slotPmk(params, index), 32U);
        params[kPmkInvalid] = 0U;
      } else {
        params[kPmkInvalid] = 1U;
      }
    } else {
      ets_memset(slotPmk(params, index), emptySlot, 32U);
      params[kPmkInvalid] = 1U;
    }
    field<uint32_t>(params, kSsidLength) = field<uint32_t>(entry, 0);
    ets_memcpy(params + kSsid, config->ssid, 32U);
    ets_memcpy(params + kPassword, config->password, 64U);
    params[kPasswordEnd] = 0U;
    reg(rtcChannelHint) = 0x10000U;
    if(config->bssid_set == 1U) {
      params[kBssidSet] = 1U;
      slotBssid(params, index)[0] = 1U;
      ets_memcpy(params + kBssid, config->bssid, 6U);
      ets_memcpy(slotBssid(params, index) + 1, config->bssid, 6U);
    } else {
      params[kBssidSet] = 0U;
      slotBssid(params, index)[0] = 0U;
    }
    params[kRssiThreshold] = static_cast<uint8_t>((config->threshold.rssi < 0) ? config->threshold.rssi : -127);
    params[kAuthThreshold] = static_cast<uint8_t>((static_cast<uint32_t>(config->threshold.authmode) < 4U) ? static_cast<uint32_t>(config->threshold.authmode) : 0U);
    if(save) { saveParams(params); }
  }

  // Puts config in the slot that already holds it, else in the first empty one, else in the
  // next by turn.
  void storeStationConfig(uint8_t* params, const station_config* config, bool save) {
    const uint8_t count = params[kApNumber];
    for(uint8_t i = 0; i < count; ++i) {
      const uint8_t* const entry = slot(params, i);
      if(ets_memcmp(entry + kSlotSsid, config->ssid, 32U) != 0 || ets_memcmp(entry + kSlotPassword, config->password, 64U) != 0) { continue; }
      if(config->bssid_set == 1U && ets_memcmp(slotBssid(params, i) + 1, config->bssid, 6U) != 0) { continue; }
      if(static_cast<uint8_t>(config->threshold.rssi) != params[kRssiThreshold] || static_cast<uint32_t>(config->threshold.authmode) != params[kAuthThreshold]) {
        continue;
      }
      if(slotBssid(params, i)[0] == 1U && config->bssid_set != 1U) { continue; }
      if(params[kCurrentAp] != i) { useSlot(params, config, i, save); }
      return;
    }
    for(uint8_t i = 0; i < count; ++i) {
      if(slot(params, i)[kSlotSsid] == emptySlot) {
        useSlot(params, config, i, save);
        return;
      }
    }
    if(nextSlot == count) { nextSlot = 0U; }
    useSlot(params, config, nextSlot, save);
    nextSlot = static_cast<uint8_t>(nextSlot + 1U);
  }

  bool readStationConfig(station_config* config, bool current) {
    if(config == nullptr) { return false; }
    uint8_t* const params = current ? liveParams() : loadParams(0x86f);
    if(params == nullptr) { return false; }
    if(field<uint32_t>(params, kSsidLength) == 0xffffffffU) {
      ets_bzero(params + kSsidLength, 36U);
      ets_bzero(params + kPassword, 64U);
    }
    if(params[kBssidSet] >= 2U) { params[kBssidSet] = 0U; }
    ets_memcpy(config->ssid, params + kSsid, 32U);
    ets_memcpy(config->password, params + kPassword, 64U);
    config->bssid_set = params[kBssidSet];
    ets_memcpy(config->bssid, params + kBssid, 6U);
    if(!current) { freeParams(params, 0x886); }
    return true;
  }

  // Fills an unset soft AP SSID with ESP-XXXXXX from the soft AP's MAC.
  void defaultAccessPointSsid(uint8_t* params) {
    char format[20];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled from flash
    system_get_string_from_flash(default_ssid, format, sizeof(format));
    uint8_t mac[6];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled by wifi_get_macaddr
    wifi_get_macaddr(SOFTAP_IF, mac);
    ets_bzero(params + kApSsidLength, 36U);
    ets_sprintf(reinterpret_cast<char*>(params + kApSsid), format, mac[3], mac[4], mac[5]);
    field<uint32_t>(params, kApSsidLength) = defaultSsidLength;
  }

  bool readAccessPointConfig(softap_config* config, bool current) {
    if(config == nullptr) { return false; }
    uint8_t* const params = current ? liveParams() : loadParams(0xba0);
    if(params == nullptr) { return false; }
    const uint8_t authmode = params[kApAuthmode];
    if(authmode >= AUTH_MAX || authmode == AUTH_WEP) {
      config->authmode = AUTH_OPEN;
      ets_bzero(params + kApPassword, 64U);
    } else {
      config->authmode = static_cast<AUTH_MODE>(authmode);
    }
    if(field<uint32_t>(params, kApSsidLength) == 0xffffffffU || params[kApSsid] == emptySlot) { defaultAccessPointSsid(params); }
    ets_memcpy(config->ssid, params + kApSsid, 32U);
    ets_memcpy(config->password, params + kApPassword, 64U);
    const int32_t length = static_cast<int32_t>(field<uint32_t>(params, kApSsidLength));
    config->ssid_len = static_cast<uint8_t>((length > 32 || length < 1) ? 0 : length);
    const uint8_t channel = params[kApChannel];
    config->channel = (channel > ieee80211_regdomain_max_chan() || channel == 0U) ? 1U : channel;
    config->ssid_hidden = (params[kApHidden] < 2U) ? params[kApHidden] : 0U;
    config->max_connection = (params[kApMaxConnection] > maximumConnections) ? maximumConnections : params[kApMaxConnection];
    const uint16_t interval = field<uint16_t>(params, kBeaconInterval);
    config->beacon_interval = (interval > maximumBeaconInterval || interval < 100U) ? defaultBeaconInterval : interval;
    if(!current) { freeParams(params, 0xbe0); }
    return true;
  }

  enum class AccessPointChange : uint8_t {
    none,
    keepPsk,
    derivePsk,
  };

  // What config changes against the stored soft AP: nothing, or settings that keep the PSK, or
  // the SSID, the password or a move off an open network, which need it derived again.
  AccessPointChange accessPointChange(const uint8_t* params, const softap_config* config) {
    if(ets_memcmp(params + kApSsid, config->ssid, 32U) != 0 || ets_memcmp(params + kApPassword, config->password, 64U) != 0) { return AccessPointChange::derivePsk; }
    const uint32_t stored = params[kApAuthmode];
    const uint32_t wanted = static_cast<uint32_t>(config->authmode);
    if(wanted != stored) {
      const bool secured = wanted == AUTH_WPA_PSK || wanted == AUTH_WPA2_PSK || wanted == AUTH_WPA_WPA2_PSK;
      return (stored == AUTH_OPEN && secured) ? AccessPointChange::derivePsk : AccessPointChange::keepPsk;
    }
    if(config->channel == params[kApChannel] && config->max_connection == params[kApMaxConnection] && config->ssid_hidden == params[kApHidden] &&
       config->beacon_interval == field<uint16_t>(params, kBeaconInterval)) {
      return AccessPointChange::none;
    }
    return AccessPointChange::keepPsk;
  }

  // The SSID of config, or the default one when config leaves it unset.
  void storeAccessPointSsid(uint8_t* params, const softap_config* config) {
    if(config->ssid[0] == emptySlot && config->ssid[1] == emptySlot) {
      wifi_softap_set_default_ssid();
      return;
    }
    uint32_t length = config->ssid_len;
    if(length == 0U) { length = static_cast<uint8_t>(ets_strlen(reinterpret_cast<const char*>(config->ssid))); }
    if(length > 32U) { length = 32U; }
    field<uint32_t>(params, kApSsidLength) = length;
    ets_memcpy(params + kApSsid, config->ssid, 32U);
  }

  // A running soft AP takes a new configuration by a restart; in a special mode only its beacon
  // is rebuilt.
  void restartAccessPoint() {
    if(!specialMode()) {
      wifi_softap_stop(0U);
      wifi_softap_start(0U);
    } else {
      BcnEb_update = 1U;
    }
  }

  // Stores config as the soft AP's; with save false it also takes effect: the beacon interval,
  // and a restart of a running soft AP. The PSK is derived again only when the SSID, the
  // password or a move off an open network calls for it.
  bool storeAccessPointConfig(uint8_t* params, const softap_config* config, bool save) {
    const AccessPointChange change = accessPointChange(params, config);
    if(change == AccessPointChange::none) { return true; }
    const bool derive = change == AccessPointChange::derivePsk;
    const char* const password = reinterpret_cast<const char*>(config->password);
    if(static_cast<uint32_t>(config->authmode) >= AUTH_WPA_PSK) {
      const int length = ets_strlen(password);
      if(length < 8) { return false; }
      if(length >= 64 && hexstr2bin(password, params + kApPsk, 32U) == -1) { return false; }
    }
    storeAccessPointSsid(params, config);
    ets_memcpy(params + kApPassword, config->password, 64U);
    params[kApPasswordEnd] = 0U;
    const uint32_t authmode = static_cast<uint32_t>(config->authmode);
    params[kApAuthmode] = static_cast<uint8_t>((authmode >= 6U || authmode == AUTH_WEP) ? 0U : authmode);
    params[kApChannel] = ieee80211_regdomain_chan_in_range(config->channel) ? config->channel : ieee80211_regdomain_min_chan();
    params[kApHidden] = (config->ssid_hidden < 2U) ? config->ssid_hidden : 0U;
    params[kApMaxConnection] = (config->max_connection > maximumConnections) ? maximumConnections : config->max_connection;
    uint16_t interval = config->beacon_interval;
    if(interval > maximumBeaconInterval || interval < 100U) { interval = defaultBeaconInterval; }
    field<uint16_t>(params, kBeaconInterval) = interval;
    if(!save) { wDev_Set_Beacon_Int(static_cast<uint32_t>(static_cast<uint16_t>(interval / 100U)) * 0x19000U); }
    if(authmode >= AUTH_WPA_PSK && ets_strlen(reinterpret_cast<const char*>(params + kApPassword)) < 64 && derive) {
      system_overclock();
      pbkdf2_sha1(reinterpret_cast<const char*>(params + kApPassword), params + kApSsid, field<uint32_t>(params, kApSsidLength), pskIterations, params + kApPsk, 32U);
      system_restoreclock();
    }
    if(save) {
      saveParams(params);
    } else if(accessPointVif() != nullptr) {
      restartAccessPoint();
    }
    return true;
  }

  uint8_t* node(uint8_t* vif, uint32_t aid) { return field<uint8_t*>(vif, vifNodes + (aid * 4U)); }

  // The AIDs a node table holds: 1 to the soft AP's maximum connections, plus one.
  uint32_t lastAid() { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(liveParams()[kApMaxConnection])) + 1); }

  bool aidsValid() { return (liveParams()[kApMaxConnection] & 0x80U) == 0U; }

  void eventTask(ETSEvent* event) {
    System_Event_t* const payload = reinterpret_cast<System_Event_t*>(event->par);
    if(event_cb != nullptr && payload != nullptr) {
      event_cb(payload);
      vPortFree(payload, sourceFile, 0x1052);
    }
  }

  // A user IE slot: the frame type it goes in, the vendor OUI, and the IE itself.
  struct UserIe {
    uint8_t type;
    uint8_t oui[3];
    uint8_t* data;
    uint8_t length;
  };

}  // namespace

namespace esp8266MainInterface {

  // wifi_station_set_config's work, held by system_func1 while the radio sleeps.
  bool applyStationConfig(station_config* config, bool save) {
    const uint8_t mode = wifi_get_opmode();
    if(config == nullptr || !hasStation(mode)) { return false; }
    no_ap_found_index = 0U;
    if(system_func1(3U) == -1) {
      ets_memcpy(&deferredStation.config, config, sizeof(station_config));
      deferredStation.save = save;
      return true;
    }
    if(save) {
      uint8_t* const params = loadParams(0x993);
      if(params == nullptr) { return false; }
      storeStationConfig(params, config, true);
      freeParams(params, 0x99a);
    }
    storeStationConfig(liveParams(), config, false);
    return true;
  }

  bool applyAccessPointConfig(softap_config* config, bool save) {
    const uint8_t mode = wifi_get_opmode();
    if(config == nullptr || !hasAccessPoint(mode) || g_ic[gSpecialMode] == 1U) { return false; }
    if(system_func1(6U) == -1) {
      ets_memcpy(&deferredAccessPoint.config, config, sizeof(softap_config));
      deferredAccessPoint.save = save;
      return true;
    }
    if(save) {
      uint8_t* const params = loadParams(0xc89);
      if(params == nullptr) { return false; }
      storeAccessPointConfig(params, config, true);
      freeParams(params, 0xc90);
    }
    return storeAccessPointConfig(liveParams(), config, false);
  }

  // Switches the interfaces to mode, saves it if asked, and posts EVENT_OPMODE_CHANGED.
  bool applyOpmode(uint8_t mode, bool save) {
    if(mode >= 4U || specialMode()) { return false; }
    if(system_func1(5U) == -1) {
      deferredOpmode.mode = mode;
      deferredOpmode.save = save;
      return true;
    }
    uint8_t* const params = loadParams(0x7a8);
    if(params == nullptr) { return false; }
    const uint8_t previous = g_ic[gOpmode];
    if(mode != previous) {
      g_ic[gOpmode] = mode;
      OpmodChgIsOnGoing = 1U;
      if(user_init_flag == 1U) { switchOpmode(mode); }
      g_ic[gOpmode] = mode;
      OpmodChgIsOnGoing = 0U;
    }
    if(save && params[kOpmode] != mode) {
      params[kOpmode] = mode;
      saveParams(params);
      g_ic[gOpmode] = mode;
    }
    freeParams(params, 0x7c1);
    if(event_cb != nullptr) {
      uint32_t* const event = allocEvent(0x7c5);
      if(event != nullptr) {
        reinterpret_cast<uint8_t*>(event)[4] = previous;
        reinterpret_cast<uint8_t*>(event)[5] = g_ic[gOpmode];
        postEvent(event, EVENT_OPMODE_CHANGED, 0x7cd);
      }
    }
    if(mode == NULL_MODE && get_fpm_auto_sleep_flag() == 1) {
      wifi_fpm_set_sleep_type(MODEM_SLEEP_T);
      wifi_fpm_open();
      wifi_fpm_do_sleep(0x0fffffffU);
    }
    return true;
  }

}  // namespace esp8266MainInterface

extern "C" {

bool wifi_softap_dhcps_start() {
  const uint8_t mode = wifi_get_opmode();
  if(!hasAccessPoint(mode) || specialMode()) { return false; }
  if(eagle_lwip_getif(SOFTAP_IF) != nullptr && dhcps_flag == 0U) {
    ip_info address;  // NOLINT(cppcoreguidelines-pro-type-member-init): filled by wifi_get_ip_info
    wifi_get_ip_info(SOFTAP_IF, &address);
    sdkDhcpsStart(&address);
  }
  dhcps_flag = 1U;
  return true;
}

bool wifi_softap_dhcps_stop() {
  const uint8_t mode = wifi_get_opmode();
  if(!hasAccessPoint(mode) || specialMode()) { return false; }
  if(eagle_lwip_getif(SOFTAP_IF) != nullptr && dhcps_flag == 1U) { sdkDhcpsStop(); }
  dhcps_flag = 0U;
  return true;
}

dhcp_status wifi_softap_dhcps_status() { return static_cast<dhcp_status>(dhcps_flag); }

// Starts the DHCP client once the netif is up, from a cleared address.
bool wifi_station_dhcpc_start() {
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || specialMode()) { return false; }
  uint8_t* const netif = static_cast<uint8_t*>(eagle_lwip_getif(STATION_IF));
  if(netif != nullptr && dhcpc_flag == 0U && (netif[netifFlags] & 1U) != 0U) {
    field<uint32_t>(netif, netifAddress) = 0U;
    field<uint32_t>(netif, netifAddress + 4U) = 0U;
    field<uint32_t>(netif, netifAddress + 8U) = 0U;
    if(sdkDhcpStart(netif) != 0) { return false; }
  }
  dhcpc_flag = 1U;
  return true;
}

bool wifi_station_dhcpc_stop() {
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || specialMode()) { return false; }
  void* const netif = eagle_lwip_getif(STATION_IF);
  if(netif != nullptr && dhcpc_flag == 1U) { sdkDhcpStop(netif); }
  dhcpc_flag = 0U;
  return true;
}

// The DHCP client gave up: posts EVENT_STAMODE_DHCP_TIMEOUT and, by the reconnect policy,
// connects again.
void wifi_station_dhcpc_event() {
  if(event_cb != nullptr) {
    void* const netif = eagle_lwip_getif(STATION_IF);
    if(netif != nullptr) {
      sdkDhcpStop(netif);
      sdkDhcpCleanup(netif);
    }
    uint32_t* const event = allocEvent(0x6ce);
    if(event != nullptr) { postEvent(event, EVENT_STAMODE_DHCP_TIMEOUT, 0x6d5); }
  }
  if(wifi_station_get_reconnect_policy()) {
    wifi_station_disconnect();
    wifi_station_connect();
  }
}

bool wifi_station_dhcpc_set_maxtry(uint8_t num) {
  reg(rtcDhcpTries) = num;
  return true;
}

dhcp_status wifi_station_dhcpc_status() { return static_cast<dhcp_status>(dhcpc_flag); }

uint8_t wifi_get_opmode() { return readOpmode(true); }

uint8_t wifi_get_opmode_default() { return readOpmode(false); }

// With both interfaces up: the one set, else the one lwIP's default netif is.
uint8_t wifi_get_broadcast_if() {
  const uint8_t mode = wifi_get_opmode();
  if(mode != STATIONAP_MODE) { return mode; }
  if(default_interface != 0U) { return default_interface; }
  return (sdkNetifDefault == eagle_lwip_getif(STATION_IF)) ? 1U : 2U;
}

bool wifi_set_broadcast_if(uint8_t interface) {
  if(interface == 0U || interface >= 4U) {
    sdkPrintf(errorParameterText);
    return false;
  }
  default_interface = 0U;
  if(interface == 1U) {
    if(!hasStation(wifi_get_opmode()) || stationVif() == nullptr) { return false; }
    sdkNetifSetDefault(stationNetif());
  } else if(interface == 2U) {
    if(!hasAccessPoint(wifi_get_opmode()) || accessPointVif() == nullptr) { return false; }
    sdkNetifSetDefault(*reinterpret_cast<void**>(accessPointVif()));
  } else {
    if(wifi_get_opmode() != STATIONAP_MODE) { return false; }
    default_interface = 3U;
  }
  return true;
}

bool wifi_set_opmode(uint8_t opmode) { return applyOpmode(opmode, true); }

bool wifi_set_opmode_current(uint8_t opmode) { return applyOpmode(opmode, false); }

bool wifi_station_get_config(station_config* config) { return readStationConfig(config, true); }

bool wifi_station_get_config_default(station_config* config) { return readStationConfig(config, false); }

// The AP slots in use, copied to config in slot order; how many.
uint8_t wifi_station_get_ap_info(station_config config[]) {
  uint8_t* const params = liveParams();
  const uint8_t count = params[kApNumber];
  uint8_t found = 0U;
  for(uint8_t i = 0; i < count; ++i) {
    uint8_t* const entry = slot(params, i);
    if(entry[kSlotSsid] == emptySlot) { continue; }
    station_config* const out = &config[found];
    ets_memcpy(out->ssid, entry + kSlotSsid, 32U);
    ets_memcpy(out->password, entry + kSlotPassword, 64U);
    ets_memcpy(out->bssid, slotBssid(params, i) + 1, 6U);
    out->bssid_set = slotBssid(params, i)[0];
    found = static_cast<uint8_t>(found + 1U);
  }
  return found;
}

// Saves how many AP slots the station keeps, from the next boot on.
bool wifi_station_ap_number_set(uint8_t ap_number) {
  const uint8_t mode = wifi_get_opmode();
  if(ap_number > apSlots || ap_number == 0U || !hasStation(mode)) { return false; }
  uint8_t* const params = loadParams(0x8c7);
  if(params == nullptr) { return false; }
  if(params[kApNumber] != ap_number) {
    params[kApNumber] = ap_number;
    saveParams(params);
  }
  freeParams(params, 0x8d3);
  return true;
}

bool wifi_station_set_config(station_config* config) {
  stationConfigSave = true;
  return applyStationConfig(config, true);
}

bool wifi_station_set_config_current(station_config* config) {
  stationConfigSave = false;
  return applyStationConfig(config, false);
}

// The SDK's restore reaches its config setter with no config, which refuses it: nothing changes.
bool wifi_station_restore_config() { return false; }

uint8_t wifi_station_get_current_ap_id() {
  const uint8_t current = liveParams()[kCurrentAp];
  return (current == emptySlot) ? 0U : current;
}

// Whether any of the first count AP slots holds an AP.
bool wifi_station_ap_check(uint8_t count) {
  for(uint8_t i = 0; i < count; ++i) {
    if(slot(liveParams(), i)[kSlotSsid] != emptySlot) { return true; }
  }
  return false;
}

// Connects the station to the AP in slot current_ap_id.
bool wifi_station_ap_change(uint8_t current_ap_id) {
  uint8_t* const params = liveParams();
  const uint8_t count = params[kApNumber];
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || current_ap_id >= count || specialMode()) { return false; }
  if(!wifi_station_ap_check(count)) { return false; }
  uint8_t* const entry = slot(params, current_ap_id);
  if(entry[kSlotSsid] == emptySlot) { return false; }
  sdkPrintf(currentRouterText, current_ap_id);
  if(params[kCurrentAp] == current_ap_id) { return true; }
  params[kCurrentAp] = current_ap_id;
  field<uint32_t>(params, kSsidLength) = field<uint32_t>(entry, 0);
  ets_memcpy(params + kSsid, entry + kSlotSsid, 32U);
  ets_memcpy(params + kPassword, entry + kSlotPassword, 64U);
  params[kPasswordEnd] = 0U;
  uint8_t invalid = 1U;
  if(slotPmk(params, current_ap_id)[0] != emptySlot) {
    ets_memcpy(params + kPmk, slotPmk(params, current_ap_id), 32U);
    invalid = 0U;
  }
  params[kPmkInvalid] = invalid;
  reg(rtcChannelHint) = 0x10000U;
  params[kBssidSet] = slotBssid(params, current_ap_id)[0];
  ets_memcpy(params + kBssid, slotBssid(params, current_ap_id) + 1, 6U);
  wifi_station_disconnect();
  wifi_station_connect();
  return true;
}

bool wifi_station_scan(scan_config* config, scan_done_cb_t cb) {
  const uint8_t* const vif = stationVif();
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || vif == nullptr || specialMode()) { return false; }
  scannum = 0U;
  cnx_sta_scan_cmd(config, cb, &g_ic[gScan]);
  return true;
}

uint8_t wifi_station_get_auto_connect() {
  const uint8_t value = liveParams()[kAutoConnect];
  return (value >= 2U) ? 1U : value;
}

bool wifi_station_set_auto_connect(uint8_t set) {
  uint8_t* const params = loadParams(0xa28);
  if(params == nullptr) { return false; }
  const uint8_t mode = wifi_get_opmode();
  if(set >= 2U || !hasStation(mode)) {
    freeParams(params, 0xa31);
    return false;
  }
  liveParams()[kAutoConnect] = set;
  if(params[kAutoConnect] != set) {
    params[kAutoConnect] = set;
    saveParams(params);
  }
  freeParams(params, 0xa3e);
  return true;
}

// Caches the PMK of the current AP in its slot, and with wifi_station_set_config also in flash.
void wifi_station_save_pmk2cache() {
  uint8_t* const live = liveParams();
  const uint8_t count = live[kApNumber];
  uint8_t index = 0U;
  for(; index < count; ++index) {
    const uint8_t* const entry = slot(live, index);
    if(ets_memcmp(entry + kSlotSsid, live + kSsid, 32U) == 0 && ets_memcmp(entry + kSlotPassword, live + kPassword, 64U) == 0) {
      ets_memcpy(slotPmk(live, index), live + kPmk, 32U);
      break;
    }
  }
  if(!stationConfigSave) { return; }
  uint8_t* const params = loadParams(0xa55);
  if(params == nullptr) { return; }
  ets_memcpy(params + kSsidLength, live + kSsidLength, 164U);
  if(index < count) { ets_memcpy(slotPmk(params, index), slotPmk(live, index), 32U); }
  saveParams(params);
  freeParams(params, 0xa63);
}

void wifi_station_save_bssid() {
  if(!stationConfigSave) { return; }
  uint8_t* const params = loadParams(0xa6b);
  if(params == nullptr) { return; }
  if(ets_memcmp(params + kBssid, liveParams() + kBssid, 6U) != 0) {
    ets_memcpy(params + kBssid, liveParams() + kBssid, 6U);
    saveParams(params);
  }
  freeParams(params, 0xa77);
}

// Connects to the current AP, on the channel the RTC memory remembers from the last connection.
bool wifi_station_connect() {
  const uint8_t* const vif = stationVif();
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || vif == nullptr || specialMode()) { return false; }
  if(system_func1(2U) == -1) { return true; }
  stationVif()[vifState] = 0U;
  stationVif()[vifState2] = 0U;
  const uint32_t length = field<uint32_t>(liveParams(), kSsidLength);
  if(length == 0xffffffffU || length == 0U) { return true; }
  const uint32_t hint = reg(rtcChannelHint);
  const uint32_t channel = hint & 0xffU;
  cnx_sta_connect_cmd(liveParams(), ((hint >> 16U) == 1U && channel <= 13U) ? channel : 0U);
  return true;
}

// Leaves the AP, or stops connecting, and frees the station's netif unless it is kept.
bool wifi_station_disconnect() {
  uint8_t* const vif = stationVif();
  const uint8_t mode = wifi_get_opmode();
  if(vif == nullptr || specialMode()) { return false; }
  if(!hasStation(mode) && OpmodChgIsOnGoing == 0U) { return false; }
  if(system_func1(1U) == -1) { return true; }
  stationVif()[vifState] = 0U;
  stationVif()[vifStatus] = 0U;
  stationVif()[vifState2] = 0U;
  if(deep_sleep_flag == 0U) { reg(rtcChannelHint) = 0x10000U; }
  scan_cancel();
  uint8_t* const current = stationVif();
  if(field<uint32_t>(current, vifBss) != 0U) {
    ieee80211_sta_new_state(g_ic, 0, 0);
  } else {
    ets_timer_disarm(&field<ETSTimer>(current, vifTimer));
    ets_timer_disarm(&field<ETSTimer>(stationVif(), vifTimer2));
  }
  if((field<uint32_t>(stationVif(), vifState) & (1U << 25U)) == 0U) {
    eagle_lwip_if_free(vif);
    ic_set_vif(0, 0, 0, 0, 0);
  }
  return true;
}

// 0xff, outside the enum, without a station, as the SDK returns and its callers test for.
station_status_t wifi_station_get_connect_status() {
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || stationVif() == nullptr) { return static_cast<station_status_t>(0xff); }  // NOLINT(clang-analyzer-optin.core.EnumCastOutOfRange)
  return static_cast<station_status_t>(stationVif()[vifStatus]);
}

bool wifi_station_set_reconnect_policy(bool set) {
  reconnect_internal = set ? 1U : 0U;
  return true;
}

bool wifi_station_get_reconnect_policy() { return reconnect_internal != 0U; }

int8_t wifi_station_get_rssi() {
  const uint8_t mode = wifi_get_opmode();
  if(!hasStation(mode) || stationVif() == nullptr || field<uint32_t>(stationVif(), vifNode) == 0U) { return 31; }
  return ic_get_rssi(0, field<uint8_t*>(stationVif(), vifNode));
}

// The station's hostname, ESP-XXXXXX from mac until one is set.
void wifi_station_set_default_hostname(const uint8_t* mac) {
  if(wifi_station_hostname != nullptr) {
    vPortFree(wifi_station_hostname, sourceFile, 0xb18);
    wifi_station_hostname = nullptr;
  }
  wifi_station_hostname = static_cast<char*>(pvPortMalloc(32U, sourceFile, 0xb1c));
  if(wifi_station_hostname == nullptr) { return; }
  char format[20];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled from flash
  system_get_string_from_flash(default_ssid, format, sizeof(format));
  ets_sprintf(wifi_station_hostname, format, mac[3], mac[4], mac[5]);
}

const char* wifi_station_get_hostname() { return hasStation(wifi_get_opmode()) ? wifi_station_hostname : nullptr; }

bool wifi_station_set_hostname(const char* name) {
  if(name == nullptr) { return false; }
  const int length = ets_strlen(name);
  if(length > 32 || !hasStation(wifi_get_opmode())) { return false; }
  wifi_station_default_hostname = 0U;
  if(wifi_station_hostname != nullptr) {
    vPortFree(wifi_station_hostname, sourceFile, 0xb48);
    wifi_station_hostname = nullptr;
  }
  wifi_station_hostname = static_cast<char*>(pvPortMalloc(static_cast<size_t>(length) + 1U, sourceFile, 0xb4c));
  if(wifi_station_hostname == nullptr) { return false; }
  uint8_t* const netif = static_cast<uint8_t*>(eagle_lwip_getif(STATION_IF));
  ets_strcpy(wifi_station_hostname, name);
  if(netif != nullptr) { field<char*>(netif, netifHostname) = wifi_station_hostname; }
  return true;
}

// A locally administered MAC for the soft AP, derived from the station's.
bool wifi_softap_cacl_mac(uint8_t* destination, const uint8_t* source) {
  if(destination == nullptr || source == nullptr) { return false; }
  ets_memcpy(destination, source, 6U);
  for(uint32_t i = 0; i < 64U; ++i) {
    destination[0] = static_cast<uint8_t>((source[0] | 2U) ^ (i << 2U));
    if(ets_strncmp(reinterpret_cast<const char*>(destination), reinterpret_cast<const char*>(source), 6U) != 0) { break; }
  }
  return true;
}

bool wifi_softap_set_default_ssid() {
  uint8_t* const params = liveParams();
  if(field<uint32_t>(params, kApSsidLength) == 0xffffffffU || params[kApSsid] == emptySlot) { defaultAccessPointSsid(params); }
  return true;
}

bool wifi_softap_get_config(softap_config* config) { return readAccessPointConfig(config, true); }

bool wifi_softap_get_config_default(softap_config* config) { return readAccessPointConfig(config, false); }

bool wifi_softap_set_config(softap_config* config) { return applyAccessPointConfig(config, true); }

bool wifi_softap_set_config_current(softap_config* config) { return applyAccessPointConfig(config, false); }

// The soft AP's DHCP server leased address to mac: kept on the node, posted as
// EVENT_SOFTAPMODE_DISTRIBUTE_STA_IP.
bool wifi_softap_set_station_info(const uint8_t* mac, const uint32_t* address) {
  uint8_t* const vif = accessPointVif();
  if(!aidsValid()) { return false; }
  for(uint32_t aid = 1U; aid <= lastAid(); ++aid) {
    uint8_t* const station = node(vif, aid);
    if(station == nullptr || ets_memcmp(mac, station, 6U) != 0) { continue; }
    field<uint32_t>(station, nodeAddress) = *address;
    if(event_cb != nullptr) {
      uint32_t* const event = allocEvent(0xcb2);
      if(event != nullptr) {
        uint8_t* const bytes = reinterpret_cast<uint8_t*>(event);
        bytes[16] = static_cast<uint8_t>(field<uint16_t>(station, nodeAid));
        ets_memcpy(bytes + 4, mac, 6U);
        event[3] = *address;
        postEvent(event, EVENT_SOFTAPMODE_DISTRIBUTE_STA_IP, 0xcbb);
      }
    }
    return true;
  }
  return false;
}

// The stations with a leased address, as a list wifi_softap_free_station_info frees.
station_info* wifi_softap_get_station_info() {
  uint8_t* const vif = accessPointVif();
  const uint8_t mode = wifi_get_opmode();
  if(vif == nullptr || !hasAccessPoint(mode)) { return nullptr; }
  field<station_info*>(g_ic, gStationList) = nullptr;
  field<station_info**>(g_ic, gStationListLast) = &field<station_info*>(g_ic, gStationList);
  if(aidsValid()) {
    for(uint32_t aid = 1U; aid <= lastAid(); ++aid) {
      uint8_t* const station = node(vif, aid);
      if(station == nullptr || field<uint32_t>(station, nodeAddress) == 0U) { continue; }
      station_info* const entry = static_cast<station_info*>(pvPortZalloc(sizeof(station_info), sourceFile, 0xcd9));
      if(entry == nullptr) { break; }
      ets_memcpy(entry->bssid, station, 6U);
      entry->next.stqe_next = nullptr;
      entry->ip.addr = field<uint32_t>(station, nodeAddress);
      *field<station_info**>(g_ic, gStationListLast) = entry;
      field<station_info**>(g_ic, gStationListLast) = &entry->next.stqe_next;
    }
  }
  return field<station_info*>(g_ic, gStationList);
}

void wifi_softap_free_station_info() {
  station_info*& first = field<station_info*>(g_ic, gStationList);
  while(first != nullptr) {
    station_info* const entry = first;
    first = entry->next.stqe_next;
    if(first == nullptr) { field<station_info**>(g_ic, gStationListLast) = &first; }
    vPortFree(entry, sourceFile, 0xcf0);
  }
}

uint8_t wifi_softap_get_station_num() {
  uint8_t* const vif = accessPointVif();
  const uint8_t mode = wifi_get_opmode();
  if(vif == nullptr || !hasAccessPoint(mode) || !aidsValid()) { return 0U; }
  uint8_t count = 0U;
  for(uint32_t aid = 1U; aid <= lastAid(); ++aid) {
    if(node(vif, aid) != nullptr) { count = static_cast<uint8_t>(count + 1U); }
  }
  return count;
}

// Deauthenticates mac, or with nullptr every station, and drops their nodes.
bool wifi_softap_deauth(const uint8_t* mac) {
  uint8_t* const vif = accessPointVif();
  const uint8_t mode = wifi_get_opmode();
  if(!hasAccessPoint(mode) || vif == nullptr || specialMode()) { return false; }
  void* const saved = field<void*>(vif, vifNode);
  field<void*>(vif, vifNode) = node(vif, 0U);
  if(mac == nullptr) {
    if(!aidsValid()) {
      field<void*>(vif, vifNode) = saved;
      return true;
    }
    for(uint32_t aid = 1U; aid <= lastAid(); ++aid) {
      uint8_t* const station = node(vif, aid);
      if(station == nullptr || (field<uint32_t>(station, nodeFlags) & 0x10U) != 0U) { continue; }
      ets_memcpy(vif + vifDestination, station, 6U);
      ieee80211_send_mgmt(vif, deauthenticate, reasonLeaving);
    }
  } else {
    ets_memcpy(vif + vifDestination, mac, 6U);
    ieee80211_send_mgmt(vif, deauthenticate, reasonLeaving);
  }
  field<void*>(vif, vifNode) = saved;
  if(!aidsValid()) { return true; }
  for(uint32_t aid = 1U; aid <= lastAid(); ++aid) {
    uint8_t* const station = node(vif, aid);
    if(station == nullptr) { continue; }
    if(mac == nullptr || ets_memcmp(mac, station, 6U) == 0) { cnx_node_leave(vif, station); }
  }
  return true;
}

bool wifi_softap_get_beacon_only_mode() { return g_ic[gSpecialMode] == 2U; }

// Beacon-only mode sends beacons and answers nothing; before user_init it is only noted.
bool wifi_softap_set_beacon_only_mode(bool enable) {
  if(wifi_get_opmode() != SOFTAP_MODE) { return false; }
  const uint8_t current = g_ic[gSpecialMode];
  if(user_init_flag == 0U) {
    if(enable) { g_ic[gSpecialMode] = 2U; }
    return true;
  }
  if(enable) {
    if(current != 2U) {
      g_ic[gSpecialMode] = 2U;
      wifi_softap_stop(0U);
      wifi_softap_start(1U);
    }
  } else if(current != 0U) {
    g_ic[gSpecialMode] = 0U;
    wifi_softap_stop(1U);
    wifi_softap_start(0U);
  }
  return true;
}

int wifi_register_user_ie_manufacturer_recv_cb(user_ie_manufacturer_recv_cb_t cb) {
  if(cb == nullptr) { return -1; }
  field<user_ie_manufacturer_recv_cb_t>(g_ic, gUserIeCallback) = cb;
  return 0;
}

void wifi_unregister_user_ie_manufacturer_recv_cb() { field<user_ie_manufacturer_recv_cb_t>(g_ic, gUserIeCallback) = nullptr; }

// Adds the vendor IE user_ie to frames of type, or with enable false removes it.
bool wifi_set_user_ie(bool enable, uint8_t* m_oui, uint8_t type, uint8_t* user_ie, uint8_t len) {
  if((enable && m_oui == nullptr) || type >= USER_IE_MAX) { return false; }
  if(enable && (user_ie == nullptr || len == 0U || len > maximumUserIe)) { return false; }
  UserIe*& entry = field<UserIe*>(g_ic, gUserIe + (type * 4U));
  if(!enable) {
    if(entry != nullptr) {
      if(entry->data != nullptr) { vPortFree(entry->data, sourceFile, 0xda2); }
      vPortFree(entry, sourceFile, 0xda3);
      entry = nullptr;
    }
  } else {
    if(entry != nullptr) { return false; }
    entry = static_cast<UserIe*>(pvPortMalloc(sizeof(UserIe), sourceFile, 0xd93));
    if(entry == nullptr) { return false; }
    entry->type = type;
    entry->data = static_cast<uint8_t*>(pvPortMalloc(len, sourceFile, 0xd97));
    if(entry->data == nullptr) {
      vPortFree(entry, sourceFile, 0xd99);
      entry = nullptr;
      return false;
    }
    ets_memcpy(entry->oui, m_oui, 3U);
    ets_memcpy(entry->data, user_ie, len);
    entry->length = len;
  }
  if(type == USER_IE_BEACON && user_init_flag == 1U) { BcnEb_update = 1U; }
  return true;
}

uint32_t* wifi_get_user_ie(uint8_t type) {
  if(type >= USER_IE_MAX) { return nullptr; }
  return field<uint32_t*>(g_ic, gUserIe + (type * 4U));
}

phy_mode_t wifi_get_phy_mode() { return static_cast<phy_mode_t>(field<uint32_t>(liveParams(), kPhyMode)); }

// Saves the PHY mode and restarts the running interfaces in it.
bool wifi_set_phy_mode(phy_mode_t mode) {
  uint8_t* const params = loadParams(0xdda);
  if(params == nullptr) { return false; }
  const uint32_t wanted = static_cast<uint32_t>(mode);
  if(wanted == 0U || wanted >= 4U || specialMode()) {
    freeParams(params, 0xde1);
    return false;
  }
  if(field<uint32_t>(liveParams(), kPhyMode) != wanted) {
    const uint8_t opmode = wifi_get_opmode();
    field<uint32_t>(liveParams(), kPhyMode) = wanted;
    field<uint32_t>(params, kPhyMode) = wanted;
    saveParams(params);
    if(user_init_flag == 1U) {
      wifi_station_stop();
      wifi_softap_stop(0U);
    }
    ieee80211_phy_init(wanted);
    field<uint32_t>(liveParams(), kPhyHt) = 0U;
    if(wanted == PHY_MODE_11N) { ieee80211_ht_attach(g_ic); }
    if(user_init_flag == 1U) {
      if(hasStation(opmode)) {
        wifi_station_start();
        wifi_station_connect();
      }
      if(hasAccessPoint(opmode)) { wifi_softap_start(0U); }
      if(opmode == STATION_MODE && stationVif() != nullptr) { sdkNetifSetDefault(stationNetif()); }
    }
  }
  freeParams(params, 0xe0c);
  return true;
}

bool wifi_set_sleep_type(sleep_type_t type) {
  if(static_cast<uint32_t>(type) >= 3U) { return false; }
  pm_set_sleep_type_from_upper(static_cast<uint8_t>(type));
  return true;
}

void wifi_enable_gpio_wakeup(uint32_t i, GPIO_INT_TYPE intr_status) {
  gpio_pin_wakeup_enable(i, intr_status);
  pm_set_gpio_wakeup_pin(i, intr_status);
}

void wifi_disable_gpio_wakeup() {
  gpio_pin_wakeup_disable();
  pm_clear_gpio_wakeup_pin();
}

sleep_type_t wifi_get_sleep_type() { return pm_get_sleep_type(); }

uint8_t wifi_get_channel() { return chm_get_current_channel()[6]; }

bool wifi_set_channel(uint8_t channel) {
  if(channel > ieee80211_regdomain_max_chan()) { return false; }
  setChannel(&g_ic[gChannels + (channel * 12U)]);
  return true;
}

// Moves a running soft AP to channel 1 when the country leaves its channel out.
bool wifi_adjust_ap_chan() {
  if(static_cast<int32_t>(liveParams()[kApChannel]) < static_cast<int32_t>(g_ic[gCountry + 3U]) + g_ic[gCountry + 4U]) { return true; }
  liveParams()[kApChannel] = 1U;
  if(hasAccessPoint(wifi_get_opmode()) && accessPointVif() != nullptr) { setChannel(&g_ic[gChannels + 12U]); }
  return true;
}

bool wifi_set_country(wifi_country_t* country) {
  if(country == nullptr || country->schan == 0U || country->nchan == 0U || country->schan + country->nchan >= 16) { return false; }
  ets_memcpy(&g_ic[gCountry], country, 6U);
  BcnEb_update = 1U;
  wifi_adjust_ap_chan();
  return true;
}

bool wifi_get_country(wifi_country_t* country) {
  if(country == nullptr) {
    sdkPrintf(nullCountryText);
    return false;
  }
  ets_memcpy(country, ieee80211_regdomain_get_country(), 6U);
  return true;
}

void wifi_promiscuous_set_mac(const uint8_t* address) {
  if(g_ic[gSpecialMode] != 1U) { return; }
  reg(wdevFilter) |= 1U;
  reg(wdevFilter) |= 2U;
  reg(wdevFilter) |= 4U;
  wDev_SetMacAddress(0, address);
}

// Promiscuous mode, station mode only: the radio hands every frame to promiscuous_cb.
void wifi_promiscuous_enable(uint8_t promiscuous) {
  const uint8_t mode = wifi_get_opmode();
  if(user_init_flag == 0U || mode != STATION_MODE) { return; }
  const uint8_t current = g_ic[gSpecialMode];
  if(current == 3U) { return; }
  if(promiscuous == 0U) {
    if(current == 0U) { return; }
    wDevDisableRx();
    wdev_exit_sniffer();
    reg(wdevFilter) |= 1U;
    reg(wdevFilter) |= 2U;
    reg(wdevFilter) |= 4U;
    wDev_SetMacAddress(0, info.stationMac);
    g_ic[gSpecialMode] = 0U;
    wDevEnableRx();
    return;
  }
  if(current == 1U) { return; }
  wifi_station_disconnect();
  wDevDisableRx();
  reg(wdevFilter) &= ~1U;
  reg(wdevFilter) &= ~2U;
  reg(wdevFilter) &= ~4U;
  g_ic[gSpecialMode] = 1U;
  wdev_go_sniffer();
  wDevEnableRx();
}

void wifi_set_promiscuous_rx_cb(wifi_promiscuous_cb_t cb) { promiscuous_cb = cb; }

// The interface's address from its netif when up; else the static one, zero while DHCP runs.
bool wifi_get_ip_info(uint8_t if_index, ip_info* address) {
  if(if_index >= 2U || address == nullptr) { return false; }
  uint8_t* const netif = static_cast<uint8_t*>(eagle_lwip_getif(if_index));
  if(netif != nullptr && (netif[netifFlags] & 1U) != 0U) {
    address->ip.addr = field<uint32_t>(netif, netifAddress);
    address->netmask.addr = field<uint32_t>(netif, netifAddress + 4U);
    address->gw.addr = field<uint32_t>(netif, netifAddress + 8U);
    return true;
  }
  const bool dynamic = (if_index == STATION_IF) ? (dhcpc_flag == 1U) : (dhcps_flag == 1U);
  if(dynamic) {
    address->ip.addr = 0U;
    address->netmask.addr = 0U;
    address->gw.addr = 0U;
  } else {
    *address = (if_index == STATION_IF) ? info.station : info.accessPoint;
  }
  return true;
}

// A static address, refused while DHCP runs on the interface.
bool wifi_set_ip_info(uint8_t if_index, ip_info* address) {
  if(address == nullptr || if_index >= 2U) { return false; }
  uint8_t* const netif = static_cast<uint8_t*>(eagle_lwip_getif(if_index));
  if((if_index == STATION_IF && dhcpc_flag == 1U) || (if_index == SOFTAP_IF && dhcps_flag == 1U)) { return false; }
  if(if_index == STATION_IF) {
    info.station = *address;
  } else {
    info.accessPoint = *address;
  }
  if(netif != nullptr && (netif[netifFlags] & 1U) != 0U) { sdkNetifSetAddr(netif, &address->ip, &address->netmask, &address->gw); }
  return true;
}

bool wifi_get_macaddr(uint8_t if_index, uint8_t* macaddr) {
  if(if_index >= 2U || macaddr == nullptr) { return false; }
  uint8_t* const netif = static_cast<uint8_t*>(eagle_lwip_getif(if_index));
  if(netif != nullptr) {
    ets_memcpy(macaddr, netif + netifMac, 6U);
  } else {
    ets_memcpy(macaddr, (if_index == STATION_IF) ? info.stationMac : info.accessPointMac, 6U);
  }
  return true;
}

// A unicast MAC for an interface the mode has, never the other interface's; a running interface
// restarts with it.
bool wifi_set_macaddr(uint8_t if_index, uint8_t* macaddr) {
  const uint8_t mode = wifi_get_opmode();
  if(macaddr == nullptr || if_index >= 2U || (macaddr[0] & 1U) != 0U) { return false; }
  uint8_t* const netif = static_cast<uint8_t*>(eagle_lwip_getif(if_index));
  if(if_index == STATION_IF) {
    if(!hasStation(mode)) { return false; }
    if(ets_memcmp(info.stationMac, macaddr, 6U) == 0) { return true; }
    if(ets_memcmp(info.accessPointMac, macaddr, 6U) == 0) { return false; }
    ets_memcpy(info.stationMac, macaddr, 6U);
    if(netif != nullptr) {
      ets_memcpy(netif + netifMac, macaddr, 6U);
      wifi_station_stop();
      wifi_station_start();
      wifi_station_connect();
    } else if(wifi_station_default_hostname == 1U) {
      wifi_station_set_default_hostname(info.stationMac);
    }
    return true;
  }
  if(wifi_get_opmode() == STATION_MODE) { return false; }
  if(ets_memcmp(info.accessPointMac, macaddr, 6U) == 0) { return true; }
  if(hasAccessPoint(mode) && ets_memcmp(info.stationMac, macaddr, 6U) == 0) { return false; }
  ets_memcpy(info.accessPointMac, macaddr, 6U);
  if(netif != nullptr) {
    ets_memcpy(netif + netifMac, macaddr, 6U);
    const uint32_t restart = (g_ic[gSpecialMode] == 2U) ? 1U : 0U;
    wifi_softap_stop(restart);
    wifi_softap_start(restart);
  }
  return true;
}

void wifi_enable_6m_rate(uint8_t enable) { g_ic[g6mRate] = enable; }

int wifi_get_user_fixed_rate(uint8_t* enable_mask, uint8_t* rate) {
  if(enable_mask == nullptr || rate == nullptr) { return -1; }
  *rate = g_ic[gFixedRate];
  *enable_mask = g_ic[gFixedRateMask];
  return 0;
}

int wifi_set_user_fixed_rate(uint8_t enable_mask, uint8_t rate) {
  if(rate >= 32U) { return -1; }
  if(enable_mask >= 4U) { return -2; }
  g_ic[gFixedRate] = rate;
  g_ic[gFixedRateMask] = enable_mask;
  return 0;
}

int wifi_set_user_sup_rate(uint8_t min, uint8_t max) {
  const phy_mode_t phy = wifi_get_phy_mode();
  if(max < min || max > ((phy == PHY_MODE_11B) ? RATE_11B2M : RATE_11G36M)) { return -1; }
  g_ic[gSupRateMin] = min;
  g_ic[gSupRateMax] = max;
  return 0;
}

bool wifi_set_user_rate_limit(uint8_t mode, uint8_t ifidx, uint8_t max, uint8_t min) {
  if(mode >= 3U) { return false; }
  return rc_set_rate_limit_id(mode, ifidx, max, min) == 0;
}

uint8_t wifi_get_user_limit_rate_mask() { return g_ic[gLimitRateMask]; }

bool wifi_set_user_limit_rate_mask(uint8_t enable_mask) {
  if((enable_mask & 0xfcU) != 0U) { return false; }
  g_ic[gLimitRateMask] = enable_mask;
  return true;
}

int wifi_register_send_pkt_freedom_cb(freedom_outside_cb_t cb) {
  if(cb == nullptr) { return -1; }
  field<freedom_outside_cb_t>(g_ic, gFreedomCallback) = cb;
  return 0;
}

void wifi_unregister_send_pkt_freedom_cb() { field<freedom_outside_cb_t>(g_ic, gFreedomCallback) = nullptr; }

// Sends a raw 802.11 frame on the station's interface, or in soft AP modes on the soft AP's.
int wifi_send_pkt_freedom(uint8_t* buf, int len, bool sys_seq) {
  const uint8_t mode = wifi_get_opmode();
  uint8_t* vif = nullptr;
  if(mode == STATION_MODE) {
    vif = stationVif();
  } else if(hasAccessPoint(mode)) {
    vif = accessPointVif();
  }
  if(vif == nullptr) { return -10; }
  return (ieee80211_freedom_output(vif, buf, len, sys_seq) != 0) ? -1 : 0;
}

int wifi_rfid_locp_recv_open() { return ieee80211_rfid_locp_recv_open(); }

void wifi_rfid_locp_recv_close() { ieee80211_rfid_locp_recv_close(); }

int wifi_register_rfid_locp_recv_cb(rfid_locp_cb_t cb) { return register_ieee80211_rfid_locp_recv_cb(cb); }

void wifi_unregister_rfid_locp_recv_cb() { unregister_ieee80211_rfid_locp_recv_cb(); }

// The pin the station's state LED is on, gpio_name its IO_MUX register and gpio_func its function.
void wifi_status_led_install(uint8_t gpio_id, uint32_t gpio_name, uint8_t gpio_func) {
  g_ic[gLedPin] = gpio_id;
  g_ic[gLedOn] = 1U;
  g_ic[gLedInstalled] = 1U;
  const uint32_t function = ((gpio_func & 3U) | ((gpio_func & 4U) << 2U)) << 4U;
  reg(gpio_name) = (reg(gpio_name) & ~0x130U) | function;
}

void wifi_status_led_uninstall() {
  if(g_ic[gLedInstalled] != 1U) { return; }
  g_ic[gLedInstalled] = 0U;
  ets_timer_disarm(&sta_con_timer);
}

void wifi_set_status_led_output_level(int level) { status_led_output_level = (level == 1) ? 1U : 0U; }

// The first call starts the event task the SDK posts System_Event_t to.
void wifi_set_event_handler_cb(wifi_event_handler_cb_t cb) {
  if(!eventTaskReady) {
    ets_task(eventTask, eventTaskPriority, event_TaskQueue, eventQueueLength);
    event_cb = cb;
    eventTaskReady = true;
    return;
  }
  event_cb = cb;
}

}  // extern "C"

#endif
