#include <cstring>
#include <memory>
#include <vector>

#include "BDDTest.h"
#include "esp8266Net80211InputRules.hpp"

namespace {

  namespace Input = Esp8266Net80211::InputRules;
  using Bytes = std::vector<uint8_t>;

  // A heap copy exactly as long as the bytes, so that AddressSanitizer catches a read past them.
  struct Buffer {
    explicit Buffer(const Bytes& bytes) :
      data(new uint8_t[bytes.size()]),
      size(bytes.size()) { memcpy(data.get(), bytes.data(), size); }
    std::unique_ptr<uint8_t[]> data;
    size_t size;
  };

  Bytes element(uint8_t id, const Bytes& body) {
    Bytes b = { id, static_cast<uint8_t>(body.size()) };
    b.insert(b.end(), body.begin(), body.end());
    return b;
  }

  Bytes filled(size_t length, uint8_t value) { return Bytes(length, value); }

  Bytes join(std::initializer_list<Bytes> parts) {
    Bytes all;
    for(const Bytes& part : parts) { all.insert(all.end(), part.begin(), part.end()); }
    return all;
  }

  // A management header (transmitter and BSSID 02 00 00 00 00 22), then a beacon's fixed fields
  // (interval 100, capability 0x0431) and the elements.
  Bytes beacon(const Bytes& elements) {
    Bytes frame = { 0x80, 0x00, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0, 0, 0, 0, 0x22, 0x02, 0, 0, 0, 0, 0x22, 0, 0 };
    const Bytes fixed = { 1, 2, 3, 4, 5, 6, 7, 8, 0x64, 0x00, 0x31, 0x04 };
    frame.insert(frame.end(), fixed.begin(), fixed.end());
    frame.insert(frame.end(), elements.begin(), elements.end());
    return frame;
  }

  Input::BeaconContext context(uint8_t channel) {
    Input::BeaconContext c{};
    c.channel = channel;
    return c;
  }

  uint32_t parse(const Buffer& frame, const Input::BeaconContext& c, Input::Beacon& out) { return Input::parseBeacon(frame.data.get(), static_cast<uint32_t>(frame.size - 24U), c, out); }

  const Bytes ssid = element(0, { 'a', 'b' });
  const Bytes rates = element(1, { 0x82, 0x84, 0x8b, 0x96 });
  const Bytes ds6 = element(3, { 6 });
  const Bytes rsnPsk = element(48, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0x0c, 0x00 });

  struct Received {
    int32_t calls = 0;
    int32_t type = -1;
    const uint8_t* sa = nullptr;
    const uint8_t* oui = nullptr;
    const uint8_t* data = nullptr;
    uint8_t length = 0;
    int32_t rssi = 0;
  } received;

  void onManufacturer(int32_t type, const uint8_t* sa, const uint8_t* oui, const uint8_t* data, uint8_t length, int32_t rssi) {
    received.calls++;
    received.type = type;
    received.sa = sa;
    received.oui = oui;
    received.data = data;
    received.length = length;
    received.rssi = rssi;
  }

  // The profile as the SDK's scan sets it up before parsing.
  struct Profile {
    uint8_t bytes[5] = { 1, 1, 0, 0, 0 };
  };

  bool parseRsn(const Bytes& ie, Profile& profile) {
    const Buffer buffer(ie);
    return Input::parseRsn(buffer.data.get(), profile.bytes);
  }

  bool parseWpa(const Bytes& ie, Profile& profile) {
    const Buffer buffer(ie);
    return Input::parseWpa(buffer.data.get(), profile.bytes);
  }

  // RSN version 1 with the group suite, the pairwise suites and the AKM suites, under 00-0F-AC.
  Bytes rsn(uint8_t group, const Bytes& pairwise, const Bytes& akms) {
    Bytes body = { 1, 0, 0x00, 0x0f, 0xac, group, static_cast<uint8_t>(pairwise.size()), 0 };
    for(const uint8_t p : pairwise) { body.insert(body.end(), { 0x00, 0x0f, 0xac, p }); }
    body.insert(body.end(), { static_cast<uint8_t>(akms.size()), 0 });
    for(const uint8_t a : akms) { body.insert(body.end(), { 0x00, 0x0f, 0xac, a }); }
    return element(48, body);
  }

  Bytes wpa(uint8_t group, uint8_t pairwise, uint8_t akm) {
    return element(221, { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00, 0x50, 0xf2, group, 1, 0, 0x00, 0x50, 0xf2, pairwise, 1, 0, 0x00, 0x50, 0xf2, akm });
  }

  // A data frame: 24 or 30 bytes of header with the four addresses filled with 1, 2, 3 and 4,
  // then the body.
  Bytes dataFrame(uint8_t direction, const Bytes& body) {
    Bytes frame = { 0x08, direction, 0, 0 };
    for(uint8_t a = 1U; a <= 3U; a++) { frame.insert(frame.end(), 6U, a); }
    frame.insert(frame.end(), { 0, 0 });
    if(direction == 3U) { frame.insert(frame.end(), 6U, 4U); }
    frame.insert(frame.end(), body.begin(), body.end());
    return frame;
  }

  Bytes action(uint8_t fc1, uint8_t category, uint8_t code, size_t bodyLength) {
    Bytes frame = { 0xd0, fc1, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0 };
    if((fc1 & 0x40U) != 0U) { frame.insert(frame.end(), 8U, 0U); }
    Bytes body(bodyLength < 2U ? 2U : bodyLength, 0U);
    body[0] = category;
    body[1] = code;
    frame.insert(frame.end(), body.begin(), body.end());
    return frame;
  }

  bool drops(const Bytes& frame, uint32_t length, const uint8_t* bss) {
    const Buffer buffer(frame);
    return Input::dropAction(buffer.data.get(), length, bss);
  }

  const uint8_t accessPoint[6] = { 2, 2, 2, 2, 2, 2 };

}  // namespace

bool test_beacon_fields() {
  IT("finds the elements of a beacon and reads its fixed fields");
  const Bytes tim = element(5, { 0, 1, 0, 0 });
  const Bytes country = element(7, { 'H', 'U', ' ' });
  const Bytes erp = element(42, { 0x04 });
  const Bytes htcap = element(45, filled(26, 0));
  const Bytes xrates = element(50, { 0x0c, 0x12, 0x18, 0x24 });
  const Bytes htinfo = element(61, filled(22, 0));
  const Bytes wmm = element(221, join({ { 0x00, 0x50, 0xf2, 2, 1, 1 }, filled(18, 0) }));
  const Bytes wps = element(221, { 0x00, 0x50, 0xf2, 4, 0x10, 0x4a });
  const Buffer frame(beacon(join({ ssid, rates, ds6, tim, country, erp, htcap, rsnPsk, xrates, htinfo, wmm, wps })));
  Input::BeaconContext c = context(6);
  c.timBase = frame.data.get();
  Input::Beacon out{};
  IS_EQUAL(parse(frame, c, out), 0U);
  const uint8_t* const elements = frame.data.get() + 36;
  IS_TRUE(out.elements == elements);
  IS_EQUAL(out.elementsLength, static_cast<int32_t>(frame.size - 36U));
  IS_TRUE(out.timestamp == frame.data.get() + 24);
  IS_EQUAL(out.interval, 100U);
  IS_EQUAL(out.capability, 0x0431U);
  IS_EQUAL(out.channel, 6U);
  IS_EQUAL(out.receivedOn, 6U);
  IS_TRUE(out.ssid == elements);
  IS_TRUE(out.rates == elements + 4);
  size_t at = ssid.size() + rates.size() + ds6.size();
  IS_TRUE(out.tim == elements + at);
  IS_EQUAL(out.timOffset, 36U + at);
  at += tim.size();
  IS_TRUE(out.country == elements + at);
  at += country.size();
  IS_EQUAL(out.erp, 0x104U);
  at += erp.size();
  IS_TRUE(out.htcap == elements + at);
  at += htcap.size();
  IS_TRUE(out.rsn == elements + at);
  at += rsnPsk.size();
  IS_TRUE(out.xrates == elements + at);
  at += xrates.size();
  IS_TRUE(out.htinfo == elements + at);
  at += htinfo.size();
  IS_TRUE(out.wme == elements + at);
  at += wmm.size();
  IS_TRUE(out.wps == elements + at);
  IS_TRUE(out.wpa == nullptr);
  END_IT
}

bool test_beacon_result_bits() {
  IT("flags a beacon off its channel, without an SSID, or with too many rates");
  Input::Beacon out{};
  const Buffer other(beacon(join({ ssid, rates, element(3, { 11 }) })));
  IS_EQUAL(parse(other, context(6), out), Input::offChannel);
  IS_EQUAL(out.channel, 11U);
  const Buffer noSsid(beacon(rates));
  IS_EQUAL(parse(noSsid, context(6), out), Input::ssidInvalid);
  const Buffer longSsid(beacon(join({ element(0, filled(33, 'x')), rates })));
  IS_EQUAL(parse(longSsid, context(6), out), Input::ssidInvalid);
  const Buffer sixteen(beacon(join({ ssid, element(1, filled(16, 2)) })));
  IS_EQUAL(parse(sixteen, context(6), out), Input::ratesInvalid);
  const Buffer tooMany(beacon(join({ ssid, element(1, filled(10, 2)), element(50, filled(6, 4)) })));
  IS_EQUAL(parse(tooMany, context(6), out), Input::xratesInvalid);
  const Buffer noRates(beacon(ssid));
  IS_EQUAL(parse(noRates, context(6), out), Input::ratesInvalid);
  END_IT
}

bool test_beacon_bad_lengths() {
  IT("stops at a frame too short for its fixed fields or an element running past the end");
  Input::Beacon out{};
  out.ssid = ssid.data();
  Bytes shortFrame = beacon({});
  shortFrame.pop_back();
  const Buffer cut(shortFrame);
  IS_EQUAL(parse(cut, context(6), out), Input::badElementLength);
  IS_TRUE(out.transmitter == cut.data.get() + 10);
  IS_TRUE(out.ssid == ssid.data());
  Bytes overrun = beacon(join({ ssid, rates }));
  overrun.push_back(1);
  overrun.push_back(9);
  overrun.push_back(0x82);
  const Buffer past(overrun);
  IS_EQUAL(parse(past, context(6), out), Input::badElementLength);
  Bytes trailing = beacon(join({ ssid, rates }));
  trailing.push_back(0xdd);
  const Buffer oneMore(trailing);
  IS_EQUAL(parse(oneMore, context(6), out), 0U);
  END_IT
}

bool test_beacon_drops_short_elements() {
  IT("drops a country, HT capabilities or HT information element too short to use");
  Input::Beacon out{};
  const Buffer frame(beacon(join({ ssid, rates, element(7, { 'H', 'U' }), element(45, filled(25, 0)), element(61, filled(21, 0)) })));
  IS_EQUAL(parse(frame, context(6), out), 0U);
  IS_TRUE(out.country == nullptr);
  IS_TRUE(out.htcap == nullptr);
  IS_TRUE(out.htinfo == nullptr);
  END_IT
}

bool test_beacon_first_ssid_and_empty_ds() {
  IT("takes the first SSID, and ignores a DS parameter element with no channel at the end");
  Input::Beacon out{};
  const Buffer frame(beacon(join({ ssid, element(0, { 'z' }), rates, element(3, {}) })));
  IS_EQUAL(parse(frame, context(6), out), 0U);
  IS_TRUE(out.ssid == frame.data.get() + 36);
  IS_EQUAL(out.channel, 6U);
  END_IT
}

bool test_beacon_manufacturer_element() {
  IT("hands an ESP manufacturer element to the callback, but not one too short for its fields");
  received = Received{};
  const Bytes manufacturer = element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0xaa, 0xbb, 0xcc, 1, 2, 3, 4 });
  const Buffer frame(beacon(join({ ssid, rates, manufacturer })));
  Input::BeaconContext c = context(6);
  c.manufacturer = onManufacturer;
  c.frameType = 2;
  c.rssi = -40;
  Input::Beacon out{};
  IS_EQUAL(parse(frame, c, out), 0U);
  const uint8_t* const ie = frame.data.get() + 36 + ssid.size() + rates.size();
  IS_EQUAL(received.calls, 1);
  IS_EQUAL(received.type, 2);
  IS_TRUE(received.sa == frame.data.get() + 10);
  IS_TRUE(received.oui == ie + 7);
  IS_TRUE(received.data == ie + 10);
  IS_EQUAL(received.length, 4U);
  IS_EQUAL(received.rssi, -40);
  const Buffer cut(beacon(join({ ssid, rates, element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0xaa }) })));
  IS_EQUAL(parse(cut, c, out), 0U);
  IS_EQUAL(received.calls, 1);
  END_IT
}

bool test_beacon_esp_elements() {
  IT("reads the ESP vendor elements of types 1, 3 and 5, a short type 3 left out");
  const Bytes one = element(221, { 0x18, 0xfe, 0x34, 1, 9 });
  const Bytes three = element(221, { 0x18, 0xfe, 0x34, 3, 0, 0, 0, 0x34, 0x12, 0 });
  const Bytes five = element(221, { 0x18, 0xfe, 0x34, 5, 0, 1 });
  const Buffer frame(beacon(join({ ssid, rates, one, three, five })));
  Input::Beacon out{};
  IS_EQUAL(parse(frame, context(6), out), 0U);
  IS_TRUE(out.espElement == frame.data.get() + 36 + ssid.size() + rates.size());
  IS_EQUAL(out.espValue, 0x1234U);
  IS_EQUAL(out.espFlag, 1U);
  const Buffer cut(beacon(join({ ssid, rates, element(221, { 0x18, 0xfe, 0x34, 3, 0 }) })));
  IS_EQUAL(parse(cut, context(6), out), 0U);
  IS_EQUAL(out.espValue, 0U);
  END_IT
}

bool test_beacon_prestandard_ht() {
  IT("takes Broadcom's HT elements as HT capabilities and information, only when told to");
  const Bytes cap = element(221, join({ { 0x00, 0x90, 0x4c, 0x33 }, filled(26, 0) }));
  const Bytes info = element(221, join({ { 0x00, 0x90, 0x4c, 0x34 }, filled(22, 0) }));
  const Buffer frame(beacon(join({ ssid, rates, cap, info })));
  const uint8_t* const vendor = frame.data.get() + 36 + ssid.size() + rates.size();
  Input::BeaconContext c = context(6);
  Input::Beacon out{};
  IS_EQUAL(parse(frame, c, out), 0U);
  IS_TRUE(out.htcap == nullptr && out.htinfo == nullptr);
  c.preStandardHt = true;
  IS_EQUAL(parse(frame, c, out), 0U);
  IS_TRUE(out.htcap == vendor);
  IS_TRUE(out.htinfo == vendor + cap.size());
  const Buffer standard(beacon(join({ ssid, rates, element(61, filled(22, 0)), info })));
  IS_EQUAL(parse(standard, c, out), 0U);
  IS_TRUE(out.htinfo == standard.data.get() + 36 + ssid.size() + rates.size());
  IS_TRUE(out.htcap == nullptr);
  END_IT
}

bool test_rsn_profile() {
  IT("takes an RSN element's suites into the profile in the SDK's codes");
  Profile p;
  IS_TRUE(parseRsn(rsnPsk, p));
  const uint8_t psk[5] = { 3, 5, 3, 0, 3 };
  IS_TRUE(memcmp(p.bytes, psk, 5) == 0);
  p = Profile();
  IS_TRUE(parseRsn(rsn(2, { 2, 4 }, { 1 }), p));
  IS_EQUAL(p.bytes[1], Input::keyManagementRsn8021x);
  IS_EQUAL(p.bytes[2], Input::cipherCcmp);
  IS_EQUAL(p.bytes[4], Input::cipherTkip);
  p = Profile();
  IS_TRUE(parseRsn(rsn(4, { 4, 2 }, { 8 }), p));
  IS_EQUAL(p.bytes[2], Input::cipherCcmp);
  IS_EQUAL(p.bytes[1], 1U);                      // SAE: left as it was
  p = Profile();
  IS_TRUE(parseRsn(rsn(1, { 3 }, { 2 }), p));
  IS_EQUAL(p.bytes[4], Input::cipherWep);
  IS_EQUAL(p.bytes[2], Input::cipherWrap);
  END_IT
}

bool test_rsn_bounds() {
  IT("leaves the profile alone for a short or unknown RSN element and stops at a cut suite list");
  Profile p;
  const Profile untouched;
  IS_FALSE(Input::parseRsn(nullptr, p.bytes));
  Bytes v2 = rsnPsk;
  v2[2] = 2;
  IS_FALSE(parseRsn(v2, p));
  IS_FALSE(parseRsn(element(48, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00 }), p));
  IS_TRUE(memcmp(p.bytes, untouched.bytes, 5) == 0);
  IS_FALSE(parseRsn(element(48, { 1, 0, 0x00, 0x0f, 0xac, 4, 2, 0, 0x00, 0x0f, 0xac, 4, 0x00, 0x0f }), p));
  IS_EQUAL(p.bytes[2], Input::cipherCcmp);
  p = Profile();
  IS_FALSE(parseRsn(element(48, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1 }), p));
  p = Profile();
  IS_FALSE(parseRsn(element(48, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac }), p));
  IS_EQUAL(p.bytes[1], 1U);
  END_IT
}

bool test_wpa_profile() {
  IT("takes a WPA element's suites into the profile, and leaves it alone for a short one");
  Profile p;
  IS_TRUE(parseWpa(wpa(2, 2, 2), p));
  const uint8_t psk[5] = { 3, 3, 1, 0, 1 };
  IS_TRUE(memcmp(p.bytes, psk, 5) == 0);
  p = Profile();
  IS_TRUE(parseWpa(wpa(2, 4, 1), p));
  IS_EQUAL(p.bytes[1], Input::keyManagementWpa8021x);
  IS_EQUAL(p.bytes[2], Input::cipherCcmp);
  p = Profile();
  IS_TRUE(parseWpa(wpa(2, 3, 2), p));
  IS_EQUAL(p.bytes[2], Input::cipherUnknown);
  p = Profile();
  const Profile untouched;
  IS_FALSE(parseWpa(element(221, { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00, 0x50, 0xf2 }), p));
  IS_TRUE(memcmp(p.bytes, untouched.bytes, 5) == 0);
  END_IT
}

bool test_setup_rates() {
  IT("fills a rate set from the rates and extended rates, cut to 15");
  uint8_t set[17];
  memset(set, 0xee, sizeof(set));
  const Bytes eight = element(1, { 1, 2, 3, 4, 5, 6, 7, 8 });
  Input::setupRates(set, eight.data(), element(50, { 9, 10, 11, 12 }).data());
  IS_EQUAL(set[0], 12U);
  IS_EQUAL(set[12], 12U);
  IS_EQUAL(set[13], 0U);
  Input::setupRates(set, eight.data(), element(50, filled(10, 9)).data());
  IS_EQUAL(set[0], 15U);
  IS_EQUAL(set[15], 9U);
  Input::setupRates(set, element(1, filled(20, 7)).data(), nullptr);
  IS_EQUAL(set[0], 15U);
  IS_EQUAL(set[15], 7U);
  IS_EQUAL(set[16], 0xeeU);
  END_IT
}

bool test_only_11b_rates() {
  IT("takes rates for 802.11b alone only when no extended rates come and each is a b rate");
  const Bytes rates11b = element(1, { 0x82, 0x84, 0x8b, 0x96 });
  const Bytes xrates = element(50, { 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6c });
  IS_TRUE(Input::only11bRates(rates11b.data(), nullptr));
  IS_TRUE(Input::only11bRates(element(1, { 0x82, 0x84 }).data(), nullptr));
  IS_TRUE(Input::only11bRates(element(1, {}).data(), nullptr));
  IS_FALSE(Input::only11bRates(rates11b.data(), xrates.data()));
  IS_FALSE(Input::only11bRates(element(1, { 0x0c, 0x12 }).data(), nullptr));
  IS_FALSE(Input::only11bRates(element(1, { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 }).data(), nullptr));
  IS_FALSE(Input::only11bRates(nullptr, nullptr));
  END_IT
}

bool test_drop_action() {
  IT("drops an action frame from another access point or too short for its fixed fields");
  IS_FALSE(drops(action(0, 3, 0, 9), 9, accessPoint));
  IS_TRUE(drops(action(0, 3, 0, 9), 8, accessPoint));
  IS_TRUE(drops(action(0, 3, 1, 9), 8, accessPoint));
  IS_FALSE(drops(action(0, 3, 2, 6), 6, accessPoint));
  IS_TRUE(drops(action(0, 3, 2, 6), 5, accessPoint));
  IS_FALSE(drops(action(0, 7, 0, 3), 3, accessPoint));
  IS_TRUE(drops(action(0, 7, 1, 3), 2, accessPoint));
  IS_FALSE(drops(action(0, 8, 0, 2), 2, accessPoint));
  IS_TRUE(drops(action(0, 8, 0, 2), 1, accessPoint));
  const uint8_t other[6] = { 9, 9, 9, 9, 9, 9 };
  IS_TRUE(drops(action(0, 8, 0, 2), 2, other));
  IS_FALSE(drops(action(0, 127, 0, 2), 2, other));
  IS_FALSE(drops(action(0, 3, 0, 9), 9, nullptr));
  IS_FALSE(drops(action(0x40, 3, 0, 9), 17, accessPoint));
  IS_TRUE(drops(action(0x40, 3, 0, 9), 16, accessPoint));
  IS_FALSE(drops(action(0x40, 127, 0, 2), 10, other));
  IS_TRUE(drops(action(0x40, 127, 0, 2), 9, other));
  END_IT
}

bool test_decap_rfc1042() {
  IT("turns an RFC 1042 data frame from the access point into an Ethernet frame");
  Buffer frame(dataFrame(2, { 0xaa, 0xaa, 3, 0, 0, 0, 0x08, 0x00, 0x45, 0, 0, 20 }));
  uint8_t* const payload = frame.data.get() + 24;
  uint16_t length = 12;
  const uint8_t* const eh = Input::decap(frame.data.get(), payload, length);
  IS_TRUE(eh == payload - 6);
  IS_EQUAL(length, 18U);
  const uint8_t expected[16] = { 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 0x08, 0x00, 0x45, 0 };
  IS_TRUE(memcmp(eh, expected, sizeof(expected)) == 0);
  END_IT
}

bool test_decap_other_bodies() {
  IT("keeps IPX and non-SNAP bodies as 802.3, and takes the addresses by direction");
  Buffer ipx(dataFrame(1, { 0xaa, 0xaa, 3, 0, 0, 0, 0x81, 0x37, 0xff, 0xff }));
  uint16_t length = 10;
  const uint8_t* eh = Input::decap(ipx.data.get(), ipx.data.get() + 24, length);
  IS_TRUE(eh == ipx.data.get() + 10);
  IS_EQUAL(length, 24U);
  const uint8_t toDs[14] = { 3, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2, 0, 10 };
  IS_TRUE(memcmp(eh, toDs, sizeof(toDs)) == 0);
  IS_EQUAL(eh[14], 0xaaU);
  Buffer plain(dataFrame(0, { 0x42, 0x42, 3, 0, 0, 0, 0, 0 }));
  length = 8;
  eh = Input::decap(plain.data.get(), plain.data.get() + 24, length);
  const uint8_t noDs[14] = { 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 0, 8 };
  IS_TRUE(memcmp(eh, noDs, sizeof(noDs)) == 0);
  Buffer wds(dataFrame(3, { 0xaa, 0xaa, 3, 0, 0, 0, 0x08, 0x06 }));
  length = 8;
  eh = Input::decap(wds.data.get(), wds.data.get() + 30, length);
  const uint8_t fourAddress[14] = { 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 0x08, 0x06 };
  IS_TRUE(memcmp(eh, fourAddress, sizeof(fourAddress)) == 0);
  END_IT
}

bool test_holds_whole_frame() {
  IT("takes only a data frame with one whole MSDU");
  uint8_t wh[34] = { 0x88U, 0x01U };                          // QoS data to the access point
  IS_TRUE(Input::holdsWholeFrame(wh, 26U + 60U + 4U, 26U, 60U));
  IS_TRUE(Input::holdsWholeFrame(wh, 26U + 76U + 4U, 26U, 60U));   // 16 octets of cipher fields off
  IS_FALSE(Input::holdsWholeFrame(wh, 26U + 13U, 26U, 9U));
  IS_TRUE(Input::holdsWholeFrame(wh, 26U + 24U + 4U, 26U, 8U));
  IS_FALSE(Input::holdsWholeFrame(wh, 26U + 23U + 4U, 26U, 7U));
  IS_FALSE(Input::holdsWholeFrame(wh, 26U + 12U + 4U, 26U, static_cast<uint16_t>(12U - 16U)));
  wh[1] = 0x05U;                                              // more fragments
  IS_FALSE(Input::holdsWholeFrame(wh, 90U, 26U, 60U));
  wh[1] = 0x01U;
  wh[22] = 0x31U;                                             // fragment 1
  IS_FALSE(Input::holdsWholeFrame(wh, 90U, 26U, 60U));
  wh[22] = 0x30U;
  wh[24] = 0x80U;                                             // A-MSDU
  IS_FALSE(Input::holdsWholeFrame(wh, 90U, 26U, 60U));
  wh[0] = 0x08U;                                              // without QoS these octets are body
  IS_TRUE(Input::holdsWholeFrame(wh, 88U, 24U, 60U));
  wh[0] = 0x88U;
  wh[1] = 0x03U;                                              // four addresses
  IS_TRUE(Input::holdsWholeFrame(wh, 96U, 32U, 60U));
  wh[30] = 0x80U;
  IS_FALSE(Input::holdsWholeFrame(wh, 96U, 32U, 60U));
  END_IT
}

bool test_header_and_tid() {
  IT("counts a received frame's header and keys its duplicate detection on the QoS TID");
  Bytes frame(32, 0);
  frame[0] = 0x80;
  IS_EQUAL(Input::headerLengthOf(frame.data()), 24U);
  IS_EQUAL(Input::sequenceRecord(frame.data()), 16U);
  frame[0] = 0x88;
  frame[1] = 0x02;
  frame[24] = 0x15;
  IS_EQUAL(Input::headerLengthOf(frame.data()), 26U);
  IS_EQUAL(Input::sequenceRecord(frame.data()), 5U);
  frame[1] = 0x03;
  frame[30] = 0x07;
  IS_EQUAL(Input::headerLengthOf(frame.data()), 32U);
  IS_EQUAL(Input::sequenceRecord(frame.data()), 7U);
  frame[0] = 0x08;
  IS_EQUAL(Input::headerLengthOf(frame.data()), 30U);
  IS_EQUAL(Input::sequenceRecord(frame.data()), 16U);
  END_IT
}

bool test_body_length() {
  IT("gives a received frame's body length, and none to a frame shorter than its header and FCS");
  Bytes frame(32, 0);
  frame[0] = 0x80;
  uint16_t length = 0xffff;
  IS_TRUE(Input::bodyLengthOf(frame.data(), 28, length));
  IS_EQUAL(length, 0U);
  IS_TRUE(Input::bodyLengthOf(frame.data(), 100, length));
  IS_EQUAL(length, 72U);
  length = 0xffff;
  IS_FALSE(Input::bodyLengthOf(frame.data(), 27, length));
  IS_EQUAL(length, 0xffffU);
  frame[0] = 0x88;
  frame[1] = 0x03;
  IS_FALSE(Input::bodyLengthOf(frame.data(), 35, length));
  IS_TRUE(Input::bodyLengthOf(frame.data(), 36, length));
  IS_EQUAL(length, 0U);
  END_IT
}

bool test_carries_data() {
  IT("counts no null data subtype as carrying data, CF and QoS ones included");
  for(uint8_t subtype = 0; subtype < 16U; ++subtype) {
    const uint8_t wh[24] = { static_cast<uint8_t>((subtype << 4U) | 8U) };
    IS_EQUAL(Input::carriesData(wh), subtype < 4U || (subtype >= 8U && subtype < 12U));
  }
  END_IT
}

// An ESP-NOW frame's header from station 02:..:sender, its retry bit set or not.
Bytes vendorFrame(uint8_t sender, bool retry) {
  Bytes wh(24, 0);
  wh[0] = 0xd0;
  wh[1] = retry ? 0x08 : 0x00;
  wh[10] = 0x02;
  wh[15] = sender;
  return wh;
}

bool test_vendor_repeats() {
  IT("knows a sender's repeated vendor frame with the frames of others in between, and nothing else as one");
  Input::VendorRepeats repeats;
  const uint8_t nonce[4] = { 1, 2, 3, 4 };
  const uint8_t next[4] = { 1, 2, 3, 5 };
  IS_FALSE(repeats.isRepeat(vendorFrame(1, true).data(), nonce));        // its first try was not heard
  repeats.remember(vendorFrame(1, true).data(), nonce);
  IS_TRUE(repeats.isRepeat(vendorFrame(1, true).data(), nonce));
  IS_FALSE(repeats.isRepeat(vendorFrame(1, false).data(), nonce));
  IS_FALSE(repeats.isRepeat(vendorFrame(1, true).data(), next));
  IS_FALSE(repeats.isRepeat(vendorFrame(2, true).data(), nonce));

  for(uint8_t other = 2; other <= Input::VendorRepeats::senders; ++other) { repeats.remember(vendorFrame(other, false).data(), next); }
  IS_TRUE(repeats.isRepeat(vendorFrame(1, true).data(), nonce));
  repeats.remember(vendorFrame(1, false).data(), next);                  // takes the place of its last one
  IS_FALSE(repeats.isRepeat(vendorFrame(1, true).data(), nonce));
  IS_TRUE(repeats.isRepeat(vendorFrame(1, true).data(), next));
  IS_TRUE(repeats.isRepeat(vendorFrame(2, true).data(), next));

  repeats.remember(vendorFrame(0x77, false).data(), nonce);              // one sender too many: 2 was silent the longest
  IS_FALSE(repeats.isRepeat(vendorFrame(2, true).data(), next));
  IS_TRUE(repeats.isRepeat(vendorFrame(3, true).data(), next));
  IS_TRUE(repeats.isRepeat(vendorFrame(1, true).data(), next));
  END_IT
}

bool test_beacon_vendor_kinds() {
  IT("tells a WPA, a WMM and a WPS element apart, and takes no other under their OUI");
  const Bytes wpaPsk = wpa(2, 4, 2);
  const Buffer frame(beacon(join({ ssid, rates, wpaPsk })));
  Input::Beacon out{};
  IS_EQUAL(parse(frame, context(6), out), 0U);
  IS_TRUE(out.wpa == frame.data.get() + 36 + ssid.size() + rates.size());
  IS_TRUE(out.wme == nullptr && out.wps == nullptr);
  const Bytes others[] = {
    element(221, { 0x00, 0x50, 0xf2, 2, 2, 1, 0 }),    // WMM, another subtype
    element(221, { 0x00, 0x50, 0xf2, 2, 1 }),          // WMM, cut
    element(221, { 0x00, 0x50, 0xf2, 3, 1, 1, 0 }),
    element(221, { 0x00, 0x50, 0xf2 }),
  };
  for(const Bytes& other : others) {
    const Buffer otherFrame(beacon(join({ ssid, rates, other, element(1, { 0x82 }) })));
    IS_EQUAL(parse(otherFrame, context(6), out), 0U);
    IS_TRUE(out.wpa == nullptr && out.wme == nullptr && out.wps == nullptr);
  }
  END_IT
}

bool test_beacon_vendor_limits() {
  IT("leaves out an ESP flag that is clear or cut, a manufacturer element nobody asked for and another maker's HT");
  Input::Beacon out{};
  for(const Bytes& flag : { Bytes{ 0x18, 0xfe, 0x34, 5, 0, 0 }, Bytes{ 0x18, 0xfe, 0x34, 5, 0 } }) {
    // The next element's id is 1, where the flag of the cut one would be.
    const Buffer frame(beacon(join({ ssid, element(221, flag), rates })));
    IS_EQUAL(parse(frame, context(6), out), 0U);
    IS_EQUAL(out.espFlag, 0U);
  }
  const Buffer manufacturer(beacon(join({ ssid, rates, element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0xaa, 0xbb, 0xcc, 1, 2 }) })));
  IS_EQUAL(parse(manufacturer, context(6), out), 0U);
  Input::BeaconContext c = context(6);
  c.preStandardHt = true;
  const Buffer foreign(beacon(join({ ssid, rates, element(221, join({ { 0x00, 0x11, 0x22, 0x33 }, filled(26, 0) })), element(221, join({ { 0x00, 0x11, 0x22, 0x34 }, filled(22, 0) })),
                                     element(221, join({ { 0x00, 0x90, 0x4c, 0x35 }, filled(26, 0) })) })));
  IS_EQUAL(parse(foreign, c, out), 0U);
  IS_TRUE(out.htcap == nullptr && out.htinfo == nullptr);
  const Bytes htcap = element(45, filled(26, 0));
  const Buffer both(beacon(join({ ssid, rates, htcap, element(221, join({ { 0x00, 0x90, 0x4c, 0x33 }, filled(26, 0) })) })));
  IS_EQUAL(parse(both, c, out), 0U);
  IS_TRUE(out.htcap == both.data.get() + 36 + ssid.size() + rates.size());
  IS_TRUE(out.htinfo == nullptr);
  END_IT
}

bool test_beacon_erp_and_rates() {
  IT("takes an ERP element of one byte alone, and judges extended rates only next to rates");
  Input::Beacon out{};
  const Buffer erp(beacon(join({ ssid, rates, element(42, { 4, 0 }) })));
  IS_EQUAL(parse(erp, context(6), out), 0U);
  IS_EQUAL(out.erp, 0U);
  const Buffer alone(beacon(join({ ssid, element(50, filled(16, 4)) })));
  IS_EQUAL(parse(alone, context(6), out), Input::ratesInvalid);
  END_IT
}

bool test_foreign_suites() {
  IT("knows no cipher of another OUI, and no WPA element of another version");
  Profile p;
  Bytes foreign = rsnPsk;
  foreign[11] = 0x50;                             // the pairwise suite: 00-50-AC
  IS_TRUE(parseRsn(foreign, p));
  IS_EQUAL(p.bytes[2], Input::cipherUnknown);
  p = Profile();
  IS_FALSE(Input::parseWpa(nullptr, p.bytes));
  Bytes second = wpa(2, 4, 2);
  second[6] = 2;
  IS_FALSE(parseWpa(second, p));
  IS_EQUAL(p.bytes[0], 1U);
  END_IT
}

bool test_rfc1042_bytes() {
  IT("takes the RFC 1042 header off only when every byte of it is there, and never over AppleTalk ARP or IPX");
  const Bytes good = { 0xaa, 0xaa, 3, 0, 0, 0, 0x08, 0x00, 1, 2, 3, 4, 5, 6 };
  const auto lengthAfter = [](const Bytes& body) -> uint16_t {
    const Buffer frame(dataFrame(2, body));
    uint16_t length = static_cast<uint16_t>(body.size());
    (void)Input::decap(frame.data.get(), frame.data.get() + 24, length);
    return length;
  };
  const uint16_t taken = lengthAfter(good);
  for(size_t i = 0U; i < 6U; i++) {
    Bytes other = good;
    other[i] ^= 1U;
    IS_TRUE(lengthAfter(other) != taken);
  }
  Bytes special = good;
  special[6] = 0x80;
  special[7] = 0xf3;
  IS_TRUE(lengthAfter(special) != taken);
  special[6] = 0x81;
  special[7] = 0x37;
  IS_TRUE(lengthAfter(special) != taken);
  END_IT
}

bool test_rate_and_action_limits() {
  IT("takes no rate above 11 Mbit/s for an 802.11b one, and no length for the actions without fields");
  IS_FALSE(Input::only11bRates(element(1, { 34 }).data(), nullptr));   // 32 above 1 Mbit/s' code
  IS_FALSE(Input::only11bRates(element(1, { 54 }).data(), nullptr));
  IS_FALSE(drops(action(0, 3, 3, 2), 2, accessPoint));
  IS_FALSE(drops(action(0, 7, 2, 2), 2, accessPoint));
  IS_TRUE(drops(action(0, 7, 1, 2), 2, accessPoint));
  END_IT
}

int main() {
  SUITE("WifiNet80211Input");
  test_beacon_fields();
  test_beacon_result_bits();
  test_beacon_bad_lengths();
  test_beacon_drops_short_elements();
  test_beacon_first_ssid_and_empty_ds();
  test_beacon_manufacturer_element();
  test_beacon_esp_elements();
  test_beacon_prestandard_ht();
  test_rsn_profile();
  test_rsn_bounds();
  test_wpa_profile();
  test_setup_rates();
  test_only_11b_rates();
  test_drop_action();
  test_vendor_repeats();
  test_decap_rfc1042();
  test_decap_other_bodies();
  test_holds_whole_frame();
  test_header_and_tid();
  test_body_length();
  test_carries_data();
  test_beacon_vendor_kinds();
  test_beacon_vendor_limits();
  test_beacon_erp_and_rates();
  test_foreign_suites();
  test_rfc1042_bytes();
  test_rate_and_action_limits();
  FINISH
}
