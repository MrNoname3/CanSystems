#include "wifiSecurityNet80211Hostap.hpp"

#include <string.h>

namespace WifiSecurity::Net80211Hostap {

  namespace {

    constexpr uint8_t elementSsid = 0U;
    constexpr uint8_t elementRates = 1U;
    constexpr uint8_t elementHtCapabilities = 45U;
    constexpr uint8_t elementRsn = 48U;
    constexpr uint8_t elementExtendedRates = 50U;
    constexpr uint8_t elementVendor = 221U;
    constexpr uint8_t ouiWpa[4] = { 0x00, 0x50, 0xf2, 0x01 };
    constexpr uint8_t ouiEspressif[4] = { 0x18, 0xfe, 0x34, 0xdd };
    constexpr uint8_t ouiMesh[4] = { 0x18, 0xfe, 0x34, 0x01 };
    constexpr size_t ssidMax = 32U;
    constexpr size_t ratesMax = 15U;
    constexpr size_t htCapabilitiesLength = 26U;
    constexpr uint32_t rates11b = 0x00400814U;      // bits 2, 4, 11, 22: 1, 2, 5.5, 11 Mbit/s

    bool vendorIs(const uint8_t* element, const uint8_t (&oui)[4]) { return element[1] > 3U && memcmp(element + 2, oui, 4) == 0; }

    // The visitor reads the element's length less 8, so an element shorter than its header is not
    // handed over.
    void visitVendor(const uint8_t* element, VendorVisitor vendor, void* context) {
      if(vendor != nullptr && element[1] + 2U >= vendorHeader && vendorIs(element, ouiEspressif)) { vendor(element, context); }
    }

    bool ratesFit(const Elements& elements) {
      if(elements.rates == nullptr || elements.rates[1] > ratesMax) { return false; }
      return elements.xrates == nullptr || elements.xrates[1] <= ratesMax - elements.rates[1];
    }

    template<typename Take>
    bool walk(const uint8_t* elements, size_t length, Take take) {
      size_t at = 0U;
      while(length - at >= 2U) {
        const size_t size = elements[at + 1U] + 2U;
        if(size > length - at) { return false; }
        take(elements + at);
        at += size;
      }
      return true;
    }

  } // namespace

  size_t headerSize(uint8_t frameControl0, uint8_t frameControl1) {
    size_t size = ((frameControl1 & 0x03U) == 0x03U) ? 30U : 24U;
    if((frameControl0 & 0x8cU) == 0x88U) { size += 2U; }
    return size;
  }

  bool is11bClient(const uint8_t* rates, const uint8_t* xrates) {
    if(xrates != nullptr || rates == nullptr) { return false; }
    for(size_t i = 0U; i < rates[1]; i++) {
      const uint8_t rate = rates[2U + i] & 0x7fU;
      if(rate > 22U || ((rates11b >> rate) & 1U) == 0U) { return false; }
    }
    return true;
  }

  bool parseAssociation(const uint8_t* elements, size_t length, Elements& out, VendorVisitor vendor, void* context) {
    return walk(elements, length, [&out, vendor, context](const uint8_t* element) -> void {
      switch(element[0]) {
        case elementSsid: out.ssid = element; break;
        case elementRates: out.rates = element; break;
        case elementHtCapabilities: out.htcap = element; break;
        case elementRsn: out.security = element; break;
        case elementExtendedRates: out.xrates = element; break;
        case elementVendor:
          if(vendorIs(element, ouiWpa)) {
            out.security = element;
          } else {
            visitVendor(element, vendor, context);
          }
          break;
        default: break;
      }
    });
  }

  bool parseProbe(const uint8_t* elements, size_t length, Elements& out, VendorVisitor vendor, void* context) {
    return walk(elements, length, [&out, vendor, context](const uint8_t* element) -> void {
      switch(element[0]) {
        case elementSsid: out.ssid = element; break;
        case elementRates: out.rates = element; break;
        case elementExtendedRates: out.xrates = element; break;
        case elementVendor:
          if(vendorIs(element, ouiMesh)) {
            out.mesh = element;
          } else {
            visitVendor(element, vendor, context);
          }
          break;
        default: break;
      }
    });
  }

  bool associationAcceptable(const Elements& elements) {
    if(!ratesFit(elements) || elements.ssid == nullptr || elements.ssid[1] > ssidMax) { return false; }
    return elements.htcap == nullptr || elements.htcap[1] >= htCapabilitiesLength;
  }

  size_t keptElementLength(const uint8_t* security) {
    if(security == nullptr) { return 0U; }
    const size_t length = security[1] + 2U;
    return (length <= nodeElementSize) ? length : 0U;
  }

  bool probeAcceptable(const Elements& elements) { return ratesFit(elements) && elements.ssid != nullptr && elements.ssid[1] <= ssidMax; }

  uint8_t sequenceRecord(const uint8_t* frame) {
    if((frame[0] & 0x8cU) != 0x88U) { return 16U; }
    return frame[((frame[1] & 0x03U) == 0x03U) ? 30U : 24U] & 0x0fU;
  }

  bool repeats(bool retry, uint16_t sequence, uint16_t last) { return retry && static_cast<int>(sequence) - static_cast<int>(last) < 1; }

} // namespace WifiSecurity::Net80211Hostap
