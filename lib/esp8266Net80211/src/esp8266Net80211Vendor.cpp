#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_ie_vendor.o, ieee80211_mesh_quick.o and ieee80211_rfid.o, in
// source: every global they define is defined here, so the linker never pulls those members in,
// and one left out fails the link as a duplicate. These are the ESP vendor elements (OUI
// 18:fe:34) a beacon, probe or association frame carries, the mesh element the soft AP's beacon
// may carry, and the hook that hands received group frames to an RFID locator. Offsets and
// signatures are those of NONOSDK22x_190703 (esp8266Net80211Output.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Vendor replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern "C" {
using LocatorReceive = void (*)(const uint8_t* frame, int length, int rssi);
}

namespace {

  // Layouts used below, besides those esp8266Net80211Output.cpp lists: g_ic + 0x158 -> the mesh
  // element (+ 0 its length, + 2 the element), + 0x1f0 the locator's callback, + 0x214 a mode
  // the locator needs 2 or more of. The mesh element: + 7 its type byte, + 8 an address, + 14 ...
  // + 19 six bytes, + 20 and + 24 two 16-bit values, + 26 a byte; settings 8 and 9 both address
  // + 20.
  constexpr uint8_t elementVendor = 0xdd;
  constexpr uint8_t versionOne = 1;
  constexpr uint8_t typeMeshAssoc = 1;
  constexpr uint8_t typeMeshGroup = 2;
  constexpr uint8_t typeFreqAnnouncement = 3;
  constexpr uint8_t typeEspNow = 4;
  constexpr uint8_t typeSimplePair = 5;
  constexpr uint8_t typeSsid = 6;
  constexpr uint32_t meshElementLength = 27U;
  constexpr uint32_t meshSettings = 12U;
  constexpr uint32_t locatorEnable = 0x400000U;
  volatile uint32_t* const locatorControl = reinterpret_cast<volatile uint32_t*>(0x3ff2006cU);
  alignas(4) const char sourceFile[] PROGMEM = "esp8266Net80211Vendor.cpp";
  alignas(4) const char noMemory[] PROGMEM = "ieee80211_mesh_quick_init no mem \n";
  const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

  template<typename T>
  T& field(void* base, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset); }

  // The byte offset of a one-byte mesh setting, 0 for those that are not one byte.
  uint32_t meshByte(uint32_t which) {
    switch(which) {
      case 0U: return 7U;
      case 2U: return 14U;
      case 3U: return 15U;
      case 4U: return 16U;
      case 5U: return 17U;
      case 6U: return 18U;
      case 7U: return 19U;
      case 11U: return 26U;
      default: return 0U;
    }
  }

  // The offset and length of a mesh setting longer than a byte.
  uint32_t meshField(uint32_t which, uint32_t* length) {
    *length = (which == 1U) ? 6U : 2U;
    if(which == 1U) { return 8U; }
    return (which == 10U) ? 24U : 20U;
  }

} // namespace

extern "C" {
#include <ets_sys.h>

extern uint8_t g_ic[];
extern uint8_t BcnEb_update;

int sdkPrintf(const char* format, ...) asm("os_printf_plus");
void* pvPortZalloc(size_t size, const char* file, int line);

// --- ieee80211_ie_vendor.o -------------------------------------------------------------------

// The element header: id, length, the ESP OUI, the element's type and version.
uint8_t* ieee80211_add_ie_vendor_esp_head(uint8_t* frm, uint8_t type, uint8_t version, uint8_t length) {
  frm[0] = elementVendor;
  frm[1] = length;
  frm[2] = 0x18;
  frm[3] = 0xfe;
  frm[4] = 0x34;
  frm[5] = type;
  frm[6] = version;
  return frm + 7;
}

uint8_t* ieee80211_add_ie_vendor_esp_mesh_assoc(uint8_t* frm, uint8_t type, const uint8_t* address, uint8_t b14, uint8_t b15, uint8_t b16, uint8_t b17, uint8_t b18, uint8_t b19, uint16_t w20, uint16_t w22, uint16_t w24, uint8_t b26) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, typeMeshAssoc, versionOne, 25);
  frm[7] = type;
  memcpy(frm + 8, address, 6);
  frm[14] = b14;
  frm[15] = b15;
  frm[16] = b16;
  frm[17] = b17;
  frm[18] = b18;
  frm[19] = b19;
  frm[20] = static_cast<uint8_t>(w20);
  frm[21] = static_cast<uint8_t>(w20 >> 8);
  frm[22] = static_cast<uint8_t>(w22);
  frm[23] = static_cast<uint8_t>(w22 >> 8);
  frm[24] = static_cast<uint8_t>(w24);
  frm[25] = static_cast<uint8_t>(w24 >> 8);
  frm[26] = b26;
  return frm + 27;
}

uint8_t* ieee80211_add_ie_vendor_esp_mesh_group(uint8_t* frm, uint8_t type, const uint8_t* address) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, typeMeshGroup, versionOne, 12);
  frm[7] = type;
  memcpy(frm + 8, address, 6);
  return frm + 14;
}

uint8_t* ieee80211_add_ie_vendor_esp_simple_pair(uint8_t* frm, uint8_t b7, uint8_t b8, uint8_t b9, uint8_t b10, const uint8_t* data, uint8_t length) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, typeSimplePair, versionOne, static_cast<uint8_t>(length + 9U));
  frm[7] = b7;
  frm[8] = b8;
  frm[9] = b9;
  frm[10] = b10;
  if(data != nullptr && length != 0U) { memcpy(frm + 11, data, length); }
  return frm + length + 11;
}

uint8_t* ieee80211_add_ie_vendor_esp_freq_annon(uint8_t* frm, uint8_t present, uint8_t mask, uint16_t value) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, typeFreqAnnouncement, versionOne, 9);
  frm[7] = present;
  frm[8] = mask;
  frm[9] = static_cast<uint8_t>(value);
  frm[10] = static_cast<uint8_t>(value >> 8);
  return frm + 11;
}

uint8_t* ieee80211_add_ie_vendor_esp_now(uint8_t* frm, const uint8_t* data, uint8_t length) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, typeEspNow, versionOne, static_cast<uint8_t>(length + 5U));
  memcpy(frm + 7, data, length);
  return frm + length + 7;
}

uint8_t* ieee80211_add_ie_vendor_esp_ssid(uint8_t* frm, const uint8_t* ssid, uint8_t length) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, typeSsid, versionOne, static_cast<uint8_t>(length + 7U));
  frm[8] = length;
  frm[7] = 0;
  memcpy(frm + 9, ssid, length);
  return frm + length + 9;
}

// An ESP element of type 0xdd: another vendor's 3-byte OUI, then `data`.
uint8_t* ieee80211_add_ie_vendor_esp_manufacturer(uint8_t* frm, const uint8_t* oui, const uint8_t* data, uint8_t length) {
  (void)ieee80211_add_ie_vendor_esp_head(frm, elementVendor, versionOne, static_cast<uint8_t>(length + 8U));
  memcpy(frm + 7, oui, 3);
  if(length != 0U && data != nullptr) { memcpy(frm + 10, data, length); }
  return frm + length + 10;
}

// --- ieee80211_mesh_quick.o ------------------------------------------------------------------

// The mesh element, to the broadcast address, the bytes at + 16 and + 18 32 and every other
// setting 0: 1 when there is one already, -1 when there is no memory for it.
int ieee80211_mesh_quick_init() {
  if(field<uint8_t*>(g_ic, 0x158) != nullptr) { return 1; }
  uint8_t* const mesh = static_cast<uint8_t*>(pvPortZalloc(meshElementLength + 2U, sourceFile, __LINE__));
  if(mesh == nullptr) {
    (void)sdkPrintf(noMemory);
    return -1;
  }
  (void)ieee80211_add_ie_vendor_esp_mesh_assoc(mesh + 2, 0, broadcast, 0, 0, 32, 0, 32, 0, 0, 0, 0, 0);
  field<uint8_t*>(g_ic, 0x158) = mesh;
  field<uint16_t>(mesh, 0) = meshElementLength;
  return 0;
}

void ieee80211_mesh_quick_deinit() {
  uint8_t* const mesh = field<uint8_t*>(g_ic, 0x158);
  field<uint8_t*>(g_ic, 0x158) = nullptr;
  if(mesh != nullptr) { vPortFree(mesh, sourceFile, __LINE__); }
  BcnEb_update = 1U;
}

// Writes setting `which` of a mesh element; the beacon is rebuilt when it is the soft AP's. -1
// with no mesh element, -2 without an element or a value, -3 for a setting there is not.
int ieee80211_mesh_quick_set(uint8_t* settings, uint32_t which, const void* value) {
  uint8_t* const mesh = field<uint8_t*>(g_ic, 0x158);
  if(mesh == nullptr) { return -1; }
  if(settings == nullptr || value == nullptr) { return -2; }
  if(which >= meshSettings) { return -3; }
  const uint32_t offset = meshByte(which);
  if(offset != 0U) {
    settings[offset] = *static_cast<const uint8_t*>(value);
  } else {
    uint32_t length = 0U;
    const uint32_t at = meshField(which, &length);
    memcpy(settings + at, value, length);
  }
  if(settings == mesh + 2) { BcnEb_update = 1U; }
  return 0;
}

int ieee80211_mesh_quick_get(const uint8_t* settings, uint32_t which, void* value) {
  if(field<uint8_t*>(g_ic, 0x158) == nullptr) { return -1; }
  if(settings == nullptr || value == nullptr) { return -2; }
  if(which >= meshSettings) { return -3; }
  const uint32_t offset = meshByte(which);
  if(offset != 0U) {
    *static_cast<uint8_t*>(value) = settings[offset];
  } else {
    uint32_t length = 0U;
    const uint32_t at = meshField(which, &length);
    memcpy(value, settings + at, length);
  }
  return 0;
}

// Copies the mesh element into a frame; none without a frame or a mesh element.
uint8_t* ieee80211_mesh_quick_ie_add(uint8_t* frm) {
  if(frm == nullptr) { return nullptr; }
  uint8_t* const mesh = field<uint8_t*>(g_ic, 0x158);
  if(mesh == nullptr) { return nullptr; }
  const uint16_t length = field<uint16_t>(mesh, 0);
  memcpy(frm, mesh + 2, length);
  return frm + length;
}

// --- ieee80211_rfid.o ------------------------------------------------------------------------

// Turns the locator's receive on; -1 while g_ic + 0x214 is 0 or 1.
int ieee80211_rfid_locp_recv_open() {
  const uint8_t mode = g_ic[0x214];
  if(mode < 2U) { return -1; }
  *locatorControl |= locatorEnable;
  return 0;
}

void ieee80211_rfid_locp_recv_close() { *locatorControl &= ~locatorEnable; }

void ieee80211_rfid_locp_recv_reset() {
  *locatorControl &= ~locatorEnable;
  field<LocatorReceive>(g_ic, 0x1f0) = nullptr;
}

// Hands a received group-addressed frame to the locator's callback.
void ieee80211_rfid_locp_recv(const uint8_t* frame, int length, int rssi) {
  const LocatorReceive callback = field<LocatorReceive>(g_ic, 0x1f0);
  if((frame[4] & 1U) != 0U && callback != nullptr) { callback(frame, length, rssi); }
}

int register_ieee80211_rfid_locp_recv_cb(LocatorReceive callback) {
  if(callback == nullptr) { return -1; }
  field<LocatorReceive>(g_ic, 0x1f0) = callback;
  return 0;
}

void unregister_ieee80211_rfid_locp_recv_cb() { field<LocatorReceive>(g_ic, 0x1f0) = nullptr; }

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
