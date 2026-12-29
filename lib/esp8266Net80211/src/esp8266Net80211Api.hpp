#pragma once

// What esp8266Net80211's files offer each other and the rest of the WiFi stack: each file's shared
// variables and functions, under the SDK's names.

#include <stddef.h>
#include <stdint.h>

#include "esp8266Net80211InputRules.hpp"

namespace Esp8266Net80211 {

  // esp8266Net80211Hostap.cpp
  void softApAuthenticated(uint8_t* vif, const uint8_t* address);

}  // namespace Esp8266Net80211

extern "C" {
#include <ets_sys.h>

struct scan_config;

using SendAction = int32_t (*)(uint8_t* vif, int32_t category, int32_t action, const void* argument);
using RecvAction = int32_t (*)(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm);
using VendorReceive = void (*)(const uint8_t* address, const uint8_t* element, uint8_t length);
using VendorGetKey = uint8_t* (*)(const uint8_t* address);
using LocatorReceive = void (*)(uint8_t* frame, int32_t length, int32_t rssi);
using OpCallback = void (*)(const void* argument, int32_t status);
using ScanDone = void (*)(void* argument, int32_t status);

// esp8266Net80211Action.cpp
int32_t ieee80211_send_action_register(int32_t category, uint32_t action, SendAction handler);
int32_t ieee80211_send_action(uint8_t* vif, int32_t category, uint32_t action, const void* argument);
int32_t ieee80211_recv_action_register(int32_t category, uint32_t action, RecvAction handler);
int32_t ieee80211_recv_action(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm);
int32_t ieee80211_avs_fetch_key_idx();
void ieee80211_avs_clear_key_idx(int32_t index);
uint8_t* get_iav_key(const uint8_t* address, uint32_t index);
int32_t register_ieee80211_action_vendor_get_key_cb(uint32_t index, VendorGetKey callback);
void unregister_ieee80211_action_vendor_get_key_cb(uint32_t index);
int32_t register_ieee80211_action_vendor_spec_cb(uint32_t index, VendorReceive callback);
void unregister_ieee80211_action_vendor_spec_cb(uint32_t index);
void ieee80211_action_vendor_require_protection(uint32_t index, bool required);
int32_t ieee80211_send_action_vendor_spec(uint8_t* vif, const uint8_t* da, const uint8_t* data, uint32_t length, uint32_t queue, uint32_t keyIndex);
int32_t ieee80211_action_vendor_spec_attach();

// esp8266Net80211Chm.cpp
const uint8_t* chm_get_current_channel();
void chm_init(uint8_t* ic);
int32_t chm_acquire_lock(uint32_t requester, OpCallback cancelled, const void* argument);
void chm_release_lock();
int32_t chm_start_op(const uint8_t* channel, uint32_t firstMs, uint32_t lastMs, OpCallback start, OpCallback end, const void* argument);
void chm_cancel_op();
void chm_return_home_channel();
void chm_set_current_channel(const uint8_t* channel);
int32_t chm_check_same_channel();

// esp8266Net80211Cnx.cpp
extern ETSTimer sta_con_timer;
extern uint8_t reconnect_flag;
extern uint8_t no_ap_found_index;
void cnx_attach(uint8_t* ic);
void cnx_sta_connect_cmd(const uint8_t* config, uint8_t channel);
void cnx_sta_scan_cmd(const scan_config* config, ScanDone callback, void* argument);
void cnx_connect_timeout(void* arg);
void cnx_auth_timeout(void* arg);
void cnx_assoc_timeout(void* arg);
void cnx_csa_fn(void* candidate);
uint8_t* cnx_bss_alloc(const uint8_t* bssid, int32_t rssi, int32_t security);
uint8_t* cnx_rc_search(const uint8_t* bssid);
int32_t cnx_add_rc(uint8_t* candidate);
void cnx_remove_all_rc();
void cnx_remove_rc(uint8_t* candidate);
void cnx_rc_update_rssi(uint8_t* candidate, int32_t rssi, int32_t average);
void cnx_rc_update_state_metric(uint8_t* candidate, int32_t metric, int32_t mode);
void cnx_rc_update_age(uint8_t* candidate, int32_t age, int32_t mode);
void cnx_update_bss(uint8_t* candidate, const Esp8266Net80211::InputRules::Beacon* params, const uint8_t* wh);
void cnx_update_bss_more(uint8_t* candidate, const Esp8266Net80211::InputRules::Beacon* params, int32_t probeResponse);
void cnx_sta_leave(uint8_t* vif, uint8_t* node);
void cnx_sta_associated(uint8_t* vif, uint8_t* node, bool reassociated);
uint8_t* cnx_node_alloc(const uint8_t* address);
uint8_t* cnx_node_search(const uint8_t* address);
void cnx_node_leave(uint8_t* vif, uint8_t* node);
void cnx_node_join(uint8_t* vif, uint8_t* node, int32_t subtype);

// esp8266Net80211Core.cpp
extern uint8_t g_ic[];
void* net80211_getmgtframe(uint8_t** body, int32_t headroom, int32_t length);
uint32_t ieee80211_chan2ieee(const uint8_t* channel);
uint8_t* ieee80211_find_channel(uint8_t* ic, uint32_t frequency, uint32_t flags);
void ieee80211_ifattach(uint8_t* ic);
int32_t wifi_mode_set(uint32_t mode);
void ieee80211_phy_init(uint32_t mode);
uint32_t ieee80211_phy_type_get();
const uint8_t* ieee80211_regdomain_get_country();
uint8_t* ieee80211_add_countryie(uint8_t* frm);
uint8_t ieee80211_regdomain_max_chan();
uint8_t ieee80211_regdomain_min_chan();
uint32_t ieee80211_regdomain_chan_in_range(uint32_t ieee);
uint32_t ieee80211_regdomain_is_active_scan(uint32_t ieee);
uint32_t ieee80211_regdomain_update(uint8_t* node, const uint8_t* ie);

// esp8266Net80211Hostap.cpp
extern uint8_t BcnEb_update;                      // set to have the beacon built again
extern uint8_t BcnWithMcastSendCnt;
extern uint8_t PendFreeBcnEb;
extern uint8_t ap_freq_force_to_scan;
extern uint8_t TmpSTAAPCloseAP;
uint32_t net80211_hostap_input(uint8_t* vif, void* m, int32_t rssi, int32_t nf);
bool wifi_softap_start(int32_t light);
bool wifi_softap_stop(int32_t light);

// esp8266Net80211Ht.cpp
void ieee80211_ht_attach(uint8_t* ic);
void ieee80211_ht_node_init(uint8_t* vif);
void ieee80211_ht_updateparams(uint8_t* vif, const uint8_t* htcap, const uint8_t* htinfo);
int32_t ieee80211_setup_htrates(uint8_t* vif, const uint8_t* htcap, int32_t flags);
void ieee80211_setup_basic_htrates(uint8_t* vif, const uint8_t* htinfo);
uint8_t* ieee80211_add_htcap(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_htcap_vendor(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_htinfo(uint8_t* frm, uint8_t* vif);
uint8_t* ieee80211_add_htinfo_vendor(uint8_t* frm, uint8_t* vif);

// esp8266Net80211Input.cpp
void ieee80211_deliver_data(uint8_t* vif, void* m);
void* ieee80211_decap(void* m, const uint8_t* wh, uint32_t length, uint32_t headerLength);
int32_t ieee80211_setup_rates(uint8_t* node, const uint8_t* rates, const uint8_t* xrates, int32_t flags);
int32_t ieee80211_setup_rateset(uint8_t* rates, const uint8_t* rateElement, const uint8_t* xrateElement, int32_t flags);
bool ieee80211_alloc_challenge(uint8_t* vif);
int32_t ieee80211_parse_beacon(void* m, Esp8266Net80211::InputRules::Beacon* params, int32_t probeResponse, int32_t rssi);
int32_t ieee80211_parse_wpa(const Esp8266Net80211::InputRules::Beacon* params);
int32_t ieee80211_parse_rsn(const Esp8266Net80211::InputRules::Beacon* params);
int32_t ieee80211_parse_action(uint8_t* vif, void* m);

// esp8266Net80211Output.cpp
int32_t ieee80211_output_pbuf(void* netif, void* p);
void ieee80211_send_setup(uint8_t* vif, void* m, uint8_t type, int32_t tid, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid);
int32_t ieee80211_mgmt_output(uint8_t* vif, void* m, uint8_t type);
void ieee80211_tx_mgt_cb(void* packet);
int32_t ieee80211_send_nulldata(uint8_t* vif);
int32_t ieee80211_send_probereq(void* unused, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid, const uint8_t* ssid, uint32_t ssidLength, uint8_t queueBit);
int32_t net80211_send_mgmt(uint8_t* vif, int32_t subtype, uint32_t argument);
int32_t ieee80211_send_proberesp(uint8_t* vif, const uint8_t* da, int32_t legacy);
int32_t ieee80211_send_deauth(uint8_t* vif, const uint8_t* da, int32_t reason);
int32_t ieee80211_freedom_output(const uint8_t* vif, const uint8_t* frame, uint32_t length, int32_t sequence);

// esp8266Net80211Proto.cpp
void ieee80211_proto_attach(uint8_t* ic);
void ieee80211_set_shortslottime(uint8_t* ic, uint32_t on);
void ieee80211_wme_updateparams();
void ieee80211_mlme_connect_bss(uint8_t* bss, void* config, uint32_t reassociate, uint32_t fresh);
void ieee80211_psq_init(uint8_t* psq);
void ieee80211_set_tim(uint8_t* node, uint32_t set);
uint32_t ieee80211_pwrsave(uint8_t* node, void* packet);
void pwrsave_flushq(uint8_t* node, uint32_t age);
void ieee80211_node_pwrsave(uint8_t* node, uint32_t enable);
void ieee80211_crypto_attach();
uint8_t* ieee80211_crypto_encap(uint8_t* vif, void* packet);
uint8_t* ieee80211_crypto_decap(uint8_t* vif, void* packet, uint32_t headerLength);

// esp8266Net80211Scan.cpp
extern uint8_t FreqCalCntForScan;
extern int16_t TestStaFreqCalValInput;
extern int16_t TestStaFreqCalValDev;
extern uint8_t auth_type;
extern uint16_t scannum;
extern uint8_t TestStaFreqCalValOK;
void ieee80211_scan_attach(uint8_t* ic);
int32_t scan_start(uint32_t type, uint8_t requester, ScanDone callback, void* argument);
void scan_cancel();
void scan_add_bssid(const uint8_t* bssid);
void scan_remove_bssid();
void scan_hidden_ssid(uint8_t on);
void scan_set_act_duration(uint32_t maxMs, uint32_t minMs);
void scan_set_pas_duration(uint32_t ms);
void scan_add_probe_ssid(uint32_t slot, const uint8_t* ssid, uint32_t length, uint8_t mode);
void scan_remove_probe_ssid(uint32_t slot);
void scan_set_desChan(uint8_t channel);
uint32_t scan_get_type();
void scan_connect_state(void* arg);
int32_t scan_parse_beacon(void* m, Esp8266Net80211::InputRules::Beacon* params, int32_t probeResponse);

// esp8266Net80211Sta.cpp
int32_t ieee80211_parse_wmeparams(uint8_t* node, const uint8_t* ie);
void sta_status_set(uint8_t status);
int32_t ieee80211_sta_new_state(uint8_t* ic, int32_t state, int32_t argument);
uint32_t net80211_sta_input(uint8_t* vif, void* m, int32_t rssi, int32_t nf);
bool wifi_station_start();
bool wifi_station_stop();

// esp8266Net80211Vendor.cpp
uint8_t* ieee80211_add_ie_vendor_esp_simple_pair(uint8_t* frm, uint8_t b7, uint8_t b8, uint8_t b9, uint8_t b10, const uint8_t* data, uint8_t length);
uint8_t* ieee80211_add_ie_vendor_esp_freq_annon(uint8_t* frm, uint8_t present, uint8_t mask, uint16_t value);
uint8_t* ieee80211_add_ie_vendor_esp_now(uint8_t* frm, const uint8_t* data, uint8_t length);
uint8_t* ieee80211_add_ie_vendor_esp_manufacturer(uint8_t* frm, const uint8_t* oui, const uint8_t* data, uint8_t length);
int32_t ieee80211_mesh_quick_get(const uint8_t* settings, uint32_t which, void* value);
int32_t ieee80211_rfid_locp_recv_open();
void ieee80211_rfid_locp_recv_close();
void ieee80211_rfid_locp_recv_reset();
void ieee80211_rfid_locp_recv(uint8_t* frame, int32_t length, int32_t rssi);
int32_t register_ieee80211_rfid_locp_recv_cb(LocatorReceive callback);
void unregister_ieee80211_rfid_locp_recv_cb();
}
