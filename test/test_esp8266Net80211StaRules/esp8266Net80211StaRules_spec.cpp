#include <cstring>
#include <memory>
#include <vector>

#include "BDDTest.h"
#include "esp8266Net80211StaRules.hpp"

namespace {

  namespace Input = Esp8266Net80211::InputRules;
  namespace Sta = Esp8266Net80211::StaRules;
  using Bytes = std::vector<uint8_t>;

  // A heap copy exactly as long as the bytes, so that AddressSanitizer catches a read past them.
  struct Buffer {
    explicit Buffer(const Bytes& bytes) :
      data(new uint8_t[bytes.size()]),
      size(bytes.size()) { memcpy(data.get(), bytes.data(), size); }
    const uint8_t* end() const { return data.get() + size; }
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

  // A management header (transmitter and BSSID all 2), then an association response's fixed
  // fields (capability 0x0431, status 0, AID 0xc001) and the elements.
  Bytes assocResponse(const Bytes& elements) {
    Bytes frame = { 0x10, 0x00, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0 };
    const Bytes fixed = { 0x31, 0x04, 0, 0, 0x01, 0xc0 };
    frame.insert(frame.end(), fixed.begin(), fixed.end());
    frame.insert(frame.end(), elements.begin(), elements.end());
    return frame;
  }

  bool parseAssoc(const Buffer& frame, const Input::BeaconContext& context, Sta::AssocElements& out) { return Sta::parseAssocElements(frame.data.get(), frame.end(), context, out); }

  const Bytes rates = element(1, { 0x82, 0x84, 0x8b, 0x96 });
  const Bytes xrates = element(50, { 0x0c, 0x12, 0x18, 0x24 });
  const Bytes htcap = element(45, filled(26, 0));
  const Bytes htinfo = element(61, filled(22, 0));
  // A WMM parameter element: QoS info 0x83 (U-APSD, count 3), then the four AC records.
  const Bytes wmmParams = element(221, { 0x00, 0x50, 0xf2, 2, 1, 1, 0x83, 0, 0x03, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 });
  const Bytes broadcomHtCap = element(221, join({ { 0x00, 0x90, 0x4c, 0x33 }, filled(26, 0) }));
  const Bytes broadcomHtInfo = element(221, join({ { 0x00, 0x90, 0x4c, 0x34 }, filled(22, 0) }));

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

  // The ESP manufacturer element: 18-FE-34 type 0xdd, the manufacturer's OUI after a byte, then
  // its data.
  Bytes espManufacturer(const Bytes& data) {
    Bytes body = { 0x18, 0xfe, 0x34, 0xdd, 0x01, 0xaa, 0xbb, 0xcc };
    body.insert(body.end(), data.begin(), data.end());
    return element(221, body);
  }

}  // namespace

bool test_assoc_elements() {
  IT("finds the elements of an association response, the last of each kind");
  const Bytes rates2 = element(1, { 0x82 });
  const Buffer frame(assocResponse(join({ rates, xrates, htcap, htinfo, wmmParams, rates2, element(0, { 'a' }) })));
  Sta::AssocElements out{};
  IS_TRUE(parseAssoc(frame, Input::BeaconContext{}, out));
  const uint8_t* const elements = frame.data.get() + 30;
  IS_TRUE(out.xrates == elements + rates.size());
  size_t at = rates.size() + xrates.size();
  IS_TRUE(out.htcap == elements + at);
  at += htcap.size();
  IS_TRUE(out.htinfo == elements + at);
  at += htinfo.size();
  IS_TRUE(out.wme == elements + at);
  at += wmmParams.size();
  IS_TRUE(out.rates == elements + at);
  END_IT
}

bool test_assoc_bad_lengths() {
  IT("stops at an element running past the end, and drops HT elements too short to use");
  Sta::AssocElements out{};
  Bytes overrun = assocResponse(rates);
  overrun.insert(overrun.end(), { 1, 9, 0x82 });
  const Buffer past(overrun);
  IS_FALSE(parseAssoc(past, Input::BeaconContext{}, out));
  Bytes trailing = assocResponse(rates);
  trailing.push_back(0xdd);
  const Buffer oneMore(trailing);
  IS_TRUE(parseAssoc(oneMore, Input::BeaconContext{}, out));
  IS_TRUE(out.rates != nullptr);
  const Buffer shortHt(assocResponse(join({ rates, element(45, filled(25, 0)), element(61, filled(21, 0)) })));
  IS_TRUE(parseAssoc(shortHt, Input::BeaconContext{}, out));
  IS_TRUE(out.htcap == nullptr);
  IS_TRUE(out.htinfo == nullptr);
  Input::BeaconContext preStandard{};
  preStandard.preStandardHt = true;
  const Buffer shortVendorHt(assocResponse(join({ rates, element(221, join({ { 0x00, 0x90, 0x4c, 0x33 }, filled(25, 0) })) })));
  IS_TRUE(parseAssoc(shortVendorHt, preStandard, out));
  IS_TRUE(out.htcap == nullptr);
  END_IT
}

bool test_assoc_prestandard_ht() {
  IT("takes Broadcom's HT capabilities and information as their own when asked to");
  const Buffer frame(assocResponse(join({ rates, broadcomHtCap, broadcomHtInfo })));
  const uint8_t* const cap = frame.data.get() + 30 + rates.size();
  const uint8_t* const info = cap + broadcomHtCap.size();
  Sta::AssocElements out{};
  IS_TRUE(parseAssoc(frame, Input::BeaconContext{}, out));
  IS_TRUE(out.htcap == nullptr);
  IS_TRUE(out.htinfo == nullptr);
  Input::BeaconContext preStandard{};
  preStandard.preStandardHt = true;
  IS_TRUE(parseAssoc(frame, preStandard, out));
  IS_TRUE(out.htcap == cap);
  IS_TRUE(out.htinfo == info);
  const Buffer standardFirst(assocResponse(join({ rates, htcap, htinfo, broadcomHtCap, broadcomHtInfo })));
  IS_TRUE(parseAssoc(standardFirst, preStandard, out));
  IS_TRUE(out.htcap == standardFirst.data.get() + 30 + rates.size());
  IS_TRUE(out.htinfo == standardFirst.data.get() + 30 + rates.size() + htcap.size());
  END_IT
}

bool test_assoc_manufacturer_element() {
  IT("hands the ESP manufacturer element on, pre-standard HT or not, and only when it is complete");
  const Buffer frame(assocResponse(join({ rates, espManufacturer({ 7, 8, 9 }) })));
  Input::BeaconContext c{};
  c.manufacturer = onManufacturer;
  c.frameType = 4;
  c.rssi = -40;
  received = Received{};
  Sta::AssocElements out{};
  IS_TRUE(parseAssoc(frame, c, out));
  IS_EQUAL(received.calls, 1);
  IS_EQUAL(received.type, 4);
  IS_TRUE(received.sa == frame.data.get() + 10);
  const uint8_t* const ie = frame.data.get() + 30 + rates.size();
  IS_TRUE(received.oui == ie + 7);
  IS_TRUE(received.data == ie + 10);
  IS_EQUAL(received.length, 3U);
  IS_EQUAL(received.rssi, -40);
  c.preStandardHt = true;
  IS_TRUE(parseAssoc(frame, c, out));
  IS_EQUAL(received.calls, 2);
  const Buffer cut(assocResponse(join({ rates, element(221, { 0x18, 0xfe, 0x34, 0xdd, 0x01 }) })));
  IS_TRUE(parseAssoc(cut, c, out));
  IS_EQUAL(received.calls, 2);
  END_IT
}

bool test_rates_fit() {
  IT("accepts rates that fit a node's rate set with the extended ones");
  const Bytes eight = element(1, filled(8, 2));
  const Bytes sixteen = element(1, filled(16, 2));
  const Bytes seven = element(50, filled(7, 4));
  const Bytes eightMore = element(50, filled(8, 4));
  IS_FALSE(Sta::ratesFit(nullptr, nullptr));
  IS_TRUE(Sta::ratesFit(eight.data(), nullptr));
  IS_FALSE(Sta::ratesFit(sixteen.data(), nullptr));
  IS_TRUE(Sta::ratesFit(eight.data(), seven.data()));
  IS_FALSE(Sta::ratesFit(eight.data(), eightMore.data()));
  END_IT
}

bool test_wme_params() {
  IT("takes a WMM parameter element into the node once per parameter set count");
  uint8_t node[0x80] = {};
  const Buffer params(wmmParams);
  IS_EQUAL(Sta::parseWmeParams(node, params.data.get()), 1);
  IS_EQUAL(node[Sta::wmeCountOffset], 3U);
  IS_EQUAL(node[Sta::wmeUapsdOffset], 0x80U);
  const uint8_t expected[24] = { 0, 3, 4, 10, 0, 0, 0, 7, 4, 10, 0, 0, 0, 2, 3, 4, 0x5e, 0, 0, 2, 2, 3, 0x2f, 0 };
  IS_TRUE(memcmp(node + Sta::wmeCountOffset + 1, expected, sizeof(expected)) == 0);
  node[Sta::wmeCountOffset + 2] = 0x55U;
  IS_EQUAL(Sta::parseWmeParams(node, params.data.get()), 0);
  IS_EQUAL(node[Sta::wmeCountOffset + 2], 0x55U);
  const Buffer info(element(221, { 0x00, 0x50, 0xf2, 2, 0, 1, 0x84 }));
  IS_EQUAL(Sta::parseWmeParams(node, info.data.get()), -1);
  END_IT
}

bool test_find_challenge() {
  IT("finds the challenge text after an authentication frame's fixed fields");
  const uint8_t* challenge = &rates[0];
  const Buffer none({ 0x10 });
  IS_TRUE(Sta::findChallenge(none.data.get(), none.data.get(), challenge));
  IS_TRUE(challenge == nullptr);
  IS_TRUE(Sta::findChallenge(none.data.get(), none.end(), challenge));
  IS_TRUE(challenge == nullptr);
  const Buffer text(element(16, filled(128, 0x5a)));
  IS_TRUE(Sta::findChallenge(text.data.get(), text.end(), challenge));
  IS_TRUE(challenge == text.data.get());
  const Buffer other(element(221, filled(4, 0)));
  IS_TRUE(Sta::findChallenge(other.data.get(), other.end(), challenge));
  IS_TRUE(challenge == nullptr);
  Bytes cutBytes = element(16, filled(128, 0x5a));
  cutBytes.pop_back();
  const Buffer cut(cutBytes);
  IS_FALSE(Sta::findChallenge(cut.data.get(), cut.end(), challenge));
  END_IT
}

bool test_channel_switch() {
  IT("reads a channel switch announcement only when it carries the count and a channel of the table");
  uint8_t channel = 0;
  uint8_t count = 0;
  const Buffer csa(element(37, { 1, 11, 5 }));
  IS_TRUE(Sta::parseChannelSwitch(csa.data.get(), 1U, 14U, channel, count));
  IS_EQUAL(channel, 11U);
  IS_EQUAL(count, 5U);
  const Buffer cut(element(37, { 1, 11 }));
  IS_FALSE(Sta::parseChannelSwitch(cut.data.get(), 1U, 14U, channel, count));
  const Buffer fourteen(element(37, { 1, 14, 5 }));
  IS_TRUE(Sta::parseChannelSwitch(fourteen.data.get(), 1U, 14U, channel, count));
  const Buffer zero(element(37, { 1, 0, 5 }));
  IS_FALSE(Sta::parseChannelSwitch(zero.data.get(), 0U, 14U, channel, count));
  const Buffer beyond(element(37, { 1, 15, 5 }));
  IS_FALSE(Sta::parseChannelSwitch(beyond.data.get(), 1U, 15U, channel, count));
  END_IT
}

bool test_channel_switch_country() {
  IT("ignores a channel switch to a channel the country does not allow");
  uint8_t channel = 0;
  uint8_t count = 0;
  const Buffer thirteen(element(37, { 1, 13, 5 }));
  IS_FALSE(Sta::parseChannelSwitch(thirteen.data.get(), 1U, 11U, channel, count));
  IS_TRUE(Sta::parseChannelSwitch(thirteen.data.get(), 1U, 13U, channel, count));
  const Buffer one(element(37, { 1, 1, 5 }));
  IS_FALSE(Sta::parseChannelSwitch(one.data.get(), 2U, 13U, channel, count));
  IS_TRUE(Sta::parseChannelSwitch(one.data.get(), 1U, 13U, channel, count));
  END_IT
}

bool test_station_status() {
  IT("reports a status after three in a row, a wrong password at once");
  uint8_t status[3] = { 0, 0, 0 };
  Sta::setStatus(status, 4);
  IS_EQUAL(status[2], 1U);
  IS_EQUAL(status[1], 0U);
  Sta::setStatus(status, 4);
  Sta::setStatus(status, 4);
  IS_EQUAL(status[2], 1U);
  Sta::setStatus(status, 4);
  IS_EQUAL(status[2], 4U);
  Sta::setStatus(status, 2);
  IS_EQUAL(status[2], 1U);
  Sta::setStatus(status, 2);
  IS_EQUAL(status[2], 2U);
  Sta::setStatus(status, 1);
  IS_EQUAL(status[2], 1U);
  IS_EQUAL(status[0], 1U);
  Sta::setStatus(status, 2);
  IS_EQUAL(status[2], 2U);
  IS_EQUAL(status[1], 1U);
  Sta::setStatus(status, 3);
  Sta::setStatus(status, 3);
  Sta::setStatus(status, 3);
  IS_EQUAL(status[2], 1U);
  Sta::setStatus(status, 3);
  IS_EQUAL(status[2], 3U);
  END_IT
}

bool test_takes_sender() {
  IT("takes a frame from another transmitter only when any station may send it");
  const uint8_t bssid[6] = { 2, 0, 0, 0, 0, 1 };
  uint8_t wh[24] = {};
  const uint8_t apOnly[] = { 0x10, 0x30, 0xa0, 0xb0, 0xc0, 0x08, 0x88 };
  memcpy(wh + 10, bssid, 6);
  for(uint8_t kind : apOnly) {
    wh[0] = kind;
    IS_TRUE(Sta::takesSender(wh, bssid, false));
    IS_TRUE(Sta::takesSender(wh, bssid, true));
  }
  wh[15] = 2;
  for(uint8_t kind : apOnly) {
    wh[0] = kind;
    IS_FALSE(Sta::takesSender(wh, bssid, false));
    IS_FALSE(Sta::takesSender(wh, bssid, true));
  }
  for(uint8_t kind : { 0x50, 0x80 }) {
    wh[0] = kind;
    IS_FALSE(Sta::takesSender(wh, bssid, false));
    IS_TRUE(Sta::takesSender(wh, bssid, true));
  }
  wh[0] = 0xd0;
  IS_TRUE(Sta::takesSender(wh, bssid, false));
  END_IT
}

bool test_takes_data() {
  IT("takes data only once associated");
  for(int32_t state = 0; state < 8; ++state) {
    IS_EQUAL(Sta::takesData(state, 0xc001U), state == 5 || state == 7);
    IS_FALSE(Sta::takesData(state, 0U));
  }
  END_IT
}

bool test_assoc_vendor_limits() {
  IT("takes no vendor element too short for a type or of another maker, and needs no manufacturer callback");
  Input::BeaconContext preStandard{};
  preStandard.preStandardHt = true;
  Sta::AssocElements out{};
  const Bytes foreign = element(221, join({ { 0x00, 0x90, 0x4c, 0x35 }, filled(26, 0) }));
  const Buffer frame(assocResponse(join({ rates, foreign, espManufacturer({ 7, 8 }) })));
  IS_TRUE(parseAssoc(frame, preStandard, out));
  IS_TRUE(out.htcap == nullptr && out.htinfo == nullptr && out.wme == nullptr);
  // The type of the cut element would be the id of the next one.
  const Buffer cut(assocResponse(join({ element(221, { 0x00, 0x50, 0xf2 }), element(2, { 0 }) })));
  IS_TRUE(parseAssoc(cut, preStandard, out));
  IS_TRUE(out.wme == nullptr);
  END_IT
}

bool test_station_status_kept() {
  IT("goes back from a reported failure at another status, and keeps it at the same one");
  uint8_t status[3] = { 1, 5, 3 };                // connecting again after "no AP found"
  Sta::setStatus(status, 4);
  IS_EQUAL(status[2], 1U);
  IS_EQUAL(status[1], 1U);
  uint8_t same[3] = { 3, 3, 3 };
  Sta::setStatus(same, 3);
  IS_EQUAL(same[2], 3U);
  IS_EQUAL(same[1], 4U);
  uint8_t later[3] = { 2, 1, 1 };                 // a wrong password the second time in the run
  Sta::setStatus(later, 2);
  IS_EQUAL(later[2], 1U);
  END_IT
}

int main() {
  SUITE("WifiNet80211Sta");
  test_assoc_elements();
  test_assoc_bad_lengths();
  test_assoc_prestandard_ht();
  test_assoc_manufacturer_element();
  test_rates_fit();
  test_wme_params();
  test_find_challenge();
  test_channel_switch();
  test_channel_switch_country();
  test_station_status();
  test_takes_sender();
  test_takes_data();
  test_assoc_vendor_limits();
  test_station_status_kept();
  FINISH
}
