#include "wifiSecurityNet80211Sta.hpp"

namespace WifiSecurity::Net80211Sta {

  namespace {

    constexpr uint8_t ieRates = 1U;
    constexpr uint8_t ieChallenge = 16U;
    constexpr uint8_t ieHtCap = 45U;
    constexpr uint8_t ieXrates = 50U;
    constexpr uint8_t ieHtInfo = 61U;
    constexpr uint8_t ieVendor = 221U;

    constexpr uint32_t ouiWme = 0x0050f202U;      // OUI and type
    constexpr uint32_t ouiBroadcomHtCap = 0x00904c33U;
    constexpr uint32_t ouiBroadcomHtInfo = 0x00904c34U;
    constexpr uint32_t ouiEspManufacturer = 0x18fe34ddU;

    constexpr uint32_t assocFixedEnd = 30U;       // header, capability, status, AID
    constexpr uint32_t wmeMinLength = 24U;
    constexpr uint32_t accessCategories = 4U;
    constexpr uint32_t fcsLength = 4U;

    uint32_t be32(const uint8_t* p) {
      return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) | (static_cast<uint32_t>(p[2]) << 8U) | p[3];
    }

    // The fields ht_updateparams() and the rate setup read: as far as the A-MPDU parameters of the
    // HT capabilities and the basic MCS set of the HT operation, behind 4 more bytes in a vendor
    // element.
    bool htLongEnough(const uint8_t* ie, uint8_t standardLength) {
      const uint8_t needed = static_cast<uint8_t>((ie[0] == ieVendor) ? standardLength + 4U : standardLength);
      return ie[1] >= needed;
    }

    void parseVendor(const uint8_t* wh, const Net80211Input::BeaconContext& context, AssocElements& out, const uint8_t* ie) {
      const uint8_t length = ie[1];
      if(length < 4U) { return; }
      const uint32_t selector = be32(ie + 2);
      if(selector == ouiWme) {
        out.wme = ie;
      } else if(selector == ouiEspManufacturer) {
        // The manufacturer element: its OUI at + 7 and its data at + 10.
        if(context.manufacturer != nullptr && length >= 8U) { context.manufacturer(context.frameType, wh + 10, ie + 7, ie + 10, static_cast<uint8_t>(length - 8U), context.rssi); }
      } else if(context.preStandardHt) {
        if(selector == ouiBroadcomHtCap && out.htcap == nullptr) {
          out.htcap = ie;
        } else if(selector == ouiBroadcomHtInfo && out.htinfo == nullptr) {
          out.htinfo = ie;
        }
      }
    }

  }  // namespace

  bool parseAssocElements(const uint8_t* wh, const uint8_t* end, const Net80211Input::BeaconContext& context, AssocElements& out) {
    out = AssocElements{};
    for(const uint8_t* ie = wh + assocFixedEnd; end - ie >= 2; ie += ie[1] + 2) {
      if(end - ie < ie[1] + 2) { return false; }
      switch(ie[0]) {
        case ieRates: out.rates = ie; break;
        case ieHtCap: out.htcap = ie; break;
        case ieXrates: out.xrates = ie; break;
        case ieHtInfo: out.htinfo = ie; break;
        case ieVendor: parseVendor(wh, context, out, ie); break;
        default: break;
      }
    }
    if(out.htcap != nullptr && !htLongEnough(out.htcap, 26U)) { out.htcap = nullptr; }
    if(out.htinfo != nullptr && !htLongEnough(out.htinfo, 22U)) { out.htinfo = nullptr; }
    return true;
  }

  bool ratesFit(const uint8_t* rates, const uint8_t* xrates) {
    if(rates == nullptr || rates[1] > Net80211Input::maxRates) { return false; }
    return xrates == nullptr || xrates[1] <= Net80211Input::maxRates - rates[1];
  }

  int parseWmeParams(uint8_t* node, const uint8_t* ie) {
    if(ie[1] < wmeMinLength) { return -1; }
    const uint8_t qosInfo = ie[8];
    const uint8_t count = qosInfo & 0x0fU;
    if(node[wmeCountOffset] == count) { return 0; }
    node[wmeCountOffset] = count;
    node[wmeUapsdOffset] = qosInfo & 0x80U;
    const uint8_t* record = ie + 10;
    for(uint32_t i = 0U; i < accessCategories; ++i) {
      uint8_t* const ac = node + wmeCountOffset + 1U + 6U * i;
      const uint32_t aciAifsn = record[0];
      const uint32_t ecw = record[1];
      ac[0] = static_cast<uint8_t>((aciAifsn >> 4U) & 1U);   // ACM
      ac[1] = static_cast<uint8_t>(aciAifsn & 0x0fU);        // AIFSN
      ac[2] = static_cast<uint8_t>(ecw & 0x0fU);             // ECWmin
      ac[3] = static_cast<uint8_t>(ecw >> 4U);               // ECWmax
      ac[4] = record[2];                                     // TXOP limit, low byte
      record += 4;
    }
    return 1;
  }

  bool findChallenge(const uint8_t* frm, const uint8_t* end, const uint8_t*& challenge) {
    challenge = nullptr;
    if(end - frm < 2) { return true; }
    if(end - frm < frm[1] + 2) { return false; }
    if(frm[0] == ieChallenge) { challenge = frm; }
    return true;
  }

  bool parseChannelSwitch(const uint8_t* ie, uint8_t first, uint8_t last, uint8_t& channel, uint8_t& count) {
    // The channel indexes the 14-entry channel table when the switch is made.
    if(ie[1] < 3U || ie[3] < 1U || ie[3] > 14U || ie[3] < first || ie[3] > last) { return false; }
    channel = ie[3];
    count = ie[4];
    return true;
  }

  uint32_t headerLength(const uint8_t* wh) {
    uint32_t length = ((wh[1] & 3U) == 3U) ? 30U : 24U;
    if((wh[0] & 0x8cU) == 0x88U) { length += 2U; }
    return length;
  }

  bool bodyLength(const uint8_t* wh, uint32_t received, uint16_t& length) {
    const uint32_t header = headerLength(wh);
    if(received < header + fcsLength) { return false; }
    length = static_cast<uint16_t>(received - header - fcsLength);
    return true;
  }

  uint32_t duplicateTid(const uint8_t* wh) {
    if((wh[0] & 0x8cU) != 0x88U) { return 16U; }
    return static_cast<uint32_t>(((wh[1] & 3U) == 3U) ? wh[30] : wh[24]) & 0x0fU;
  }

  void setStatus(uint8_t* status, uint8_t value) {
    uint8_t& last = status[0];
    uint8_t& run = status[1];
    uint8_t& reported = status[2];
    if(last == 1U || value == last) {
      if((reported == 2U || reported == 3U || reported == 4U) && value != reported) {
        run = 0U;
        reported = 1U;
      }
      ++run;
      if(value == 2U && run == 1U) {
        reported = 2U;
      } else if(run == 3U) {
        reported = value;
      }
    } else {
      run = 0U;
      reported = 1U;
    }
    last = value;
  }

}  // namespace WifiSecurity::Net80211Sta
