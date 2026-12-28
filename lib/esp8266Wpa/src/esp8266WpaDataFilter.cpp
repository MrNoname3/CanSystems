#include "esp8266WpaDataFilter.hpp"
#include "esp8266WpaIe.hpp"

#include <string.h>

#include "esp8266Net80211Bytes.hpp"

using Esp8266Net80211::isGroup;

namespace Esp8266Wpa {

  namespace {

    constexpr size_t shortHeader = 24U;
    constexpr size_t qosHeader = 26U;
    constexpr size_t cipherHeader = 8U;
    constexpr size_t nonQosSlot = 16U;
    constexpr uint8_t subtypeQos = 0x80U;
    constexpr uint8_t subtypeNoData = 0x40U;      // null data: nothing to protect
    constexpr uint8_t directionMask = 0x03U;
    constexpr uint8_t fromDs = 0x02U;
    constexpr uint8_t moreFragments = 0x04U;
    constexpr uint8_t protectedFrame = 0x40U;
    constexpr uint8_t order = 0x80U;
    constexpr uint8_t extIv = 0x20U;
    constexpr uint8_t aMsdu = 0x80U;

    bool isEapol(const uint8_t* llc, size_t length) {
      static const uint8_t header[8] = { 0xaaU, 0xaaU, 0x03U, 0x00U, 0x00U, 0x00U, 0x88U, 0x8eU };
      return (length >= sizeof(header)) && (memcmp(llc, header, sizeof(header)) == 0);
    }

    // The packet number of a CCMP header, or of a TKIP IV: TSC1, WEP seed, TSC0, key ID, TSC2-TSC5.
    uint64_t packetNumber(const uint8_t* iv, bool tkip) {
      uint64_t pn = tkip ? (static_cast<uint64_t>(iv[2]) | (static_cast<uint64_t>(iv[0]) << 8U)) : (static_cast<uint64_t>(iv[0]) | (static_cast<uint64_t>(iv[1]) << 8U));
      for(size_t i = 0U; i < 4U; i++) { pn |= static_cast<uint64_t>(iv[4U + i]) << (16U + 8U * i); }
      return pn;
    }

    // A fragment by either of its marks, or an A-MSDU.
    bool isPartOrBundle(const uint8_t* frame, bool qos) {
      return ((frame[1] & moreFragments) != 0U) || ((frame[22] & 0x0fU) != 0U) || (qos && ((frame[shortHeader] & aMsdu) != 0U));
    }

  }  // namespace

  void DataFilter::pairwiseInstalled() {
    memset(unicastPn, 0, sizeof(unicastPn));
    pairwise = true;
  }

  void DataFilter::groupInstalled(uint8_t keyId, uint64_t pn, bool tkip) {
    if(keyId < groupSlots) { groups[keyId] = { pn, true, tkip }; }
  }

  DataFilter::Verdict DataFilter::receive(const uint8_t* frame, size_t length, const uint8_t bssid[addressLength], uint8_t status) {
    protectedEapol = false;
    if(length < shortHeader) { return Verdict::Malformed; }
    if(((frame[1] & directionMask) != fromDs) || (memcmp(frame + 10, bssid, addressLength) != 0)) { return Verdict::Foreign; }
    if((frame[0] & subtypeNoData) != 0U) { return Verdict::Pass; }
    const bool qos = (frame[0] & subtypeQos) != 0U;
    const size_t header = qos ? qosHeader : shortHeader;
    // With the Order bit an HT Control field lengthens the header, which this station never offers
    // to take. The bit is outside the MIC, so anyone can set it and shift where the fields are read.
    if((length < header) || (qos && ((frame[1] & order) != 0U))) { return Verdict::Malformed; }
    if(isPartOrBundle(frame, qos)) { return Verdict::Fragment; }
    if((frame[1] & protectedFrame) == 0U) { return isEapol(frame + header, length - header) ? Verdict::Pass : Verdict::Plain; }
    if(status != 0U) { return Verdict::Undecrypted; }
    if(length < header + cipherHeader) { return Verdict::Malformed; }
    const uint8_t* const iv = frame + header;
    if((iv[3] & extIv) == 0U) { return Verdict::Malformed; }
    const uint8_t keyId = static_cast<uint8_t>(iv[3] >> 6U);
    const bool group = isGroup(frame + 4);
    // A group key protects group frames alone: every station has it, so any could forge another's.
    if(group ? !groups[keyId].installed : (!pairwise || (keyId != 0U))) { return Verdict::NoKey; }
    uint64_t& last = group ? groups[keyId].pn : unicastPn[qos ? (frame[shortHeader] & 0x0fU) : nonQosSlot];
    const uint64_t pn = packetNumber(iv, Ie::legacySecurity && group && groups[keyId].tkip);
    if(pn <= last) { return Verdict::Replay; }
    last = pn;
    protectedEapol = isEapol(iv + cipherHeader, length - header - cipherHeader);
    return Verdict::Pass;
  }

}  // namespace Esp8266Wpa
