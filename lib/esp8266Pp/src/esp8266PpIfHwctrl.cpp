#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp if_hwctrl.o, in source: the two interfaces the MAC serves (0 the station, 1 the
// soft AP), their addresses, operating modes and cipher choice, and the glue that turns an
// interface or a station coming and going into receive policy, keys, rate control state and power
// save. Power save opens only while the station is the one interface left with a link; a timer
// opens it later when a station link has just been made.
#ifndef NONOSDK22x_190703
#error "esp8266PpIfHwctrl replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266PpTypes.hpp"

extern "C" {
#include <ets_sys.h>

// One interface: its MAC, operating mode, whether it is a P2P one and its pairwise and group
// cipher.
struct IfCtrl {
  uint8_t mac[6];
  uint8_t reserved[2];
  uint32_t opmode;
  uint8_t p2p;
  uint8_t ptkAlg;
  uint8_t gtkAlg;
  uint8_t reserved2;
};

uint8_t interface_mask;
IfCtrl if_ctrl[2];

extern uint8_t g_ic[];

uint8_t bit_popcount(uint32_t value);
void* ets_memcpy(void* destination, const void* source, size_t length);
int32_t rc_only_sta_trc();
Trc* rc_enable_trc(uint32_t interface, const uint8_t* node, uint32_t index, uint32_t aid);
void rc_disable_trc(uint32_t interface, const uint8_t* node, uint32_t index);
void rc_disable_trc_by_interface(uint32_t interface);
Trc* rc_get_trc(uint32_t interface, const uint8_t* node);
void rcUpdatePhyMode(Trc* trc, uint32_t margin, uint32_t ht);
void pm_open(int32_t interface);
void pm_shutdown();
void pm_force_scan_unlock();
void wDevEnableRx();
void wDevDisableRx();
void wDev_SetMacAddress(uint32_t interface, const uint8_t* mac);
void wDev_SetRxPolicy(uint32_t policy, uint32_t interface, const uint8_t* bssid);
void wDev_Crypto_Disable(uint32_t interface);
void wDev_Crypto_Conf(uint32_t interface, uint32_t algorithm);
void wDev_Insert_KeyEntry(uint32_t algorithm, uint32_t interface, uint32_t keyIndex, const uint8_t* address, uint32_t entry, const uint8_t* key,
                          uint8_t keyLength);
int wDev_Get_KeyEntry(uint32_t entry, uint32_t interface, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t e);
void wDev_remove_KeyEntry(uint32_t entry);

uint8_t* ic_get_addr(uint32_t interface);
void ic_set_opmode(uint32_t interface, uint32_t opmode, uint32_t p2p);
uint8_t ic_enable_interface(uint32_t interface, const uint8_t* mac, uint32_t opmode, uint32_t p2p);
uint32_t ic_interface_enabled(uint32_t interface);
uint8_t ic_disable_interface(uint32_t interface);
uint8_t ic_is_pure_sta(uint32_t interface);
uint8_t ic_get_ptk_alg(uint32_t interface);
uint8_t ic_get_gtk_alg(uint32_t interface);
void ic_set_ptk_alg(uint32_t interface, uint32_t algorithm);
void ic_set_gtk_alg(uint32_t interface, uint32_t algorithm);
uint8_t ic_interface_is_p2p(uint32_t interface);
void ic_set_vif(uint32_t interface, uint32_t action, const uint8_t* mac, uint32_t opmode, uint32_t p2p);
void ic_set_sta(uint32_t interface, uint32_t set, const uint8_t* node, uint32_t index, uint32_t aid, uint32_t phyMode, uint32_t a, uint32_t b);
void ic_bss_info_update(uint32_t interface, const uint8_t* bssid, uint32_t state, uint32_t aid);
int ic_set_key(uint32_t interface, uint32_t algorithm, uint32_t keyIndex, const uint8_t* address, uint32_t entry, const uint8_t* key,
               uint8_t keyLength);
int ic_get_key(uint32_t interface, uint32_t entry, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t e);
void ic_remove_key(uint32_t entry);
int8_t ic_get_rssi(uint32_t interface, const uint8_t* node);
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  constexpr uint32_t accessPointInterface = 1U;
  constexpr uint32_t gSpecialMode = 0x1deU;
  constexpr uint32_t gKeepCrypto = 0x1f8U;
  constexpr uint32_t gAccessPointStations = 0x200U;
  constexpr uint32_t gBssStateA = 0x57cU;
  constexpr uint32_t gBssStateB = 0x580U;
  constexpr uint32_t powerSaveDelayMs = 10000U;

  enum : uint32_t { removeVif = 0U,
                    addVif = 1U,
                    changeVif = 2U };
  enum : uint32_t { stateConnected = 1U,
                    stateBeacon = 2U };
  enum : uint32_t { policyNone = 0U,
                    policyBroadcast = 1U,
                    policyBssid = 2U };

  alignas(4) const char delText[] PROGMEM = "del if%d\n";
  alignas(4) const char chgText[] PROGMEM = "chg if%d\n";
  alignas(4) const char addText[] PROGMEM = "add if%d\n";
  alignas(4) const char aidText[] PROGMEM = "aid %d\n";
  alignas(4) const char bcnText[] PROGMEM = "bcn %d\n";
  alignas(4) const char cntText[] PROGMEM = "cnt \n";
  alignas(4) const char unctText[] PROGMEM = "uncnt \n";

  ETSTimer powerSaveTimer;

  uint32_t word(uint32_t offset) {
    uint32_t value = 0U;
    ets_memcpy(&value, &g_ic[offset], sizeof(value));
    return value;
  }

  void openPowerSave(void* /*argument*/) {
    const int32_t only = rc_only_sta_trc();
    if(only >= 0 && only < 2) { pm_open(only); }
  }

  // Power save stays shut while the soft AP is up or a link other than a plain station's is open.
  bool powerSaveAllowed(int32_t& only) {
    only = rc_only_sta_trc();
    return only >= 0 && ic_is_pure_sta(static_cast<uint8_t>(only)) != 0U && (interface_mask & (1U << accessPointInterface)) == 0U;
  }

  void shutPowerSave() {
    ets_timer_disarm(&powerSaveTimer);
    pm_shutdown();
  }

  // Receives on the interface again; its keys are dropped unless the SDK keeps them across.
  void openInterface(uint32_t interface) {
    if(g_ic[gKeepCrypto] == 0U) {
      ic_set_ptk_alg(interface, 0U);
      ic_set_gtk_alg(interface, 0U);
      wDev_Crypto_Disable(interface);
    }
    wDev_SetRxPolicy(policyBroadcast, interface, nullptr);
  }

  void removeInterface(uint32_t interface) {
    sdkPrintf(delText, interface);
    wDev_SetRxPolicy(policyNone, interface, nullptr);
    if(ic_disable_interface(interface) == 0U) {
      wDevDisableRx();
      pm_force_scan_unlock();
    }
  }

}  // namespace

extern "C" {

uint8_t* ic_get_addr(uint32_t interface) { return if_ctrl[interface].mac; }

void ic_set_opmode(uint32_t interface, uint32_t opmode, uint32_t p2p) {
  if_ctrl[interface].opmode = opmode;
  if_ctrl[interface].p2p = static_cast<uint8_t>(p2p);
}

// The number of interfaces enabled, this one included.
uint8_t ic_enable_interface(uint32_t interface, const uint8_t* mac, uint32_t opmode, uint32_t p2p) {
  ets_memcpy(if_ctrl[interface].mac, mac, sizeof(if_ctrl[interface].mac));
  ic_set_opmode(interface, opmode, p2p);
  interface_mask = static_cast<uint8_t>(interface_mask | (1U << interface));
  return bit_popcount(interface_mask);
}

uint32_t ic_interface_enabled(uint32_t interface) { return (static_cast<uint32_t>(interface_mask) >> interface) & 1U; }

// The number of interfaces left enabled; an enabled one also drops its rate control state.
uint8_t ic_disable_interface(uint32_t interface) {
  if(ic_interface_enabled(interface) != 0U) {
    interface_mask = static_cast<uint8_t>(interface_mask & ~(1U << interface));
    rc_disable_trc_by_interface(interface);
  }
  return bit_popcount(interface_mask);
}

uint8_t ic_is_pure_sta(uint32_t interface) { return (if_ctrl[interface].opmode != 1U && if_ctrl[interface].p2p == 0U) ? 1U : 0U; }

uint8_t ic_get_ptk_alg(uint32_t interface) { return if_ctrl[interface].ptkAlg; }

uint8_t ic_get_gtk_alg(uint32_t interface) { return if_ctrl[interface].gtkAlg; }

void ic_set_ptk_alg(uint32_t interface, uint32_t algorithm) { if_ctrl[interface].ptkAlg = static_cast<uint8_t>(algorithm); }

void ic_set_gtk_alg(uint32_t interface, uint32_t algorithm) { if_ctrl[interface].gtkAlg = static_cast<uint8_t>(algorithm); }

uint8_t ic_interface_is_p2p(uint32_t interface) { return if_ctrl[interface].p2p; }

// Adds, changes or removes an interface, then opens power save if a plain station is all that
// is left, or shuts it.
void ic_set_vif(uint32_t interface, uint32_t action, const uint8_t* mac, uint32_t opmode, uint32_t p2p) {
  if(action == changeVif) {
    sdkPrintf(chgText, interface);
    ic_set_opmode(interface, opmode, p2p);
  } else if(action == addVif) {
    sdkPrintf(addText, interface);
    wDev_SetMacAddress(interface, mac);
    if(ic_enable_interface(interface, mac, opmode, p2p) == 1U) { wDevEnableRx(); }
    openInterface(interface);
  } else {
    removeInterface(interface);
  }
  ets_timer_disarm(&powerSaveTimer);
  if(g_ic[gSpecialMode] != 0U) { return; }
  ets_timer_setfn(&powerSaveTimer, openPowerSave, nullptr);
  int32_t only = 0;
  if(powerSaveAllowed(only)) {
    pm_open(only);
  } else {
    shutPowerSave();
  }
}

// A station joining (set) or leaving an interface: its rate control state, and for a station link
// power save after a delay. The soft AP counts its stations.
void ic_set_sta(uint32_t interface, uint32_t set, const uint8_t* node, uint32_t index, uint32_t aid, uint32_t phyMode, uint32_t /*a*/,
                uint32_t /*b*/) {
  if(set != 0U) {
    Trc* const trc = rc_enable_trc(interface, node, index, aid);
    sdkPrintf(aidText, aid);
    if(trc != nullptr) {
      const uint32_t p2p = ic_interface_is_p2p(interface);
      trc->phyType = phyMode;
      ets_intr_lock();
      rcUpdatePhyMode(trc, 0U, p2p);
      ets_intr_unlock();
    }
  } else {
    rc_disable_trc(interface, node, index);
  }
  const bool settled = word(gBssStateA) == 0U || word(gBssStateB) == 2U;
  ets_timer_disarm(&powerSaveTimer);
  if(settled && g_ic[gSpecialMode] == 0U) {
    int32_t only = 0;
    if(powerSaveAllowed(only)) {
      ets_timer_arm_new(&powerSaveTimer, powerSaveDelayMs, 0, 1);
    } else {
      shutPowerSave();
    }
  }
  if(interface == accessPointInterface) {
    ets_intr_lock();
    uint8_t& stations = g_ic[gAccessPointStations];
    if(set != 0U) {
      ++stations;
    } else if(stations != 0U) {
      --stations;
    }
    ets_intr_unlock();
  }
}

// The receive filter of a station interface: to its BSS once connected or once a beacon names
// one, open again when the beacon state has no AID.
void ic_bss_info_update(uint32_t interface, const uint8_t* bssid, uint32_t state, uint32_t aid) {
  if(state == stateBeacon) {
    if(aid == 0U) {
      openInterface(interface);
    } else {
      wDev_SetRxPolicy(policyBssid, interface, bssid);
    }
    sdkPrintf(bcnText, aid);
  } else if(state == stateConnected) {
    wDev_SetRxPolicy(policyBssid, interface, bssid);
    sdkPrintf(cntText);
  } else {
    openInterface(interface);
    sdkPrintf(unctText);
  }
}

// Installs a key in hardware entry entry; entries from 6 up are pairwise, and below that an
// algorithm of 0 clears both ciphers.
int ic_set_key(uint32_t interface, uint32_t algorithm, uint32_t keyIndex, const uint8_t* address, uint32_t entry, const uint8_t* key,
               uint8_t keyLength) {
  if(entry >= 6U) {
    ic_set_ptk_alg(interface, algorithm);
  } else if(algorithm == 0U) {
    ic_set_ptk_alg(interface, 0U);
    ic_set_gtk_alg(interface, 0U);
  } else {
    ic_set_gtk_alg(interface, algorithm);
  }
  wDev_Insert_KeyEntry(algorithm, interface, keyIndex, address, entry, key, keyLength);
  wDev_Crypto_Conf(interface, algorithm);
  return 0;
}

int ic_get_key(uint32_t interface, uint32_t entry, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t e) {
  return wDev_Get_KeyEntry(entry, interface, a, b, c, d, e);
}

void ic_remove_key(uint32_t entry) { wDev_remove_KeyEntry(entry); }

// The link's signal in dBm, 31 when no link to node is open.
int8_t ic_get_rssi(uint32_t interface, const uint8_t* node) {
  const Trc* const trc = rc_get_trc(interface, node);
  if(trc == nullptr) { return 31; }
  return static_cast<int8_t>(static_cast<uint8_t>(trc->rxRssiAvg) - 96U);
}

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
