#include <cstdlib>
#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266Net80211ScanIe.hpp"

namespace {

  namespace ScanIe = Esp8266Net80211::ScanIe;
  using Bytes = std::vector<uint8_t>;

  // An element from its body; the length byte is filled in.
  Bytes element(uint8_t id, const Bytes& body) {
    Bytes b = { id, static_cast<uint8_t>(body.size()) };
    b.insert(b.end(), body.begin(), body.end());
    return b;
  }

  int32_t parse(const Bytes& e, ScanIe::Data& out) { return ScanIe::parse(e.data(), e.size(), out); }

  // RSN version 1, CCMP group, one CCMP pairwise, the given AKM, capabilities 0x000c.
  Bytes rsnWithAkm(uint8_t akm) {
    return element(48U, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, akm, 0x0c, 0x00 });
  }

}  // namespace

bool test_rsn_psk_ccmp() {
  IT("reads a WPA2-PSK CCMP element as the SDK's bits");
  ScanIe::Data d;
  IS_EQUAL(parse(rsnWithAkm(2U), d), 0);
  IS_EQUAL(d.proto, ScanIe::protoRsn);
  IS_EQUAL(d.group, ScanIe::cipherCcmp);
  IS_EQUAL(d.pairwise, ScanIe::cipherCcmp);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtPsk);
  IS_EQUAL(d.capabilities, 0x000c);
  IS_EQUAL(d.pmkidCount, 0);
  IS_TRUE(d.pmkid == nullptr);
  END_IT
}

bool test_rsn_unknown_akms_are_none() {
  IT("reports SAE and PSK-SHA256 as no key management, as the SDK does");
  ScanIe::Data d;
  IS_EQUAL(parse(rsnWithAkm(8U), d), 0);
  IS_EQUAL(d.keyMgmt, 0);
  IS_EQUAL(parse(rsnWithAkm(6U), d), 0);
  IS_EQUAL(d.keyMgmt, 0);
  IS_EQUAL(parse(rsnWithAkm(1U), d), 0);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtIeee8021x);
  END_IT
}

bool test_rsn_cipher_map() {
  IT("maps each cipher suite to the SDK's bit and ORs the pairwise list");
  ScanIe::Data d;
  const Bytes e = element(48U, { 1, 0, 0x00, 0x0f, 0xac, 2, 3, 0, 0x00, 0x0f, 0xac, 4, 0x00, 0x0f, 0xac, 2, 0x00, 0x0f, 0xac, 6, 1, 0, 0x00, 0x0f, 0xac, 2 });
  IS_EQUAL(parse(e, d), 0);
  IS_EQUAL(d.group, ScanIe::cipherTkip);
  IS_EQUAL(d.pairwise, ScanIe::cipherCcmp | ScanIe::cipherTkip);
  const uint8_t suites[5] = { 0U, 1U, 2U, 4U, 5U };
  const int32_t bits[5] = { ScanIe::cipherNone, ScanIe::cipherWep40, ScanIe::cipherTkip, ScanIe::cipherCcmp, ScanIe::cipherWep104 };
  for(size_t i = 0U; i < 5U; i++) {
    IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, suites[i] }), d), 0);
    IS_EQUAL(d.group, bits[i]);
  }
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x50, 0xf2, 4 }), d), 0);
  IS_EQUAL(d.group, 0);
  END_IT
}

bool test_rsn_short_forms() {
  IT("takes the defaults for what an RSN element leaves out");
  ScanIe::Data d;
  IS_EQUAL(parse(element(48U, { 1, 0 }), d), 0);
  IS_EQUAL(d.group, ScanIe::cipherCcmp);
  IS_EQUAL(d.pairwise, ScanIe::cipherCcmp);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtIeee8021x);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, 2, 1, 0, 0x00, 0x0f, 0xac, 2 }), d), 0);
  IS_EQUAL(d.pairwise, ScanIe::cipherTkip);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtIeee8021x);
  END_IT
}

bool test_rsn_errors() {
  IT("returns the SDK's error codes for a malformed RSN element");
  ScanIe::Data d;
  IS_EQUAL(ScanIe::parse(element(48U, { 1 }).data(), 3U, d), -1);
  IS_EQUAL(parse(element(48U, { 2, 0 }), d), -2);
  Bytes wrongLength = element(48U, { 1, 0, 0, 0 });
  wrongLength[1] = 3U;
  IS_EQUAL(parse(wrongLength, d), -2);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f }), d), -3);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, 4, 0 }), d), -5);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, 4, 0, 0 }), d), -4);
  IS_EQUAL(d.pairwise, 0);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, 4, 2, 0, 0x00, 0x0f, 0xac, 4 }), d), -4);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 0 }), d), -7);
  IS_EQUAL(parse(element(48U, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0 }), d), -6);
  END_IT
}

bool test_rsn_pmkids() {
  IT("points at the PMKIDs that fit, and refuses a count that does not");
  ScanIe::Data d;
  Bytes body = { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0, 0, 1, 0 };
  body.insert(body.end(), 16U, 0xabU);
  const Bytes e = element(48U, body);
  IS_EQUAL(parse(e, d), 0);
  IS_EQUAL(d.pmkidCount, 1);
  IS_TRUE(d.pmkid == e.data() + 2 + 22);
  body[20] = 2U;
  IS_EQUAL(parse(element(48U, body), d), -9);
  IS_EQUAL(d.pmkidCount, 0);
  END_IT
}

bool test_wpa_element() {
  IT("reads a WPA element under 00-50-F2 with WPA's defaults and errors");
  ScanIe::Data d;
  const Bytes wpa = element(221U, { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00, 0x50, 0xf2, 2, 1, 0, 0x00, 0x50, 0xf2, 4, 1, 0, 0x00, 0x50, 0xf2, 2 });
  IS_EQUAL(parse(wpa, d), 0);
  IS_EQUAL(d.proto, ScanIe::protoWpa);
  IS_EQUAL(d.group, ScanIe::cipherTkip);
  IS_EQUAL(d.pairwise, ScanIe::cipherCcmp);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtPsk);
  IS_EQUAL(parse(element(221U, { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00, 0x50, 0xf2, 2, 1, 0, 0x00, 0x50, 0xf2, 2, 1, 0, 0x00, 0x50, 0xf2, 0 }), d), 0);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtWpaNone);
  IS_EQUAL(parse(element(221U, { 0x00, 0x50, 0xf2, 1, 1, 0 }), d), 0);
  IS_EQUAL(d.pairwise, ScanIe::cipherTkip);
  IS_EQUAL(parse(element(221U, { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00 }), d), -3);
  IS_EQUAL(parse(element(221U, { 0x00, 0x50, 0xf2, 2, 1, 0 }), d), -2);
  IS_EQUAL(parse(element(221U, { 0x00, 0x50, 0xf2, 1 }), d), -1);
  IS_EQUAL(ScanIe::parse(nullptr, 0U, d), -1);
  END_IT
}

bool test_hex() {
  IT("decodes hexadecimal digits in either case and refuses anything else");
  IS_EQUAL(ScanIe::hexByte("aF"), 0xaf);
  IS_EQUAL(ScanIe::hexByte("g0"), -1);
  IS_EQUAL(ScanIe::hexByte("0:"), -1);
  uint8_t out[3] = { 0U };
  IS_TRUE(ScanIe::hexToBytes("01ff7a", out, 3U));
  IS_EQUAL(out[2], 0x7aU);
  IS_FALSE(ScanIe::hexToBytes("01fz7a", out, 3U));
  END_IT
}

bool test_wep_key_forms() {
  IT("takes a WEP key as 5 or 13 characters, quoted or not, or as 10 or 26 hex digits");
  size_t length = 0U;
  uint8_t* key = ScanIe::wepKey("\"ab\"de\"", &length);
  IS_TRUE((key != nullptr) && (length == 5U) && (memcmp(key, "ab\"de", 6U) == 0));
  free(key);
  key = ScanIe::wepKey("abcdefghijklm", &length);
  IS_TRUE((key != nullptr) && (length == 13U) && (key[13] == 0U));
  free(key);
  key = ScanIe::wepKey("0102030405", &length);
  const uint8_t expected[5] = { 1U, 2U, 3U, 4U, 5U };
  IS_TRUE((key != nullptr) && (length == 5U) && (memcmp(key, expected, 5U) == 0));
  free(key);
  length = 99U;
  IS_TRUE(ScanIe::wepKey("01020304zz", &length) == nullptr);
  IS_TRUE(ScanIe::wepKey("abcdef", &length) == nullptr);
  IS_TRUE(ScanIe::wepKey("\"abcdef\"", &length) == nullptr);
  IS_EQUAL(length, 99U);
  END_IT
}

bool test_wpa_errors() {
  IT("returns the SDK's error codes for a malformed WPA element, and its two other key managements");
  ScanIe::Data d;
  const Bytes start = { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00, 0x50, 0xf2, 2 };
  const Bytes pairwise = { 1, 0, 0x00, 0x50, 0xf2, 2 };
  const auto withTail = [&d](const Bytes& head, const Bytes& tail) -> int32_t {
    Bytes body = head;
    body.insert(body.end(), tail.begin(), tail.end());
    return parse(element(221U, body), d);
  };
  Bytes wpa = start;
  wpa.insert(wpa.end(), pairwise.begin(), pairwise.end());
  IS_EQUAL(withTail(start, { 0 }), -5);
  IS_EQUAL(withTail(start, { 0, 0 }), -4);
  IS_EQUAL(withTail(wpa, { 0 }), -7);
  IS_EQUAL(withTail(wpa, { 1, 0 }), -6);
  IS_EQUAL(withTail(wpa, { 1, 0, 0x00, 0x50, 0xf2, 1, 0x34, 0x12 }), 0);
  IS_EQUAL(d.keyMgmt, ScanIe::keyMgmtIeee8021x);
  IS_EQUAL(d.capabilities, 0x1234);
  IS_EQUAL(withTail(wpa, { 1, 0, 0x00, 0x50, 0xf2, 3 }), 0);
  IS_EQUAL(d.keyMgmt, 0);
  IS_EQUAL(d.capabilities, 0);
  Bytes other = element(221U, wpa);
  other[0] = 222U;
  IS_EQUAL(parse(other, d), -2);
  other = element(221U, wpa);
  other[1]--;
  IS_EQUAL(parse(other, d), -2);
  other = element(221U, wpa);
  other[6] = 2U;
  IS_EQUAL(parse(other, d), -2);
  END_IT
}

bool test_hex_and_wep_limits() {
  IT("refuses a character just outside the digits, a quote never closed and a length between the keys'");
  IS_EQUAL(ScanIe::hexByte("/0"), -1);
  IS_EQUAL(ScanIe::hexByte("0/"), -1);
  IS_EQUAL(ScanIe::hexByte("`0"), -1);
  IS_EQUAL(ScanIe::hexByte("@0"), -1);
  size_t length = 99U;
  IS_TRUE(ScanIe::wepKey("\"abcdef", &length) == nullptr);
  IS_TRUE(ScanIe::wepKey("abcdefg", &length) == nullptr);
  IS_TRUE(ScanIe::wepKey("", &length) == nullptr);
  IS_EQUAL(length, 99U);
  uint8_t* key = ScanIe::wepKey("abcde", &length);
  IS_TRUE((key != nullptr) && (length == 5U) && (memcmp(key, "abcde", 6U) == 0));
  free(key);
  key = ScanIe::wepKey("000102030405060708090a0b0c", &length);
  IS_TRUE((key != nullptr) && (length == 13U) && (key[12] == 12U) && (key[13] == 0U));
  free(key);
  END_IT
}

int main() {
  SUITE("WifiScanIe");
  test_rsn_psk_ccmp();
  test_rsn_unknown_akms_are_none();
  test_rsn_cipher_map();
  test_rsn_short_forms();
  test_rsn_errors();
  test_rsn_pmkids();
  test_wpa_element();
  test_hex();
  test_wep_key_forms();
  test_wpa_errors();
  test_hex_and_wep_limits();
  FINISH
}
