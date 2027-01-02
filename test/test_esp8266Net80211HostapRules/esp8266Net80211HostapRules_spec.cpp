#include <vector>

#include "BDDTest.h"
#include "esp8266Net80211HostapRules.hpp"

namespace {

  namespace Hostap = Esp8266Net80211::HostapRules;
  using Bytes = std::vector<uint8_t>;

  Bytes element(uint8_t id, const Bytes& body) {
    Bytes b = { id, static_cast<uint8_t>(body.size()) };
    b.insert(b.end(), body.begin(), body.end());
    return b;
  }

  Bytes join(const std::vector<Bytes>& parts) {
    Bytes b;
    for(const Bytes& part : parts) { b.insert(b.end(), part.begin(), part.end()); }
    return b;
  }

  Bytes filled(size_t size, uint8_t value) { return Bytes(size, value); }

  void countVendor(const uint8_t* /*element*/, void* context) { (*static_cast<int32_t*>(context))++; }

  const Bytes ssid = element(0, { 'w', 's' });
  const Bytes rates = element(1, { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 });
  const Bytes xrates = element(50, { 0x30, 0x48, 0x60, 0x6c });

} // namespace

bool test_parse_association() {
  IT("collects an association request's elements and drops one whose element runs past the frame");
  const Bytes rsn = element(48, filled(20, 1));
  const Bytes wpa = element(221, { 0x00, 0x50, 0xf2, 0x01, 1, 0 });
  const Bytes esp = element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0, 0, 0 });
  const Bytes body = join({ ssid, rates, xrates, element(45, filled(26, 0)), rsn, esp });
  Hostap::Elements found;
  int32_t vendors = 0;
  IS_TRUE(Hostap::parseAssociation(body.data(), body.size(), found, countVendor, &vendors));
  IS_TRUE(found.ssid == body.data());
  IS_TRUE(found.rates == body.data() + ssid.size());
  IS_TRUE(found.xrates != nullptr && found.xrates[0] == 50U);
  IS_TRUE(found.htcap != nullptr && found.security != nullptr && found.security[0] == 48U);
  IS_EQUAL(vendors, 1);
  const Bytes withWpa = join({ ssid, rates, wpa });
  Hostap::Elements wpaFound;
  IS_TRUE(Hostap::parseAssociation(withWpa.data(), withWpa.size(), wpaFound, nullptr, nullptr));
  IS_TRUE(wpaFound.security != nullptr && wpaFound.security[0] == 221U);
  Bytes cut = join({ ssid, rates });
  cut.push_back(48U);
  cut.push_back(10U);
  Hostap::Elements cutFound;
  IS_FALSE(Hostap::parseAssociation(cut.data(), cut.size(), cutFound, nullptr, nullptr));
  END_IT
}

bool test_vendor_visitor() {
  IT("hands the visitor only an Espressif element long enough for its header");
  const Bytes body = join({ element(221, { 0x18, 0xfe, 0x34, 0xdd }), element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0, 0 }),
                            element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0, 0, 0 }) });
  Hostap::Elements found;
  int32_t vendors = 0;
  IS_TRUE(Hostap::parseAssociation(body.data(), body.size(), found, countVendor, &vendors));
  IS_EQUAL(vendors, 1);
  vendors = 0;
  IS_TRUE(Hostap::parseProbe(body.data(), body.size(), found, countVendor, &vendors));
  IS_EQUAL(vendors, 1);
  END_IT
}

bool test_wmm_element() {
  IT("takes a station's WMM element of version 1, Information or Parameter, and no other");
  const Bytes info = element(221, { 0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00 });
  const Bytes body = join({ ssid, rates, info });
  Hostap::Elements found;
  IS_TRUE(Hostap::parseAssociation(body.data(), body.size(), found, nullptr, nullptr));
  IS_TRUE(found.wmm == body.data() + ssid.size() + rates.size());
  // cppcheck-suppress useStlAlgorithm ; each element is its own assertion
  for(const Bytes& other : { element(221, { 0x00, 0x50, 0xf2, 0x02, 0x02, 0x01, 0x00 }), element(221, { 0x00, 0x50, 0xf2, 0x02, 0x00, 0x02, 0x00 }),
                             element(221, { 0x00, 0x50, 0xf2, 0x02, 0x00, 0x01 }) }) {
    const Bytes otherBody = join({ ssid, rates, other });
    Hostap::Elements otherFound;
    IS_TRUE(Hostap::parseAssociation(otherBody.data(), otherBody.size(), otherFound, nullptr, nullptr));
    IS_TRUE(otherFound.wmm == nullptr);
  }
  END_IT
}

bool test_parse_probe() {
  IT("collects a probe request's elements, the mesh element among them");
  const Bytes mesh = element(221, { 0x18, 0xfe, 0x34, 0x01, 0 });
  const Bytes body = join({ ssid, rates, xrates, mesh });
  Hostap::Elements found;
  IS_TRUE(Hostap::parseProbe(body.data(), body.size(), found, nullptr, nullptr));
  IS_TRUE(found.ssid != nullptr && found.rates != nullptr && found.xrates != nullptr);
  IS_TRUE(found.mesh != nullptr && found.mesh[5] == 0x01U);
  IS_TRUE(found.security == nullptr && found.htcap == nullptr);
  END_IT
}

bool test_kept_element() {
  IT("keeps a station's security element in its node only when the node's 32 bytes hold it");
  const Bytes fits = element(48, filled(Hostap::nodeElementSize - 2U, 1));
  IS_EQUAL(Hostap::keptElementLength(fits.data()), Hostap::nodeElementSize);
  const Bytes withPmkid = element(48, filled(42U, 1));
  IS_EQUAL(Hostap::keptElementLength(withPmkid.data()), 0U);
  IS_EQUAL(Hostap::keptElementLength(nullptr), 0U);
  END_IT
}

bool test_association_acceptable() {
  IT("takes an association request only with a short SSID, 15 rates and a whole HT element");
  Hostap::Elements found;
  found.ssid = ssid.data();
  found.rates = rates.data();
  found.xrates = xrates.data();
  IS_TRUE(Hostap::associationAcceptable(found));
  const Bytes manyRates = element(50, filled(8, 0x6c));
  found.xrates = manyRates.data();
  IS_FALSE(Hostap::associationAcceptable(found));
  found.xrates = nullptr;
  const Bytes longSsid = element(0, filled(33, 'x'));
  found.ssid = longSsid.data();
  IS_FALSE(Hostap::associationAcceptable(found));
  found.ssid = nullptr;
  IS_FALSE(Hostap::associationAcceptable(found));
  found.ssid = ssid.data();
  const Bytes shortHt = element(45, filled(25, 0));
  found.htcap = shortHt.data();
  IS_FALSE(Hostap::associationAcceptable(found));
  found.htcap = nullptr;
  const Bytes withPmkid = element(48, filled(42U, 1));   // the authenticator reads it from the frame
  found.security = withPmkid.data();
  IS_TRUE(Hostap::associationAcceptable(found));
  found.security = nullptr;
  found.rates = nullptr;
  IS_FALSE(Hostap::associationAcceptable(found));
  END_IT
}

bool test_probe_acceptable() {
  IT("answers a probe request only with rates and an SSID element");
  Hostap::Elements found;
  found.ssid = ssid.data();
  found.rates = rates.data();
  IS_TRUE(Hostap::probeAcceptable(found));
  found.ssid = nullptr;
  IS_FALSE(Hostap::probeAcceptable(found));
  found.ssid = ssid.data();
  found.rates = nullptr;
  IS_FALSE(Hostap::probeAcceptable(found));
  END_IT
}

bool test_sequence() {
  IT("takes a retry for a repeat only with the last sequence control");
  IS_TRUE(Hostap::repeats(true, 0x100U, 0x100U));
  IS_FALSE(Hostap::repeats(true, 0x110U, 0x100U));
  IS_FALSE(Hostap::repeats(false, 0x100U, 0x100U));
  IS_FALSE(Hostap::repeats(true, 0x000U, 0xfff0U));
  IS_FALSE(Hostap::repeats(true, 0x0f0U, 0x100U));
  END_IT
}

bool test_place_to_free() {
  IT("frees the place of the unassociated station silent for the longest");
  const Hostap::Place places[] = { { 0xc001U, 900U }, { 0U, 20U }, { 0U, 300U }, { 0xc002U, 0U }, { 0U, 300U } };
  IS_EQUAL(Hostap::placeToFree(places, 5U), 2U);
  IS_EQUAL(Hostap::placeToFree(places, 2U), 1U);
  IS_EQUAL(Hostap::placeToFree(places, 1U), 1U);   // associated ones stay
  IS_EQUAL(Hostap::placeToFree(places, 0U), 0U);
  END_IT
}

bool test_vendor_limits() {
  IT("needs no visitor, hands it no other maker's element and takes none too short for a type");
  const Bytes esp = element(221, { 0x18, 0xfe, 0x34, 0xdd, 0, 0, 0, 0 });
  const Bytes other = element(221, { 0x00, 0x11, 0x22, 0x33, 0, 0, 0, 0 });
  // The type of the cut one would be the id of the next.
  const Bytes body = join({ ssid, esp, other, element(221, { 0x00, 0x50, 0xf2 }), element(1, { 0x82 }) });
  Hostap::Elements found;
  IS_TRUE(Hostap::parseAssociation(body.data(), body.size(), found, nullptr, nullptr));
  IS_TRUE(found.security == nullptr && found.wmm == nullptr);
  int32_t vendors = 0;
  IS_TRUE(Hostap::parseAssociation(body.data(), body.size(), found, countVendor, &vendors));
  IS_EQUAL(vendors, 1);
  END_IT
}

bool test_acceptable_limits() {
  IT("takes a whole HT element, and no more than 15 rates or an SSID of 32 bytes");
  Hostap::Elements found;
  found.ssid = ssid.data();
  found.rates = rates.data();
  const Bytes wholeHt = element(45, filled(26, 0));
  found.htcap = wholeHt.data();
  IS_TRUE(Hostap::associationAcceptable(found));
  found.htcap = nullptr;
  const Bytes sixteen = element(1, filled(16, 2));
  found.rates = sixteen.data();
  IS_FALSE(Hostap::associationAcceptable(found));
  IS_FALSE(Hostap::probeAcceptable(found));
  found.xrates = xrates.data();
  IS_FALSE(Hostap::probeAcceptable(found));
  found.xrates = nullptr;
  found.rates = rates.data();
  const Bytes longSsid = element(0, filled(33, 'x'));
  found.ssid = longSsid.data();
  IS_FALSE(Hostap::probeAcceptable(found));
  const Bytes fullSsid = element(0, filled(32, 'x'));
  found.ssid = fullSsid.data();
  IS_TRUE(Hostap::probeAcceptable(found));
  END_IT
}

int main() {
  test_parse_association();
  test_vendor_visitor();
  test_wmm_element();
  test_parse_probe();
  test_association_acceptable();
  test_kept_element();
  test_probe_acceptable();
  test_sequence();
  test_place_to_free();
  test_vendor_limits();
  test_acceptable_limits();
  FINISH
}
