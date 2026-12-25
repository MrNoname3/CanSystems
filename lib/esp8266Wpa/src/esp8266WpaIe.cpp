#include "esp8266Net80211Bytes.hpp"
#include "esp8266WpaIe.hpp"

#include <string.h>

using Esp8266Net80211::le16;
using Esp8266Net80211::putLe16;

namespace Esp8266Wpa::Ie {

  namespace {

    constexpr uint8_t ieeeOui[3] = { 0x00U, 0x0fU, 0xacU };
    constexpr uint8_t wfaOui[3] = { 0x50U, 0x6fU, 0x9aU };
    constexpr uint8_t kdeGtk = 1U;
    constexpr uint8_t kdeIgtk = 9U;
    constexpr uint8_t kdeTransitionDisable = 0x20U;   // under the WFA OUI
    constexpr size_t selectorLength = 4U;

    bool isIeee(const uint8_t* selector) {
      return memcmp(selector, ieeeOui, sizeof(ieeeOui)) == 0;
    }

    uint32_t suiteMask(const uint8_t* selector) {
      return isIeee(selector) ? suiteBit(selector[3]) : 0U;
    }

    uint8_t cipherOf(const uint8_t* selector) {
      return isIeee(selector) ? selector[3] : cipherUnknown;
    }

    uint8_t* putSuite(uint8_t* p, uint8_t type) {
      memcpy(p, ieeeOui, sizeof(ieeeOui));
      p[3] = type;
      return p + selectorLength;
    }

  }  // namespace

  const uint8_t* findElement(const uint8_t* elements, size_t length, uint8_t id) {
    size_t pos = 0U;
    while(pos + 2U <= length) {
      const size_t elementLength = 2U + elements[pos + 1U];
      if(elementLength > length - pos) { return nullptr; }
      if(elements[pos] == id) { return elements + pos; }
      pos += elementLength;
    }
    return nullptr;
  }

  uint32_t associationComeback(const uint8_t* elements, size_t length) {
    const uint8_t* const element = findElement(elements, length, elementTimeoutInterval);
    if((element == nullptr) || (element[1] < 5U) || (element[2] != intervalComeback)) { return 0U; }
    return static_cast<uint32_t>(element[3]) | (static_cast<uint32_t>(element[4]) << 8) | (static_cast<uint32_t>(element[5]) << 16) | (static_cast<uint32_t>(element[6]) << 24);
  }

  namespace {

    // Reads a suite count and its list into a mask, or takes the default when the RSN element
    // ends before the count. @return false for a malformed list.
    bool readSuiteList(const uint8_t*& p, size_t& left, bool allowEmpty, uint32_t absent, uint32_t& mask) {
      if(left < 2U) {
        mask = absent;
        return left == 0U;
      }
      const size_t count = le16(p);
      p += 2;
      left -= 2U;
      if(((count == 0U) && !allowEmpty) || (count > left / selectorLength)) { return false; }
      for(size_t i = 0U; i < count; i++) {
        mask |= suiteMask(p);
        p += selectorLength;
        left -= selectorLength;
      }
      return true;
    }

  }  // namespace

  bool parseRsn(const uint8_t* element, size_t available, Rsn& out) {
    out = Rsn();
    if((available < 4U) || (element[0] != elementRsn)) { return false; }
    const size_t bodyLength = element[1];
    if((bodyLength + 2U > available) || (bodyLength < 2U) || (le16(element + 2) != 1U)) { return false; }
    const uint8_t* p = element + 4;
    size_t left = bodyLength - 2U;

    if(left >= selectorLength) {
      out.groupCipher = cipherOf(p);
      p += selectorLength;
      left -= selectorLength;
    } else if(left > 0U) {
      return false;
    }

    // An absent pairwise list means CCMP, an absent AKM list 802.1X.
    if(!readSuiteList(p, left, false, suiteBit(cipherCcmp), out.pairwise)) { return false; }
    if(!readSuiteList(p, left, true, suiteBit(1U), out.akms)) { return false; }

    if(left >= 2U) {
      out.capabilities = le16(p);
      p += 2;
      left -= 2U;
    }

    if(left >= 2U) {
      const size_t count = le16(p);
      p += 2;
      left -= 2U;
      if(count > left / pmkidLength) { return false; }
      out.pmkidCount = static_cast<uint16_t>(count);
      out.pmkids = (count > 0U) ? p : nullptr;
      p += count * pmkidLength;
      left -= count * pmkidLength;
    }

    if(left >= selectorLength) {
      out.groupMgmtCipher = cipherOf(p);
    }
    return true;
  }

  bool rsnxHasH2e(const uint8_t* element, size_t available) {
    if((available < 3U) || (element[0] != elementRsnx) || (element[1] < 1U) || (element[1] + 2U > available)) { return false; }
    return (element[2] & rsnxSaeH2e) != 0U;
  }

  size_t buildRsn(const RsnSelection& selection, uint8_t* out, size_t capacity) {
    const size_t akmCount = (selection.secondAkm != 0U) ? 2U : 1U;
    const size_t length = 2U + 2U + selectorLength + 2U + selectorLength + 2U + akmCount * selectorLength + 2U + ((selection.pmkid != nullptr) ? (2U + pmkidLength) : 0U);
    if(capacity < length) { return 0U; }
    uint8_t* p = out;
    *p++ = elementRsn;
    *p++ = static_cast<uint8_t>(length - 2U);
    putLe16(p, 1U);
    p += 2;
    p = putSuite(p, selection.groupCipher);
    putLe16(p, 1U);
    p = putSuite(p + 2, selection.pairwiseCipher);
    putLe16(p, static_cast<uint16_t>(akmCount));
    p = putSuite(p + 2, selection.akm);
    if(selection.secondAkm != 0U) { p = putSuite(p, selection.secondAkm); }
    putLe16(p, selection.capabilities);
    p += 2;
    if(selection.pmkid != nullptr) {
      putLe16(p, 1U);
      memcpy(p + 2, selection.pmkid, pmkidLength);
    }
    return length;
  }

  size_t buildRsnxH2e(uint8_t* out, size_t capacity) {
    if(capacity < 3U) { return 0U; }
    out[0] = elementRsnx;
    out[1] = 1U;
    out[2] = rsnxSaeH2e;                          // field length 0: one octet
    return 3U;
  }

  bool hasWmm(const uint8_t* elements, size_t length) {
    size_t pos = 0U;
    while(length - pos >= 2U) {
      const size_t elementLength = elements[pos + 1U];
      if(elementLength > length - pos - 2U) { return false; }
      const uint8_t* const body = elements + pos + 2U;
      if((elements[pos] == elementVendor) && (elementLength >= 7U) && (body[0] == 0x00U) && (body[1] == 0x50U) && (body[2] == 0xf2U) &&
         (body[3] == 2U) && (body[4] <= 1U) && (body[5] == 1U)) {
        return true;
      }
      pos += 2U + elementLength;
    }
    return false;
  }

  size_t buildWmmInfo(uint8_t* out, size_t capacity) {
    static constexpr uint8_t info[] = { elementVendor, 7U, 0x00U, 0x50U, 0xf2U, 2U, 0U, 1U, 0U };   // QoS Info 0: no U-APSD
    if(capacity < sizeof(info)) { return 0U; }
    memcpy(out, info, sizeof(info));
    return sizeof(info);
  }

  size_t buildWmmParameter(uint8_t* out, size_t capacity) {
    // ACI/AIFSN, ECWmin | ECWmax << 4, TXOP limit in 32 us units: BE, BK, VI, VO.
    static constexpr uint8_t parameter[wmmParameterLength] = {
      elementVendor,
      24U,
      0x00U,
      0x50U,
      0xf2U,
      2U,
      1U,
      1U,
      0U,
      0U,
      0x03U,
      0xa4U,
      0x00U,
      0x00U,
      0x27U,
      0xa4U,
      0x00U,
      0x00U,
      0x42U,
      0x43U,
      0x5eU,
      0x00U,
      0x62U,
      0x32U,
      0x2fU,
      0x00U,
    };
    if(capacity < sizeof(parameter)) { return 0U; }
    memcpy(out, parameter, sizeof(parameter));
    return sizeof(parameter);
  }

  bool parseKeyData(const uint8_t* data, size_t length, KeyData& out) {
    out = KeyData();
    size_t pos = 0U;
    while(length - pos > 1U) {
      // Padding: 0xdd followed by zeros (12.7.2).
      if((data[pos] == elementVendor) && (data[pos + 1U] == 0U)) { break; }
      const size_t elementLength = 2U + data[pos + 1U];
      if(elementLength > length - pos) { return false; }
      const uint8_t* const element = data + pos;
      if(element[0] == elementRsn) {
        if(out.rsnCount == 0U) {
          out.rsn = element;
          out.rsnLength = elementLength;
        }
        out.rsnCount++;
      } else if(element[0] == elementRsnx) {
        out.rsnx = element;
        out.rsnxLength = elementLength;
      } else if((element[0] == elementVendor) && (element[1] >= selectorLength)) {
        const uint8_t* const body = element + 2;
        const size_t left = element[1] - selectorLength;
        if(isIeee(body) && (body[3] == kdeGtk) && (left > 2U)) {
          out.gtk = body + selectorLength;
          out.gtkLength = left;
        } else if(isIeee(body) && (body[3] == kdeIgtk) && (left > 8U)) {
          out.igtk = body + selectorLength;
          out.igtkLength = left;
        } else if((memcmp(body, wfaOui, sizeof(wfaOui)) == 0) && (body[3] == kdeTransitionDisable) && (left >= 1U)) {
          out.hasTransitionDisable = true;
          out.transitionDisable = body[selectorLength];
        }
      }
      pos += elementLength;
    }
    return true;
  }

} // namespace Esp8266Wpa::Ie
