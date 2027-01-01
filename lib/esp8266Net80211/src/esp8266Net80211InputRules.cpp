#include "esp8266Net80211Bytes.hpp"
#include "esp8266Net80211InputRules.hpp"

#include <string.h>

namespace Esp8266Net80211::InputRules {

  namespace {

    constexpr uint8_t ieEssid = 0U;
    constexpr uint8_t ieRates = 1U;
    constexpr uint8_t ieDsParams = 3U;
    constexpr uint8_t ieTim = 5U;
    constexpr uint8_t ieCountry = 7U;
    constexpr uint8_t ieChannelSwitch = 37U;
    constexpr uint8_t ieErp = 42U;
    constexpr uint8_t ieHtCap = 45U;
    constexpr uint8_t ieRsn = 48U;
    constexpr uint8_t ieXrates = 50U;
    constexpr uint8_t ieHtInfo = 61U;
    constexpr uint8_t ieVendor = 221U;

    constexpr uint32_t ouiWpa = 0x0050f200U;
    constexpr uint32_t ouiRsn = 0x000fac00U;
    constexpr uint32_t ouiEspressif = 0x18fe3400U;
    constexpr uint32_t ouiBroadcom = 0x00904c00U;

    constexpr uint32_t fixedFields = 12U;         // timestamp, beacon interval, capability
    constexpr uint32_t shortHeader = 24U;         // three addresses, no QoS control
    constexpr uint32_t fcsLength = 4U;
    constexpr uint32_t rates11b = 0x00400814U;    // bits 2, 4, 11, 22: 1, 2, 5.5, 11 Mbit/s
    constexpr uint32_t ccmpHeaderLength = 8U;
    constexpr uint8_t categoryBlockAck = 3U;
    constexpr uint8_t categoryHt = 7U;
    constexpr uint8_t categoryVendor = 127U;

    // WRAP has a selector only under the RSN OUI.
    uint8_t cipherOf(uint32_t selector, uint32_t oui) {
      if((selector & 0xffffff00U) != oui) { return cipherUnknown; }
      switch(selector & 0xffU) {
        case 0U: return cipherNone;
        case 1U: return cipherWep;                // WEP-40
        case 2U: return cipherTkip;
        case 3U: return (oui == ouiRsn) ? cipherWrap : cipherUnknown;
        case 4U: return cipherCcmp;
        case 5U: return cipherWep;                // WEP-104
        default: return cipherUnknown;
      }
    }

    // The pairwise and the key-management suite lists, left bytes at p, into profile.
    bool parseSuiteLists(const uint8_t* p, int32_t left, uint32_t oui, uint8_t eap, uint8_t psk, uint8_t* profile) {
      if(left < 2) { return false; }
      uint32_t count = le16(p);
      p += 2;
      left -= 2;
      for(; count > 0U; --count) {
        if(left < 4) { return false; }
        const uint8_t cipher = cipherOf(be32(p), oui);
        if(profile[2] == cipherNone || profile[2] == cipherTkip) { profile[2] = cipher; }
        p += 4;
        left -= 4;
      }
      if(left < 2) { return false; }
      count = le16(p);
      p += 2;
      left -= 2;
      for(; count > 0U; --count) {
        if(left < 4) { return false; }
        const uint32_t selector = be32(p);
        if(selector == (oui | 1U)) {
          profile[1] = eap;
        } else if(selector == (oui | 2U)) {
          profile[1] = psk;
        }
        p += 4;
        left -= 4;
      }
      return true;
    }

    void parseWpaOui(Beacon& out, const uint8_t* ie) {
      if(ie[5] == 1U) {
        out.wpa = ie;
      } else if(ie[5] == 2U && ie[1] >= 6U && ie[6] <= 1U) {
        out.wme = ie;
      } else if(ie[5] == 4U) {
        out.wps = ie;
      }
    }

    void parseEspressif(const uint8_t* wh, const BeaconContext& context, Beacon& out, const uint8_t* ie) {
      const uint8_t length = ie[1];
      switch(ie[5]) {
        case 1U: out.espElement = ie; break;
        case 3U:
          if(length >= 9U) { out.espValue = le16(ie + 9); }
          break;
        case 5U:
          if(length >= 6U && ie[7] == 1U) { out.espFlag = 1U; }
          break;
        case 0xddU:
          // The manufacturer element: its OUI at + 7 and its data at + 10.
          if(context.manufacturer != nullptr && length >= 8U) { context.manufacturer(context.frameType, wh + 10, ie + 7, ie + 10, static_cast<uint8_t>(length - 8U), context.rssi); }
          break;
        default: break;
      }
    }

    void parseVendor(const uint8_t* wh, const BeaconContext& context, Beacon& out, const uint8_t* ie) {
      if(ie[1] < 4U) { return; }
      const uint32_t oui = be32(ie + 2) & 0xffffff00U;
      if(oui == ouiWpa) {
        parseWpaOui(out, ie);
      } else if(oui == ouiEspressif) {
        parseEspressif(wh, context, out, ie);
      } else if(oui == ouiBroadcom && context.preStandardHt) {
        if(ie[5] == 0x33U && out.htcap == nullptr) {
          out.htcap = ie;
        } else if(ie[5] == 0x34U && out.htinfo == nullptr) {
          out.htinfo = ie;
        }
      }
    }

    void parseElement(const uint8_t* wh, const BeaconContext& context, Beacon& out, const uint8_t* ie, bool& ssidSeen) {
      switch(ie[0]) {
        case ieEssid:
          if(!ssidSeen) {
            out.ssid = ie;
            ssidSeen = true;
          }
          break;
        case ieRates: out.rates = ie; break;
        case ieDsParams:
          if(ie[1] >= 1U) { out.channel = ie[2]; }
          break;
        case ieTim:
          out.tim = ie;
          out.timOffset = static_cast<uint8_t>(ie - context.timBase);
          break;
        case ieCountry: out.country = ie; break;
        case ieChannelSwitch: out.channelSwitch = ie; break;
        case ieErp:
          if(ie[1] == 1U) { out.erp = static_cast<uint16_t>(ie[2] | 0x100U); }
          break;
        case ieHtCap: out.htcap = ie; break;
        case ieRsn: out.rsn = ie; break;
        case ieXrates: out.xrates = ie; break;
        case ieHtInfo: out.htinfo = ie; break;
        case ieVendor: parseVendor(wh, context, out, ie); break;
        default: break;
      }
    }

    // The result bits for what the elements say; the elements too short to use are dropped.
    uint32_t checkElements(Beacon& out) {
      uint32_t result = (out.rates == nullptr || out.rates[1] > maxRates) ? ratesInvalid : 0U;
      if(out.rates != nullptr && out.xrates != nullptr && static_cast<int32_t>(out.xrates[1]) > static_cast<int32_t>(maxRates) - out.rates[1]) { result |= xratesInvalid; }
      if(out.ssid == nullptr || out.ssid[1] > 32U) { result |= ssidInvalid; }
      if(out.receivedOn != out.channel) { result |= offChannel; }
      if(out.country != nullptr && out.country[1] < 3U) { out.country = nullptr; }
      if(out.htcap != nullptr && out.htcap[1] < ((out.htcap[0] == ieVendor) ? 30U : 26U)) { out.htcap = nullptr; }
      if(out.htinfo != nullptr && out.htinfo[1] < ((out.htinfo[0] == ieVendor) ? 26U : 22U)) { out.htinfo = nullptr; }
      return result;
    }

    // An RFC 1042 header, except over AppleTalk ARP and IPX.
    bool isRfc1042(const uint8_t* llc) {
      if(llc[0] != 0xaaU || llc[1] != 0xaaU || llc[2] != 3U || llc[3] != 0U || llc[4] != 0U || llc[5] != 0U) { return false; }
      const uint16_t type = static_cast<uint16_t>((static_cast<uint32_t>(llc[6]) << 8U) | llc[7]);
      return type != 0x80f3U && type != 0x8137U;
    }

  }  // namespace

  uint32_t parseBeacon(const uint8_t* wh, uint32_t bodyLength, const BeaconContext& context, Beacon& out) {
    const uint8_t* const end = wh + shortHeader + bodyLength;
    out.transmitter = wh + 10;
    if(bodyLength < fixedFields) { return badElementLength; }
    memset(&out, 0, sizeof(out));
    out.timestamp = wh + shortHeader;
    out.interval = le16(wh + 32);
    out.capability = le16(wh + 34);
    out.channel = context.channel;
    out.receivedOn = context.channel;
    out.elements = wh + shortHeader + fixedFields;
    out.elementsLength = static_cast<int32_t>(bodyLength - fixedFields);
    bool ssidSeen = false;
    for(const uint8_t* ie = out.elements; end - ie >= 2; ie += ie[1] + 2) {
      if(end - ie < ie[1] + 2) { return badElementLength; }
      parseElement(wh, context, out, ie, ssidSeen);
    }
    return checkElements(out);
  }

  bool parseWpa(const uint8_t* ie, uint8_t* profile) {
    if(ie == nullptr || ie[1] < 10U || le16(ie + 6) != 1U) { return false; }
    profile[0] = protocolWpaRsn;
    profile[4] = cipherOf(be32(ie + 8), ouiWpa);
    return parseSuiteLists(ie + 12, ie[1] - 10, ouiWpa, keyManagementWpa8021x, keyManagementWpaPsk, profile);
  }

  bool parseRsn(const uint8_t* ie, uint8_t* profile) {
    if(ie == nullptr || ie[1] < 10U || le16(ie + 2) != 1U) { return false; }
    profile[0] = protocolWpaRsn;
    profile[4] = cipherOf(be32(ie + 4), ouiRsn);
    return parseSuiteLists(ie + 8, ie[1] - 6, ouiRsn, keyManagementRsn8021x, keyManagementRsnPsk, profile);
  }

  void setupRates(uint8_t* set, const uint8_t* rates, const uint8_t* xrates) {
    memset(set, 0, maxRates + 1U);
    const size_t count = (rates[1] > maxRates) ? maxRates : rates[1];
    memcpy(set + 1, rates + 2, count);
    size_t more = 0U;
    if(xrates != nullptr) {
      more = (count + xrates[1] > maxRates) ? maxRates - count : xrates[1];
      memcpy(set + 1 + count, xrates + 2, more);
    }
    set[0] = static_cast<uint8_t>(count + more);
  }

  bool only11bRates(const uint8_t* rates, const uint8_t* xrates) {
    if(xrates != nullptr || rates == nullptr) { return false; }
    for(size_t i = 0U; i < rates[1]; i++) {
      const uint8_t rate = rates[2U + i] & 0x7fU;
      if(rate > 22U || ((rates11b >> rate) & 1U) == 0U) { return false; }
    }
    return true;
  }

  uint32_t headerLengthOf(const uint8_t* wh) {
    uint32_t length = ((wh[1] & 3U) == 3U) ? 30U : shortHeader;
    if((wh[0] & 0x8cU) == 0x88U) { length += 2U; }
    return length;
  }

  bool carriesData(const uint8_t* wh) { return (wh[0] & 0x40U) == 0U; }

  bool bodyLengthOf(const uint8_t* wh, uint32_t received, uint16_t& length) {
    const uint32_t overhead = headerLengthOf(wh) + fcsLength;
    if(received < overhead) { return false; }
    length = static_cast<uint16_t>(received - overhead);
    return true;
  }

  uint32_t sequenceRecord(const uint8_t* wh) {
    if((wh[0] & 0x8cU) != 0x88U) { return 16U; }
    return static_cast<uint32_t>(((wh[1] & 3U) == 3U) ? wh[30] : wh[24]) & 0x0fU;
  }

  bool dropAction(const uint8_t* wh, uint32_t length, const uint8_t* bss) {
    const uint32_t cipherHeader = ((wh[1] & 0x40U) != 0U) ? ccmpHeaderLength : 0U;
    if(length < cipherHeader + 2U) { return true; }
    const uint8_t* const action = wh + shortHeader + cipherHeader;
    if(action[0] == categoryVendor) { return false; }
    if(bss != nullptr && memcmp(wh + 10, bss, 6) != 0) { return true; }
    if(action[0] == categoryBlockAck) {
      if(action[1] <= 1U) { return length < cipherHeader + 9U; }   // ADDBA request, response
      if(action[1] == 2U) { return length < cipherHeader + 6U; }   // DELBA
      return false;
    }
    return action[0] == categoryHt && action[1] <= 1U && length < cipherHeader + 3U;
  }

  bool VendorRepeats::isRepeat(const uint8_t* wh, const uint8_t* nonce) const {
    if((wh[1] & 0x08U) == 0U) { return false; }   // not sent before
    for(const Entry& entry : entries) {
      // cppcheck-suppress useStlAlgorithm
      if(memcmp(entry.sender, wh + 10, sizeof(entry.sender)) == 0) { return memcmp(entry.nonce, nonce, sizeof(entry.nonce)) == 0; }
    }
    return false;
  }

  void VendorRepeats::remember(const uint8_t* wh, const uint8_t* nonce) {
    size_t place = 0U;
    while(place < senders - 1U && memcmp(entries[place].sender, wh + 10, sizeof(Entry::sender)) != 0) { place++; }
    memmove(&entries[1], &entries[0], place * sizeof(Entry));
    memcpy(entries[0].sender, wh + 10, sizeof(Entry::sender));
    memcpy(entries[0].nonce, nonce, sizeof(Entry::nonce));
  }

  bool holdsWholeFrame(const uint8_t* wh, uint32_t length, uint32_t headerLength, uint16_t bodyLength) {
    constexpr uint32_t llcLength = 8U;
    constexpr uint32_t shortest = 14U;
    if(length < headerLength + shortest) { return false; }
    // A body longer than the frame is one the cipher's fields did not fit in.
    if(bodyLength < llcLength || bodyLength > length - headerLength - fcsLength) { return false; }
    if((wh[1] & 0x04U) != 0U || (wh[22] & 0x0fU) != 0U) { return false; }
    const uint32_t qosControl = ((wh[1] & 3U) == 3U) ? 30U : 24U;
    return (wh[0] & 0x80U) == 0U || (wh[qosControl] & 0x80U) == 0U;
  }

  uint8_t* decap(const uint8_t* wh, uint8_t* payload, uint16_t& bodyLength) {
    // The addresses first: the Ethernet header may overwrite the 802.11 one.
    uint8_t addresses[12];
    const uint8_t direction = wh[1] & 3U;
    const uint8_t* const da = (direction == 1U || direction == 3U) ? wh + 16 : wh + 4;
    const uint8_t* sa = wh + 10;
    if(direction == 2U) {
      sa = wh + 16;
    } else if(direction == 3U) {
      sa = wh + 24;
    }
    memcpy(addresses, da, 6);
    memcpy(addresses + 6, sa, 6);
    uint8_t* eh = nullptr;
    if(isRfc1042(payload)) {
      eh = payload - 6;
      bodyLength = static_cast<uint16_t>(bodyLength + 6U);
    } else {
      eh = payload - 14;
      eh[12] = static_cast<uint8_t>(bodyLength >> 8U);
      eh[13] = static_cast<uint8_t>(bodyLength);
      bodyLength = static_cast<uint16_t>(bodyLength + 14U);
    }
    memcpy(eh, addresses, sizeof(addresses));
    return eh;
  }

}  // namespace Esp8266Net80211::InputRules
