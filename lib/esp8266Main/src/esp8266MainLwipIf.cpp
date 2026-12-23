#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libmain eagle_lwip_if.c, in source: every global it defines is defined here, so the
// linker never pulls that member in. It makes the lwIP netif of each interface (station 0, soft
// AP 1), feeds received frames to it from one task per interface and sends its frames through
// ieee80211_output_pbuf. The lwIP calls take the SDK's own netif and pbuf, so they go to the
// core's lwIP 1.4 glue by their bare names (asm), never to the lwIP 2 names cc.h maps them to.
#ifndef NONOSDK22x_190703
#error "esp8266MainLwipIf replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>

extern uint8_t g_ic[];
extern uint8_t dhcps_flag;

char* wifi_station_hostname;
uint8_t wifi_station_default_hostname = 1U;

void* eagle_lwip_if_alloc(uint8_t* vif, const uint8_t* mac, const uint32_t* info);
void eagle_lwip_if_free(uint8_t* vif);
void* eagle_lwip_getif(uint32_t index);

void ppRecycleRxPkt(void* m);
int ieee80211_output_pbuf(void* netif, void* p);
void wifi_station_set_default_hostname(const uint8_t* mac);
int wifi_station_dhcpc_status();
void wifi_station_dhcpc_event();
void dhcps_start(const uint32_t* info);
void dhcps_stop();
void* pvPortMalloc(size_t size, const char* file, int line);
void* ets_memcpy(void* dst, const void* src, size_t length);
}

using NetifInit = int (*)(void* netif);
using NetifInput = int (*)(void* p, void* netif);
int sdkEtharpOutput(void* netif, void* p, const void* address) asm("etharp_output");
int sdkEthernetInput(void* p, void* netif) asm("ethernet_input");
void* sdkNetifAdd(void* netif, const uint32_t* address, const uint32_t* netmask, const uint32_t* gateway, void* state, NetifInit init, NetifInput input) asm("netif_add");
void sdkNetifSetAddr(void* netif, const uint32_t* address, const uint32_t* netmask, const uint32_t* gateway) asm("netif_set_addr");
void sdkNetifRemove(void* netif) asm("netif_remove");
void* sdkPbufAlloc(int layer, uint16_t length, int type) asm("pbuf_alloc");
int sdkPbufCopy(void* to, const void* from) asm("pbuf_copy");
uint8_t sdkPbufFree(void* p) asm("pbuf_free");
int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  // lwIP 1.4 netif, as the SDK's glue lays it out: + 0x10 input, + 0x14 output, + 0x18 linkoutput,
  // + 0x1c state (the vif), + 0x28 the DHCP client's status callback, + 0x2c hostname, + 0x30 mtu,
  // + 0x32 hwaddr_len, + 0x33 hwaddr, + 0x39 flags, + 0x3a name. A pbuf has next at 0, tot_len at
  // + 8 and the SDK's frame at + 0x10. vif + 0xc8 is nonzero for the soft AP's.
  constexpr size_t netifSize = 0x44U;
  constexpr uint32_t netifFlags = 0xb2U;
  constexpr uint16_t ethernetMtu = 1500U;
  constexpr uint8_t stationTaskPriority = 28U;
  constexpr uint8_t accessPointTaskPriority = 29U;
  constexpr uint8_t queueLength = 10U;
  constexpr int dhcpcStarted = 1;

  alignas(4) const char sourceFile[] PROGMEM = "eagle_lwip_if.c";
  alignas(4) const char dhcpServerText[] PROGMEM = "dhcp server start:(";
  alignas(4) const char addressText[] PROGMEM = "ip:%d.%d.%d.%d,mask:%d.%d.%d.%d,gw:%d.%d.%d.%d";
  alignas(4) const char closeText[] PROGMEM = ")\n";

  ETSEvent* stationQueue;
  ETSEvent* accessPointQueue;

  template<typename T>
  T& field(void* base, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset); }

  bool isAccessPoint(uint8_t* vif) { return field<uint32_t>(vif, 0xc8) != 0U; }

  // A frame for an interface with no netif goes back to the SDK unread.
  void deliver(void* netif, ETSEvent* event) {
    if(event->sig != 0U) { return; }
    void* const p = reinterpret_cast<void*>(event->par);
    if(netif != nullptr) {
      field<NetifInput>(netif, 0x10)(p, netif);
    } else {
      ppRecycleRxPkt(field<void*>(p, 0x10));
      sdkPbufFree(p);
    }
  }

  void stationTask(ETSEvent* event) { deliver(eagle_lwip_getif(0U), event); }
  void accessPointTask(ETSEvent* event) { deliver(eagle_lwip_getif(1U), event); }

  int initNetif(void* netif) {
    field<uint8_t>(netif, 0x32) = 6U;
    field<uint16_t>(netif, 0x30) = ethernetMtu;
    field<uint8_t>(netif, 0x39) = netifFlags;
    return 0;
  }

  // A chained pbuf is copied into one before it goes out.
  int IRAM_ATTR low_level_output(void* netif, void* p) {
    if(field<void*>(p, 0) == nullptr) { return ieee80211_output_pbuf(netif, p); }
    void* const flat = sdkPbufAlloc(0, field<uint16_t>(p, 8), 0);
    if(flat == nullptr) { return -1; }
    sdkPbufCopy(flat, p);
    const int sent = ieee80211_output_pbuf(netif, flat);
    sdkPbufFree(flat);
    return sent;
  }

  ETSEvent* queueFor(ETSEvent*& queue, int line) {
    if(queue == nullptr) { queue = static_cast<ETSEvent*>(pvPortMalloc(sizeof(ETSEvent) * queueLength, sourceFile, line)); }
    return queue;
  }

  void printAddresses(const uint32_t* address, const uint32_t* netmask, const uint32_t* gateway) {
    const uint8_t* const a = reinterpret_cast<const uint8_t*>(address);
    const uint8_t* const m = reinterpret_cast<const uint8_t*>(netmask);
    const uint8_t* const g = reinterpret_cast<const uint8_t*>(gateway);
    sdkPrintf(addressText, a[0], a[1], a[2], a[3], m[0], m[1], m[2], m[3], g[0], g[1], g[2], g[3]);
  }

} // namespace

// The station's netif starts at 0.0.0.0 while its DHCP client runs; the soft AP's takes the
// addresses in info (address, netmask, gateway) and starts the DHCP server when it is enabled.
void* eagle_lwip_if_alloc(uint8_t* vif, const uint8_t* mac, const uint32_t* info) {
  void*& slot = field<void*>(vif, 0);
  if(slot == nullptr) {
    slot = pvPortMalloc(netifSize, sourceFile, 192);
    if(slot == nullptr) { return nullptr; }
  }
  void* const netif = slot;
  char* hostname = nullptr;
  if(!isAccessPoint(vif)) {
    if(wifi_station_default_hostname == 1U) { wifi_station_set_default_hostname(mac); }
    hostname = wifi_station_hostname;
  }
  field<char*>(netif, 0x2c) = hostname;
  field<uint8_t*>(netif, 0x1c) = vif;
  field<char>(netif, 0x3a) = 'e';
  field<char>(netif, 0x3b) = 'w';
  field<void*>(netif, 0x14) = reinterpret_cast<void*>(sdkEtharpOutput);
  field<void*>(netif, 0x18) = reinterpret_cast<void*>(low_level_output);
  ets_memcpy(&field<uint8_t>(netif, 0x33), mac, 6U);
  uint32_t address = 0U;
  uint32_t netmask = 0U;
  uint32_t gateway = 0U;
  if(!isAccessPoint(vif)) {
    field<void*>(netif, 0x28) = reinterpret_cast<void*>(wifi_station_dhcpc_event);
    if(wifi_station_dhcpc_status() != dhcpcStarted) {
      address = info[0];
      netmask = info[1];
      gateway = info[2];
    }
    ets_task(stationTask, stationTaskPriority, queueFor(stationQueue, 242), queueLength);
    sdkNetifAdd(netif, &address, &netmask, &gateway, vif, initNetif, sdkEthernetInput);
  } else {
    address = info[0];
    netmask = info[1];
    gateway = info[2];
    sdkNetifSetAddr(netif, &address, &netmask, &gateway);
    ets_task(accessPointTask, accessPointTaskPriority, queueFor(accessPointQueue, 256), queueLength);
    sdkNetifAdd(netif, &address, &netmask, &gateway, vif, initNetif, sdkEthernetInput);
    if(dhcps_flag != 0U) {
      dhcps_start(info);
      sdkPrintf(dhcpServerText);
      printAddresses(&address, &netmask, &gateway);
      sdkPrintf(closeText);
    }
  }
  return netif;
}

void eagle_lwip_if_free(uint8_t* vif) {
  void*& slot = field<void*>(vif, 0);
  if(!isAccessPoint(vif)) {
    sdkNetifRemove(slot);
    if(stationQueue != nullptr) {
      vPortFree(stationQueue, sourceFile, 284);
      stationQueue = nullptr;
    }
  } else {
    if(dhcps_flag != 0U) { dhcps_stop(); }
    sdkNetifRemove(slot);
    if(accessPointQueue != nullptr) {
      vPortFree(accessPointQueue, sourceFile, 295);
      accessPointQueue = nullptr;
    }
  }
  if(slot != nullptr) {
    vPortFree(slot, sourceFile, 301);
    slot = nullptr;
  }
}

// Any index but 0 and 1 comes back as it went in.
void* eagle_lwip_getif(uint32_t index) {
  if(index == 0U || index == 1U) {
    void* const* const vif = field<void**>(g_ic, (index == 0U) ? 0x10U : 0x14U);
    return (vif != nullptr) ? *vif : nullptr;
  }
  return reinterpret_cast<void*>(index);
}

#endif
