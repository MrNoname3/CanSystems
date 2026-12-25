#include "esp8266Net80211ScanIe.hpp"

#include <stdlib.h>
#include <string.h>

namespace Esp8266Net80211::ScanIe {

  namespace {

    constexpr uint8_t elementRsn = 48U;
    constexpr uint8_t elementVendor = 221U;
    constexpr uint32_t rsnOui = 0x000fac00U;
    constexpr uint32_t wpaOui = 0x0050f200U;
    constexpr uint32_t wpaElementType = 0x0050f201U;
    constexpr size_t selectorLength = 4U;
    constexpr size_t pmkidLength = 16U;

    uint32_t be32(const uint8_t* p) {
      return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) | (static_cast<uint32_t>(p[2]) << 8U) | p[3];
    }

    uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U)); }

    // The cipher suites under either OUI map alike; any other suite counts as none.
    int32_t cipherBits(uint32_t selector, uint32_t oui) {
      if((selector & 0xffffff00U) != oui) { return 0; }
      switch(selector & 0xffU) {
        case 0U: return cipherNone;
        case 1U: return cipherWep40;
        case 2U: return cipherTkip;
        case 4U: return cipherCcmp;
        case 5U: return cipherWep104;
        default: return 0;
      }
    }

    int32_t rsnKeyMgmtBits(uint32_t selector) {
      if(selector == (rsnOui | 1U)) { return keyMgmtIeee8021x; }
      if(selector == (rsnOui | 2U)) { return keyMgmtPsk; }
      return 0;
    }

    int32_t wpaKeyMgmtBits(uint32_t selector) {
      if(selector == (wpaOui | 1U)) { return keyMgmtIeee8021x; }
      if(selector == (wpaOui | 2U)) { return keyMgmtPsk; }
      if(selector == wpaOui) { return keyMgmtWpaNone; }
      return 0;
    }

    // A suite list after the group suite: its count, then that many suites. `bits` is cleared
    // before the count is checked, as the SDK's parser does.
    bool readSuites(const uint8_t*& pos, int& left, int32_t& bits, int32_t (*map)(uint32_t, uint32_t), uint32_t oui) {
      left -= 2;
      bits = 0;
      const uint16_t count = le16(pos);
      pos += 2;
      if((count == 0U) || (left < static_cast<int>(count * selectorLength))) { return false; }
      uint32_t collected = 0U;
      for(uint16_t i = 0U; i < count; i++) {
        collected |= static_cast<uint32_t>(map(be32(pos), oui));
        pos += selectorLength;
        left -= static_cast<int>(selectorLength);
      }
      bits = static_cast<int32_t>(collected);
      return true;
    }

    int32_t rsnKeyMgmtMap(uint32_t selector, uint32_t /*oui*/) { return rsnKeyMgmtBits(selector); }
    int32_t wpaKeyMgmtMap(uint32_t selector, uint32_t /*oui*/) { return wpaKeyMgmtBits(selector); }

    void defaults(Data& out, int32_t proto, int32_t cipher) {
      memset(&out, 0, sizeof(out));
      out.proto = proto;
      out.pairwise = cipher;
      out.group = cipher;
      out.keyMgmt = keyMgmtIeee8021x;
    }

    int parseRsn(const uint8_t* element, size_t length, Data& out) {
      defaults(out, protoRsn, cipherCcmp);
      if(length < 4U) { return -1; }
      if((element[0] != elementRsn) || (element[1] != length - 2U) || (le16(element + 2) != 1U)) { return -2; }
      const uint8_t* pos = element + 4;
      int left = static_cast<int>(length) - 4;
      if(length >= 8U) {
        out.group = cipherBits(be32(pos), rsnOui);
        pos += selectorLength;
        left -= static_cast<int>(selectorLength);
      } else if(length >= 5U) {
        return -3;
      }
      if(left >= 2) {
        if(!readSuites(pos, left, out.pairwise, cipherBits, rsnOui)) { return -4; }
      } else if(left == 1) {
        return -5;
      }
      if(left >= 2) {
        if(!readSuites(pos, left, out.keyMgmt, rsnKeyMgmtMap, rsnOui)) { return -6; }
      } else if(left == 1) {
        return -7;
      }
      if(left < 2) { return 0; }
      left -= 2;
      out.capabilities = le16(pos);
      pos += 2;
      if(left < 2) { return 0; }
      out.pmkidCount = le16(pos);
      if(left - 2 < static_cast<int>(static_cast<size_t>(out.pmkidCount) * pmkidLength)) {
        out.pmkidCount = 0;
        return -9;
      }
      out.pmkid = pos + 2;
      return 0;
    }

    int parseWpa(const uint8_t* element, size_t length, Data& out) {
      defaults(out, protoWpa, cipherTkip);
      if(length < 8U) { return -1; }
      if((element[0] != elementVendor) || (element[1] != length - 2U) || (be32(element + 2) != wpaElementType) || (le16(element + 6) != 1U)) {
        return -2;
      }
      const uint8_t* pos = element + 8;
      int left = static_cast<int>(length) - 8;
      if(length >= 12U) {
        out.group = cipherBits(be32(pos), wpaOui);
        pos += selectorLength;
        left -= static_cast<int>(selectorLength);
      } else if(length > 8U) {
        return -3;
      }
      if(left >= 2) {
        if(!readSuites(pos, left, out.pairwise, cipherBits, wpaOui)) { return -4; }
      } else if(left == 1) {
        return -5;
      }
      if(left >= 2) {
        if(!readSuites(pos, left, out.keyMgmt, wpaKeyMgmtMap, wpaOui)) { return -6; }
      } else if(left == 1) {
        return -7;
      }
      if(left >= 2) { out.capabilities = le16(pos); }
      return 0;
    }

    int hexDigit(char c) {
      if((c >= '0') && (c <= '9')) { return c - '0'; }
      if((c >= 'a') && (c <= 'f')) { return c - 'a' + 10; }
      if((c >= 'A') && (c <= 'F')) { return c - 'A' + 10; }
      return -1;
    }

    uint8_t* copyOf(const char* text, size_t length) {
      uint8_t* const key = static_cast<uint8_t*>(malloc(length + 1U));
      if(key == nullptr) { return nullptr; }
      memcpy(key, text, length);
      key[length] = 0U;
      return key;
    }

  }  // namespace

  int parse(const uint8_t* element, size_t length, Data& out) {
    if((length != 0U) && (element[0] == elementRsn)) { return parseRsn(element, length, out); }
    return parseWpa(element, length, out);
  }

  int hexByte(const char* hex) {
    const int high = hexDigit(hex[0]);
    if(high < 0) { return -1; }
    const int low = hexDigit(hex[1]);
    if(low < 0) { return -1; }
    return static_cast<int>((static_cast<uint32_t>(high) << 4U) | static_cast<uint32_t>(low));
  }

  bool hexToBytes(const char* hex, uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) {
      const int value = hexByte(hex + 2U * i);
      if(value < 0) { return false; }
      out[i] = static_cast<uint8_t>(value);
    }
    return true;
  }

  uint8_t* wepKey(const char* text, size_t* length) {
    const size_t textLength = strlen(text);
    if((text[0] == '"') && ((textLength == 7U) || (textLength == 15U))) {
      const char* const close = strrchr(text + 1, '"');
      if(close == nullptr) { return nullptr; }
      *length = static_cast<size_t>(close - text) - 1U;
      return copyOf(text + 1, *length);
    }
    if((textLength == 5U) || (textLength == 13U)) {
      *length = textLength;
      return copyOf(text, textLength);
    }
    if((textLength == 10U) || (textLength == 26U)) {
      const size_t keyLength = textLength / 2U;
      uint8_t* const key = static_cast<uint8_t*>(malloc(keyLength + 1U));
      if(key == nullptr) { return nullptr; }
      if(!hexToBytes(text, key, keyLength)) {
        free(key);
        return nullptr;
      }
      key[keyLength] = 0U;
      *length = keyLength;
      return key;
    }
    return nullptr;
  }

} // namespace Esp8266Net80211::ScanIe
