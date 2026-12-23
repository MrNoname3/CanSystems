#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_sta.o, in source: every global it defines is defined here, so
// the linker never pulls that member in, and one left out fails the link as a duplicate (sta_input
// is wifiSecurityEsp8266.cpp's receive filter in front of net80211_sta_input). The parsing is
// wifiSecurityNet80211Sta's; this is the station's state machine and receive path.
// Offsets and signatures are those of NONOSDK22x_190703 (wifiSecurityOutput.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "wifiSecuritySta replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <algorithm>

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "wifiSecurityNet80211Input.hpp"
#include "wifiSecurityNet80211Sta.hpp"

namespace Input = WifiSecurity::Net80211Input;
namespace Sta = WifiSecurity::Net80211Sta;

extern "C" {
#include <ets_sys.h>
#include <user_interface.h>

// Layouts used below, besides those wifiSecurityOutput.cpp lists:
//  - vif + 4 the connection timer, + 0x18 the beacon timer, + 0x40 the missed beacon count,
//    + 0x58 when the first association succeeded, + 0x60 + 2 * tid the last sequence control
//    received, + 0xc0 the noise floor, + 0xd0 the status (Net80211Sta::setStatus()) with bit 25
//    of its word "started";
//  - a node: + 6 bit 2 "beacon timer on", + 0x1c its beacon interval, + 0x1e its capability,
//    + 0x20 its HT capability;
//  - g_ic + 0 -> + 0x360 the current node, + 0x1de the WPS state, + 0x1e4 / + 0x1e8 -> the WPS and
//    enterprise hooks, + 0x200 / + 0x214 the fast channel switch settings.
extern uint8_t g_ic[];
extern uint8_t info[];
extern uint8_t gScanStruct[];
extern void* event_cb;
extern uint8_t reconnect_flag;
extern uint8_t FreqCalCntForScan;

void ppRecycleRxPkt(void* m);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
int ieee80211_send_mgmt(uint8_t* vif, int subtype, uint32_t argument);
int ieee80211_crypto_decap(uint8_t* vif, void* m, uint32_t headerLength);
void* ieee80211_decap(void* m, const uint8_t* wh, uint32_t length, uint32_t headerLength);
void ieee80211_deliver_data(uint8_t* vif, void* m);
int ieee80211_parse_beacon(void* m, Input::Beacon* params, int probeResponse, int rssi);
int scan_parse_beacon(void* m, Input::Beacon* params, int probeResponse);
int ieee80211_parse_action(uint8_t* vif, void* m);
int ieee80211_recv_action(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm);
bool ieee80211_alloc_challenge(uint8_t* vif);
int ieee80211_setup_rates(uint8_t* node, const uint8_t* rates, const uint8_t* xrates, int flags);
void ieee80211_wme_updateparams(uint8_t* node, uint8_t* params);
void ieee80211_ht_node_init(uint8_t* vif);
void ieee80211_ht_updateparams(uint8_t* vif, const uint8_t* htcap, const uint8_t* htinfo);
int ieee80211_setup_htrates(uint8_t* vif, const uint8_t* htcap, int flags);
void ieee80211_setup_basic_htrates(uint8_t* vif, const uint8_t* htinfo);
void ieee80211_set_shortslottime(uint8_t* ic, int on);
void ic_bss_info_update(int interface, uint8_t* node, int a, int b);
void chip_v6_rxmax_ext(int level);
void cnx_sta_associated(uint8_t* vif, uint8_t* node, bool reassociated);
void cnx_sta_leave(uint8_t* vif, uint8_t* node);
void cnx_remove_all_rc();
void cnx_connect_timeout(void* arg);
void cnx_assoc_timeout(void* arg);
void cnx_csa_fn(void* arg);
uint8_t ieee80211_regdomain_min_chan();
uint8_t ieee80211_regdomain_max_chan();
void* eagle_lwip_if_alloc(uint8_t* vif, const uint8_t* mac, const uint8_t* ipInfo);
void ic_set_vif(int interface, int on, const uint8_t* mac, int a, int b);
void wDev_EnableUcRx(int interface);
void wDev_DisableUcRx(int interface);
void eagle_auth_done();
void wpa_attach(uint8_t* ic);
void wpa_config_bss(uint8_t* ic, const uint8_t* bssid);
int wpa_sm_rx_eapol(const uint8_t* source, uint8_t* frame, size_t length);
// lwIP 2's gluedebug.h turns this one into newlib's printf, which would link all of stdio.
int sdkPrintf(const char* format, ...) asm("os_printf_plus");

int ieee80211_parse_wmeparams(uint8_t* node, const uint8_t* ie);
int ieee80211_sta_new_state(uint8_t* ic, int state, int argument);
uint32_t net80211_sta_input(uint8_t* vif, void* m, int rssi, int nf);
void sta_status_set(uint8_t status);
bool wifi_station_start();
bool wifi_station_stop();
}

namespace {

  template<typename T>
  T& field(void* base, uint32_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  constexpr int stateInit = 0;
  constexpr int stateAuth = 2;
  constexpr int stateAssoc = 3;
  constexpr int stateRun = 5;
  constexpr int stateRunPowerSave = 7;

  constexpr int subtypeAssocRequest = 0x00;
  constexpr int subtypeAssocResponse = 0x10;
  constexpr int subtypeReassocRequest = 0x20;
  constexpr int subtypeReassocResponse = 0x30;
  constexpr int subtypeProbeResponse = 0x50;
  constexpr int subtypeBeacon = 0x80;
  constexpr int subtypeDisassoc = 0xa0;
  constexpr int subtypeAuth = 0xb0;
  constexpr int subtypeDeauth = 0xc0;
  constexpr int subtypeAction = 0xd0;

  constexpr uint8_t statusWrongPassword = 2U;
  constexpr uint8_t statusNoAp = 4U;
  constexpr uint32_t connectTimeoutMs = 1000U;
  constexpr int eventTaskPriority = 21;
  constexpr size_t eventSize = 44U;
  constexpr uint8_t profileSharedKey = 2U;

  alignas(4) const char sourceFile[] PROGMEM = "wifiSecuritySta.cpp";
  alignas(4) const char stateFormat[] PROGMEM = "state: %d -> %d (%x)\n";

  // The last two beacon RSSIs of the current access point, and whether the receiver's gain was
  // lowered for a strong one.
  int32_t beaconRssi[2];
  uint8_t beaconRssiNext;
  bool rxGainLowered;
  ETSTimer channelSwitchTimer;

  uint8_t* stationVif() { return field<uint8_t*>(g_ic, 0x10); }
  uint8_t*& vifNode(uint8_t* vif) { return field<uint8_t*>(vif, 0x90); }
  int32_t& vifState(uint8_t* vif) { return field<int32_t>(vif, 0x44); }
  ETSTimer* connectTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 4); }
  ETSTimer* beaconTimer(uint8_t* vif) { return &field<ETSTimer>(vif, 0x18); }
  uint8_t*& currentNode(uint8_t* ic) { return field<uint8_t*>(field<uint8_t*>(ic, 0), 0x360); }
  uint8_t& securityProtocol() { return g_ic[0x23c]; }

  uint8_t*& frameOf(void* m) { return field<uint8_t*>(field<uint8_t*>(m, 4), 4); }
  uint16_t& bodyLengthOf(void* m) { return field<uint16_t>(m, 0x16); }

  // The receive length, FCS included, sits in one of two places chosen by bits 14-15.
  uint16_t receivedLength(void* m) {
    const uint32_t* const rx = field<uint32_t*>(m, 0x10);
    return static_cast<uint16_t>((((rx[0] >> 14U) & 3U) == 0U) ? ((rx[0] >> 16U) & 0xfffU) : (rx[1] >> 8U));
  }

  uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U)); }

  void armOnce(ETSTimer* timer, ETSTimerFunc* fn, uint32_t ms) {
    ets_timer_disarm(timer);
    ets_timer_setfn(timer, fn, nullptr);
    ets_timer_arm_new(timer, static_cast<int>(ms), 0, 1);
  }

  void stopTimers(uint8_t* vif) {
    ets_timer_disarm(connectTimer(vif));
    ets_timer_disarm(beaconTimer(vif));
  }

  // A failed attempt is retried after a second when the reconnect policy asks for it.
  void retryLater(uint8_t* vif) {
    if(wifi_station_get_reconnect_policy()) { armOnce(connectTimer(vif), cnx_connect_timeout, connectTimeoutMs); }
  }

  // argument: what the state machine makes the disconnect reason of (an association status).
  void failAttempt(uint8_t* vif, int argument = 0) {
    (void)ieee80211_sta_new_state(g_ic, stateInit, argument);
    retryLater(vif);
  }

  // EVENT_STAMODE_DISCONNECTED: SSID, its length, the BSSID and the reason.
  void postDisconnected(const uint8_t* vif, uint8_t reason) {
    if(event_cb == nullptr) { return; }
    uint8_t* const event = static_cast<uint8_t*>(calloc(1U, eventSize));
    if(event == nullptr) { return; }
    event[0] = 1U;
    memcpy(event + 4, g_ic + 0x21c, 32);
    event[36] = g_ic[0x218];
    memcpy(event + 37, vif + 0x48, 6);
    event[43] = reason;
    if(ets_post(eventTaskPriority, 1, reinterpret_cast<ETSParam>(event))) { free(event); }
  }

  void saveBeaconRssi(int32_t rssi) {
    beaconRssi[beaconRssiNext] = rssi;
    beaconRssiNext ^= 1U;
  }

  int32_t strongestBeaconRssi(int32_t rssi) { return std::max({ rssi, beaconRssi[0], beaconRssi[1] }); }

  // Leaving a running link: argument 1 the access point is gone, 2 the password is wrong.
  uint8_t disassociate(uint8_t* vif, uint8_t why, uint8_t* node) {
    uint8_t reason = 200U;
    if(why == 1U) {
      sta_status_set(statusNoAp);
      (void)ieee80211_send_mgmt(vif, subtypeDisassoc, 4U);
    } else {
      if(why == 2U) { sta_status_set(statusWrongPassword); }
      stopTimers(vif);
      (void)ieee80211_send_mgmt(vif, subtypeDisassoc, 8U);
      reason = (why == 2U) ? 0xccU : 8U;
    }
    cnx_sta_leave(vif, node);
    return reason;
  }

  int stateInitFrom(uint8_t* vif, int previous, uint32_t argument, uint8_t* node) {
    uint8_t reason = 0U;
    if(previous == stateAuth) {
      if(stationVif()[0xd0] != statusWrongPassword) { sta_status_set(statusNoAp); }
      stopTimers(vif);
      reason = (argument == 2U) ? 2U : 0xcaU;
      cnx_remove_all_rc();
    } else if(previous == stateAssoc) {
      if(vifNode(vif) != nullptr) {
        stopTimers(vif);
        cnx_sta_leave(vif, vifNode(vif));
      }
      if(argument == 0x11U) {
        reason = 5U;
      } else {
        reason = (argument == 4U) ? 4U : 0xcbU;
      }
    } else if(previous == stateRun || previous == stateRunPowerSave) {
      reason = disassociate(vif, static_cast<uint8_t>(argument), node);
    } else {
      return 0;
    }
    if(reconnect_flag == 0U) { postDisconnected(vif, reason); }
    return 0;
  }

  // A deauthentication or disassociation while running: argument's upper bits carry the reason.
  void leaveRunning(uint8_t* vif, uint32_t argument, uint8_t* node) {
    const int32_t reason = static_cast<int32_t>(argument >> 8U);
    const bool fastReconnect = field<int32_t>(g_ic, 0x580) != 0;
    if(!fastReconnect && (reason == 15 || reason == 14 || reason == 6)) { sta_status_set(statusWrongPassword); }
    ets_timer_disarm(beaconTimer(vif));
    ets_timer_disarm(connectTimer(vif));
    if(wifi_station_get_reconnect_policy() && !fastReconnect) { armOnce(connectTimer(vif), cnx_connect_timeout, connectTimeoutMs); }
    cnx_sta_leave(vif, node);
    postDisconnected(vif, static_cast<uint8_t>(argument >> 8U));
  }

  // The status codes after which an authentication is worth sending again.
  void retryAuth(uint8_t* vif, int32_t status) {
    if(status == 0 || status == 4 || (status >= 6 && status <= 9) || status == 16) { (void)ieee80211_send_mgmt(vif, subtypeAuth, 1U); }
  }

  void stateAuthFrom(uint8_t* vif, int previous, uint32_t argument, uint8_t* node) {
    const uint32_t subtype = argument & 0xffU;
    if(previous < stateAuth) {
      (void)ieee80211_send_mgmt(vif, subtypeAuth, 1U);
    } else if(previous == stateAuth || previous == stateAssoc) {
      if(subtype == subtypeAuth) {
        (void)ieee80211_send_mgmt(vif, subtypeAuth, 2U);
      } else if(subtype == subtypeDeauth) {
        retryAuth(vif, static_cast<int32_t>(argument >> 8U));
      }
    } else if(previous == stateRun) {
      if(subtype == subtypeAuth) {
        (void)ieee80211_send_mgmt(vif, subtypeAuth, 2U);
        vifState(vif) = previous;
      } else if(subtype == subtypeDisassoc || subtype == subtypeDeauth) {
        leaveRunning(vif, argument, node);
      }
    }
  }

  void stateRunFrom(const uint8_t* ic, uint8_t* vif, int previous, uint32_t argument, uint8_t* node) {
    if(previous != stateAuth && previous != stateAssoc) { return; }
    uint8_t* const station = stationVif();
    if(station[0xd2] == statusNoAp) {
      station[0xd2] = 1U;
      station[0xd1] = 0U;
    }
    cnx_sta_associated(vif, node, argument == subtypeAssocResponse);
    FreqCalCntForScan = 0U;
    if(ic[0x23c] == Input::protocolWpaRsn) {
      node[0x18] = 1U;                            // EAPOL only until the 4-way handshake
    } else {
      eagle_auth_done();
    }
  }

  void receiveChannelSwitch(const uint8_t* ie) {
    uint8_t* const vif = stationVif();
    const uint8_t* const node = vifNode(vif);
    const uint8_t current = ieee80211_chan2ieee(field<uint8_t*>(const_cast<uint8_t*>(node), 0x78));
    uint8_t channel = 0U;
    uint8_t count = 0U;
    // A switch to a channel the country does not allow is ignored: the station would transmit there.
    const uint8_t first = ieee80211_regdomain_min_chan();
    const uint8_t last = ieee80211_regdomain_max_chan();
    if(g_ic[0x208] == 1U || !Sta::parseChannelSwitch(ie, first, last, channel, count) || channel == current) { return; }
    g_ic[0x20a] = channel;
    g_ic[0x208] = 1U;
    g_ic[0x209] = count;
    if(g_ic[0x214] == 3U && g_ic[0x200] != 0U && count < 3U) { g_ic[0x209] = 3U; }
    const uint32_t interval = le16(node + 0x1c);
    armOnce(&channelSwitchTimer, cnx_csa_fn, (g_ic[0x209] + 1U) * interval);
  }

  void receiveAuthOpen(uint8_t* vif, uint16_t sequence, uint16_t status) {
    if(vifState(vif) != stateAuth) { return; }
    if(sequence != 2U) {
      failAttempt(vif);
    } else if(status == 13U) {                    // algorithm not supported: try shared key
      securityProtocol() = profileSharedKey;
      (void)ieee80211_send_mgmt(vif, subtypeAuth, 1U);
    } else if(status != 0U) {
      failAttempt(vif);
    } else {
      (void)ieee80211_sta_new_state(g_ic, stateAssoc, 0);
      armOnce(connectTimer(vif), cnx_assoc_timeout, connectTimeoutMs);
    }
  }

  void receiveAuthShared(uint8_t* vif, const uint8_t* frm, const uint8_t* efrm, uint16_t sequence, uint16_t status) {
    if(status == 13U) {
      securityProtocol() = profileSharedKey;
      (void)ieee80211_send_mgmt(vif, subtypeAuth, 1U);
      return;
    }
    if(frm == efrm && sequence == 2U && status == 0U) { return; }
    const bool privacy = (field<uint32_t>(vif, 0x50) & 0x10U) != 0U;
    const uint8_t protocol = securityProtocol();
    const uint8_t* challenge = nullptr;
    bool good = privacy && (protocol == 4U || protocol == profileSharedKey) && Sta::findChallenge(frm, efrm, challenge);
    if(good && (sequence == 2U || sequence == 3U)) { good = challenge != nullptr && challenge[1] == 128U; }
    if(!good) {
      if(vifState(vif) == stateAuth) { (void)ieee80211_sta_new_state(g_ic, 1, 2); }
      return;
    }
    if(vifState(vif) != stateAuth) { return; }
    void*& stored = field<void*>(vif, 0x5c);
    if(sequence == 2U) {
      if(!ieee80211_alloc_challenge(vif)) { return; }
      memcpy(stored, challenge + 2, challenge[1]);
      (void)ieee80211_send_mgmt(vif, subtypeAuth, 3U);
    } else if(sequence == 4U) {
      if(stored != nullptr) {
        vPortFree(stored, sourceFile, __LINE__);
        stored = nullptr;
      }
      if(status == 0U) { (void)ieee80211_sta_new_state(g_ic, stateAssoc, 0); }
    }
  }

  // HT protection is on when the channel is an HT40 one and the node announces 40 MHz.
  void receiveAssoc(uint8_t* vif, const uint8_t* wh, const uint8_t* efrm, int subtype, int rssi) {
    uint8_t* const node = vifNode(vif);
    if(node == nullptr) { return; }
    const uint16_t status = le16(wh + 26);
    if(status != 0U) {
      failAttempt(vif, status);
      return;
    }
    Input::BeaconContext context{};
    context.preStandardHt = (field<uint32_t>(g_ic, 0x540) & (1UL << 28U)) != 0U;
    context.manufacturer = field<Input::ManufacturerCallback>(g_ic, 0x178);
    context.frameType = 4;
    context.rssi = rssi - 96;
    Sta::AssocElements elements{};
    if(!Sta::parseAssocElements(wh, efrm, context, elements) || !Sta::ratesFit(elements.rates, elements.xrates)) { return; }
    (void)ieee80211_setup_rates(node, elements.rates, elements.xrates, 47);
    field<uint16_t>(node, 0x1e) = le16(wh + 24);
    field<uint16_t>(node, 0x1a) = le16(wh + 28);
    if(field<uint32_t>(vif, 0x58) == 0U) { field<uint32_t>(vif, 0x58) = *reinterpret_cast<volatile uint32_t*>(0x60000624U); }
    field<uint32_t>(node, 8) &= ~2U;              // no QoS: the data path sends non-QoS frames
    if(elements.wme != nullptr && ieee80211_parse_wmeparams(node, elements.wme) >= 0) { ieee80211_wme_updateparams(node, node + Sta::wmeCountOffset); }
    if(elements.htcap != nullptr && elements.htinfo != nullptr && (field<uint32_t>(g_ic, 0x540) & (1UL << 19U)) != 0U) {
      ieee80211_ht_node_init(vif);
      ieee80211_ht_updateparams(vif, elements.htcap, elements.htinfo);
      (void)ieee80211_setup_htrates(vif, elements.htcap, 48);
      ieee80211_setup_basic_htrates(vif, elements.htinfo);
    }
    ieee80211_set_shortslottime(g_ic, static_cast<int>(field<uint16_t>(node, 0x1e) & 0x400U));
    const uint32_t channelFlags = *field<uint32_t*>(node, 0x78);
    const bool ht40 = (channelFlags & 0xc0U) == 0xc0U || (channelFlags & 0x480U) == 0x480U;
    if(ht40 && (field<uint16_t>(node, 0x20) & 2U) != 0U) {
      field<uint32_t>(g_ic, 0x1c) |= 0x100000U;
    } else {
      field<uint32_t>(g_ic, 0x1c) &= ~0x100000U;
    }
    currentNode(g_ic) = node;
    (void)ieee80211_sta_new_state(g_ic, stateRun, subtype);
    ic_bss_info_update(0, node, 1, 0);
  }

  // A beacon of the current access point: the receiver's gain follows its strength, and it rearms
  // the beacon-loss timer for 60 intervals.
  void receiveBeacon(uint8_t* vif, void* m, const uint8_t* wh, bool probeResponse, int rssi) {
    uint8_t* node = vifNode(vif);
    if(!probeResponse && node != nullptr && memcmp(wh + 10, node, 6) == 0) {
      const int32_t level = rssi - 96;
      if(rxGainLowered) {
        if(strongestBeaconRssi(level) < -45) {
          chip_v6_rxmax_ext(0);
          rxGainLowered = false;
        }
      } else if(rssi > 71) {
        chip_v6_rxmax_ext(3);
        rxGainLowered = true;
      }
      saveBeaconRssi(level);
    }
    Input::Beacon scan{};
    if(ieee80211_parse_beacon(m, &scan, probeResponse ? 1 : 0, rssi) != 0) { return; }
    (void)scan_parse_beacon(m, &scan, probeResponse ? 1 : 0);
    node = vifNode(vif);
    if(node == nullptr || vifState(vif) != stateRun) { return; }
    if(scan.channelSwitch != nullptr && !probeResponse) { receiveChannelSwitch(scan.channelSwitch); }
    node = vifNode(vif);
    if((node[6] & 4U) == 0U) { return; }
    stationVif()[0x40] = 0U;
    uint16_t& interval = field<uint16_t>(node, 0x1c);
    if(interval < 100U || interval > 60000U) { interval = 100U; }
    ets_timer_disarm(beaconTimer(vif));
    ets_timer_arm_new(beaconTimer(vif), static_cast<int>(interval * 60U), 0, 1);
  }

  // The state machine's argument for a deauthentication or disassociation: the reason code over
  // the subtype.
  int withReason(const uint8_t* wh, int subtype) { return static_cast<int>((static_cast<uint32_t>(le16(wh + 24)) << 8U) | static_cast<uint32_t>(subtype)); }

  // m stays the caller's.
  void receiveManagement(uint8_t* vif, void* m, int subtype, int rssi) {
    const uint8_t* const wh = frameOf(m);
    const uint8_t* const efrm = wh + 24 + bodyLengthOf(m);
    const ptrdiff_t length = efrm - wh;
    const int state = vifState(vif);
    switch(subtype) {
      case subtypeAssocResponse:
      case subtypeReassocResponse:
        if(state == stateAssoc && length >= 30) { receiveAssoc(vif, wh, efrm, subtype, rssi); }
        break;
      case subtypeProbeResponse: receiveBeacon(vif, m, wh, true, rssi); break;
      case subtypeBeacon: receiveBeacon(vif, m, wh, false, rssi); break;
      case subtypeDisassoc:
        if((state == stateRun || state == stateAssoc || state == stateAuth) && memcmp(wh + 4, field<uint8_t*>(vif, 0) + 0x33, 6) == 0 && length >= 26) {
          (void)ieee80211_sta_new_state(g_ic, stateAuth, withReason(wh, subtypeDisassoc));
        }
        break;
      case subtypeAuth:
        if(length < 30) { break; }
        if(le16(wh + 24) == 1U) {
          receiveAuthShared(vif, wh + 30, efrm, le16(wh + 26), le16(wh + 28));
        } else if(le16(wh + 24) == 0U) {
          receiveAuthOpen(vif, le16(wh + 26), le16(wh + 28));
        }
        break;
      case subtypeDeauth:
        if(length >= 26 && state == stateRun) { (void)ieee80211_sta_new_state(g_ic, stateAuth, withReason(wh, subtypeDeauth)); }
        break;
      case subtypeAction:
        if(state != stateRun || ieee80211_parse_action(vif, m) == 0) { (void)ieee80211_recv_action(vif, wh, wh + 24, efrm); }
        break;
      default: break;
    }
  }

  // The WPS registrar's hooks, a table of functions at g_ic + 0x1e4: [0] takes an EAPOL frame,
  // [2] says how the exchange ended (1 credentials, 2 done), [4] runs after it.
  using WpsReceive = void (*)(const uint8_t* source, uint8_t* frame, int length);
  using WpsCall = int (*)();

  void receiveWps(const uint8_t* bss, uint8_t* eh, int length) {
    void** hooks = field<void**>(g_ic, 0x1e4);
    if(hooks == nullptr || hooks[0] == nullptr) { return; }
    reinterpret_cast<WpsReceive>(hooks[0])(eh + 6, eh + 14, length);
    hooks = field<void**>(g_ic, 0x1e4);
    if(hooks == nullptr || hooks[2] == nullptr) { return; }
    const int result = reinterpret_cast<WpsCall>(hooks[2])();
    if(result == 1) {
      wpa_config_bss(g_ic, bss);
    } else if(result != 2) {
      return;
    }
    g_ic[0x1de] = 0U;
    hooks = field<void**>(g_ic, 0x1e4);
    if(hooks != nullptr && hooks[4] != nullptr) { reinterpret_cast<WpsCall>(hooks[4])(); }
  }

  void receiveEapol(const uint8_t* bss, uint8_t* eh, int length) {
    if(g_ic[0x23d] == 4U && g_ic[0x1de] == 4U) {
      receiveWps(bss, eh, length);
    } else {
      (void)wpa_sm_rx_eapol(eh + 6, eh + 14, static_cast<size_t>(length));
    }
  }

  bool isEapol(const uint8_t* eh) { return eh[12] == 0x88U && eh[13] == 0x8eU; }

  // A vendor action frame of Espressif's own OUI is exempt from duplicate detection.
  bool isEspAction(const uint8_t* wh, uint32_t length, bool& tooShort) {
    const uint8_t* const body = wh + 24 + (((wh[1] & 0x40U) != 0U) ? 8U : 0U);
    tooShort = length < static_cast<uint32_t>(body - wh) + 8U;
    return !tooShort && body[0] == 0x7fU && body[1] == 0x18U && body[2] == 0xfeU && body[3] == 0x34U;
  }

  // The duplicate check: a retry of the last sequence control of its TID is dropped.
  bool isDuplicate(uint8_t* vif, const uint8_t* wh, uint32_t length) {
    const uint8_t type = wh[0] & 0x0cU;
    if((type & 4U) != 0U || (wh[4] & 1U) != 0U) { return false; }
    if(type == 0U && (wh[0] & 0xf0U) == subtypeAction) {
      bool tooShort = false;
      if(isEspAction(wh, length, tooShort)) { return false; }
      if(tooShort) { return true; }
    }
    const uint16_t sequence = static_cast<uint16_t>(wh[22] | (static_cast<uint32_t>(wh[23]) << 8U));
    uint16_t& last = field<uint16_t>(vif, 0x60 + 2U * Sta::duplicateTid(wh));
    if((wh[1] & 8U) != 0U && last == sequence) { return true; }
    last = sequence;
    return false;
  }

  // A data frame from the access point: decrypted, made an Ethernet frame and handed on, the
  // EAPOL ones to the supplicant. @return whether m was handed on.
  bool receiveData(uint8_t* vif, void*& m, const uint8_t* wh, uint16_t length, uint32_t header) {
    uint8_t* const bss = vifNode(vif);
    if(bss == nullptr || length < header || (wh[1] & 3U) != 2U) { return false; }
    if((wh[1] & 0x40U) != 0U) {
      if(ieee80211_crypto_decap(vif, m, header) == 0) { return false; }
    } else {
      frameOf(m) += header;
    }
    m = ieee80211_decap(m, wh, length, header);
    if(m == nullptr) { return false; }
    uint8_t* const eh = frameOf(m);
    const int payload = bodyLengthOf(m) - 14;
    if(field<int32_t>(g_ic, 0x57c) != 0 && field<int32_t>(g_ic, 0x580) == 1) {
      void** const hooks = field<void**>(g_ic, 0x1e8);
      if(hooks != nullptr && hooks[2] != nullptr) { reinterpret_cast<WpsReceive>(hooks[2])(eh + 6, eh + 14, payload); }
      return false;
    }
    // Before authorization, a port open to all frames (no 4-way handshake) passes EAPOL on too.
    const bool authorized = (field<uint32_t>(bss, 8) & 1U) != 0U;
    const bool eapolOnly = !authorized && bss[0x18] == 1U;
    if(isEapol(eh) && (authorized || eapolOnly)) {
      receiveEapol(bss, eh, payload);
      return false;
    }
    if(eapolOnly) { return false; }
    ieee80211_deliver_data(vif, m);
    return true;
  }

}  // namespace

int ieee80211_parse_wmeparams(uint8_t* node, const uint8_t* ie) { return Sta::parseWmeParams(node, ie); }

void sta_status_set(uint8_t status) { Sta::setStatus(stationVif() + 0xd0, status); }

int ieee80211_sta_new_state(uint8_t* ic, int state, int argument) {
  uint8_t* const vif = field<uint8_t*>(ic, 0x10);
  const int previous = vifState(vif);
  sdkPrintf(stateFormat, previous, state, argument);
  vifState(vif) = state;
  uint8_t* const node = currentNode(ic);
  const uint32_t value = static_cast<uint32_t>(argument);
  switch(state) {
    case stateInit: return stateInitFrom(vif, previous, value, node);
    case stateAuth: stateAuthFrom(vif, previous, value, node); break;
    case stateAssoc:
      if(previous == stateAuth || previous == stateAssoc) {
        (void)ieee80211_send_mgmt(vif, subtypeAssocRequest, 0U);
      } else if(previous == stateRun || previous == stateRunPowerSave) {
        (void)ieee80211_send_mgmt(vif, subtypeReassocRequest, 0U);
      }
      break;
    case stateRun: stateRunFrom(ic, vif, previous, value, node); break;
    default: break;
  }
  return 0;
}

// The station's receive path. Returns the frame's type bits (0xff when it got no further than
// the version check), 8 for a data frame handed on; every other frame is dropped here.
uint32_t net80211_sta_input(uint8_t* vif, void* m, int rssi, int nf) {
  uint32_t type = 0xffU;
  const uint16_t length = (m != nullptr) ? receivedLength(m) : 0U;
  const uint8_t* const wh = (m != nullptr) ? frameOf(m) : nullptr;
  if(g_ic[0x1de] == 1U || vif == nullptr || m == nullptr || length < 16U || (wh[0] & 3U) != 0U) {
    if(m != nullptr) { ppRecycleRxPkt(m); }
    return type;
  }
  type = wh[0] & 0x0cU;
  const int subtype = wh[0] & 0xf0;
  const uint8_t* const bss = vifNode(vif);
  const bool action = type == 0U && subtype == subtypeAction;
  if(bss != nullptr && (gScanStruct[0x46] & 1U) == 0U && memcmp(wh + 10, bss, 6) != 0 && !action) {
    ppRecycleRxPkt(m);
    return type;
  }
  vif[0xc0] = static_cast<uint8_t>(nf);
  const uint32_t header = Sta::headerLength(wh);
  uint16_t body = 0U;
  if(!Sta::bodyLength(wh, length, body) || isDuplicate(vif, wh, length)) {
    ppRecycleRxPkt(m);
    return type;
  }
  field<uint16_t>(m, 0x14) = static_cast<uint16_t>(header);
  bodyLengthOf(m) = body;
  if(type == 0U) {
    if((wh[1] & 3U) == 0U) { receiveManagement(vif, m, subtype, rssi); }
  } else if(type == 8U && receiveData(vif, m, wh, length, header)) {
    return 8U;
  }
  if(m != nullptr) { ppRecycleRxPkt(m); }
  return type;
}

bool wifi_station_start() {
  uint8_t* const vif = stationVif();
  if(vif == nullptr) { return false; }
  uint32_t& flags = field<uint32_t>(vif, 0xd0);
  if((flags & 0x2000000U) == 0U) {
    if(field<void*>(vif, 0) == nullptr) {
      field<void*>(vif, 0) = eagle_lwip_if_alloc(vif, info + 0x1e, info + 0x0c);
      wpa_attach(g_ic);
    }
    ic_set_vif(0, 1, info + 0x1e, 0, 0);
    wDev_EnableUcRx(0);
    vif[0xd1] = 0U;
    vif[0xd0] = 0U;
    flags |= 0x2000000U;
  }
  return true;
}

bool wifi_station_stop() {
  uint8_t* const vif = stationVif();
  if(vif == nullptr) { return false; }
  uint32_t& flags = field<uint32_t>(vif, 0xd0);
  if((flags & 0x2000000U) != 0U) {
    vif[0xd1] = 0U;
    vif[0xd0] = 0U;
    flags &= ~0x2000000U;
    (void)wifi_station_disconnect();
    wDev_DisableUcRx(0);
  }
  return true;
}

#endif
