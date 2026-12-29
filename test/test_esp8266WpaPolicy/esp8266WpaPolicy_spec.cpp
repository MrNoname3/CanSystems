#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266WpaPmf.hpp"
#include "esp8266WpaPolicy.hpp"

namespace {

  namespace Crypto = Esp8266Wpa::Crypto;
  namespace Ie = Esp8266Wpa::Ie;
  namespace Policy = Esp8266Wpa::Policy;
  using Esp8266Wpa::Pmf;
  using Bytes = std::vector<uint8_t>;

  // An RSN element from its parts; akms and pairwise are suite types under 00-0F-AC.
  Bytes rsn(uint8_t group, const Bytes& pairwise, const Bytes& akms, uint16_t caps, bool withCaps = true) {
    Bytes b = { 48U, 0U, 1U, 0U, 0x00, 0x0f, 0xac, group, static_cast<uint8_t>(pairwise.size()), 0U };
    for(const uint8_t p : pairwise) { b.insert(b.end(), { 0x00, 0x0f, 0xac, p }); }
    b.push_back(static_cast<uint8_t>(akms.size()));
    b.push_back(0U);
    for(const uint8_t a : akms) { b.insert(b.end(), { 0x00, 0x0f, 0xac, a }); }
    if(withCaps) {
      b.push_back(static_cast<uint8_t>(caps & 0xffU));
      b.push_back(static_cast<uint8_t>(caps >> 8));
    }
    b[1] = static_cast<uint8_t>(b.size() - 2U);
    return b;
  }

  const Bytes rsnxH2e = { 244U, 1U, 0x20U };

  Policy::Decision decide(const Policy::Settings& s, const Bytes& r, const Bytes& x = Bytes(), bool privacy = true) {
    return Policy::decide(s, r.empty() ? nullptr : r.data(), r.size(), x.empty() ? nullptr : x.data(), x.size(), privacy);
  }

  constexpr uint16_t mfpc = Ie::capabilityMfpc;
  constexpr uint16_t mfpr = Ie::capabilityMfpr;

}  // namespace

// --- Elements ------------------------------------------------------------------------------

bool test_parse_rsn_fields() {
  IT("parses the suites, capabilities and PMKIDs of an RSN element");
  Bytes r = rsn(4U, { 4U, 2U }, { 2U, 8U }, mfpc);
  r.insert(r.end(), { 1U, 0U });
  r.insert(r.end(), 16U, 0xabU);
  r[1] = static_cast<uint8_t>(r.size() - 2U);
  Ie::Rsn out;
  IS_TRUE(Ie::parseRsn(r.data(), r.size(), out));
  IS_EQUAL(out.groupCipher, 4U);
  IS_EQUAL(out.pairwise, Ie::suiteBit(4U) | Ie::suiteBit(2U));
  IS_EQUAL(out.akms, Ie::suiteBit(2U) | Ie::suiteBit(8U));
  IS_EQUAL(out.capabilities, mfpc);
  IS_EQUAL(out.pmkidCount, 1U);
  IS_EQUAL(out.pmkids[0], 0xabU);
  END_IT
}

bool test_parse_rsn_rejects_overruns() {
  IT("refuses RSN elements whose counts or length run past the data");
  Bytes r = rsn(4U, { 4U }, { 2U }, 0U);
  Ie::Rsn out;
  IS_FALSE(Ie::parseRsn(r.data(), r.size() - 1U, out));   // element longer than the buffer
  Bytes count = r;
  count[8] = 9U;                                    // nine pairwise suites announced
  IS_FALSE(Ie::parseRsn(count.data(), count.size(), out));
  Bytes zero = r;
  zero[8] = 0U;
  IS_FALSE(Ie::parseRsn(zero.data(), zero.size(), out));
  Bytes version = r;
  version[2] = 2U;
  IS_FALSE(Ie::parseRsn(version.data(), version.size(), out));
  const Bytes tooShort = { 48U, 1U, 1U };
  IS_FALSE(Ie::parseRsn(tooShort.data(), tooShort.size(), out));
  END_IT
}

bool test_find_element_stops_at_malformed_list() {
  IT("finds an element, and gives up on a list that runs past its end");
  const Bytes list = { 0U, 2U, 'a', 'b', 48U, 1U, 7U, 221U, 9U, 1U };
  IS_TRUE(Ie::findElement(list.data(), list.size(), 48U) == list.data() + 4);
  IS_TRUE(Ie::findElement(list.data(), list.size(), 221U) == nullptr);
  END_IT
}

bool test_wmm_element_is_recognised() {
  IT("a WMM Information or Parameter element is found, other vendor elements and a cut list are not");
  const Bytes parameter = { 0U, 2U, 'a', 'b', 221U, 24U, 0x00, 0x50, 0xf2, 2U, 1U, 1U, 0x80, 0U, 0x03, 0xa4, 0U, 0U, 0x27, 0xa4,
                            0U, 0U, 0x42, 0x43, 0x5e, 0U, 0x62, 0x32, 0x2f, 0U };
  IS_TRUE(Ie::hasWmm(parameter.data(), parameter.size()));
  const Bytes wpa = { 221U, 7U, 0x00, 0x50, 0xf2, 1U, 1U, 0U, 0U };
  IS_FALSE(Ie::hasWmm(wpa.data(), wpa.size()));
  const Bytes otherSubtype = { 221U, 7U, 0x00, 0x50, 0xf2, 2U, 2U, 1U, 0U };   // a TSPEC, not WMM
  IS_FALSE(Ie::hasWmm(otherSubtype.data(), otherSubtype.size()));
  const Bytes otherVersion = { 221U, 7U, 0x00, 0x50, 0xf2, 2U, 0U, 2U, 0U };
  IS_FALSE(Ie::hasWmm(otherVersion.data(), otherVersion.size()));
  const Bytes cut(parameter.begin(), parameter.end() - 1);
  IS_FALSE(Ie::hasWmm(cut.data(), cut.size()));
  END_IT
}

bool test_wmm_info_element_is_built() {
  IT("the station's WMM Information element is the 9 octets WMM 2.2.1 gives, and is recognised");
  uint8_t buf[16] = { 0U };
  IS_EQUAL(Ie::buildWmmInfo(buf, 8U), 0U);
  const size_t length = Ie::buildWmmInfo(buf, sizeof(buf));
  const Bytes expected = { 221U, 7U, 0x00, 0x50, 0xf2, 2U, 0U, 1U, 0U };
  IS_TRUE(Bytes(buf, buf + length) == expected);
  IS_TRUE(Ie::hasWmm(buf, length));
  END_IT
}

bool test_wmm_parameter_element_is_built() {
  IT("the access point's WMM Parameter element carries the WMM defaults for BE, BK, VI and VO, and is recognised");
  uint8_t buf[32] = { 0U };
  IS_EQUAL(Ie::buildWmmParameter(buf, Ie::wmmParameterLength - 1U), 0U);
  const size_t length = Ie::buildWmmParameter(buf, sizeof(buf));
  const Bytes expected = { 221U, 24U, 0x00, 0x50, 0xf2, 2U, 1U, 1U, 0U, 0U, 0x03, 0xa4, 0x00, 0x00, 0x27, 0xa4, 0x00,
                           0x00, 0x42, 0x43, 0x5e, 0x00, 0x62, 0x32, 0x2f, 0x00 };
  IS_EQUAL(length, Ie::wmmParameterLength);
  IS_TRUE(Bytes(buf, buf + length) == expected);
  IS_TRUE(Ie::hasWmm(buf, length));
  END_IT
}

bool test_build_rsn_roundtrip() {
  IT("builds an RSN element that parses back to the selection, PMKID included");
  Ie::RsnSelection sel;
  sel.akm = Ie::akmSae;
  sel.capabilities = static_cast<uint16_t>(mfpc | mfpr);
  const Bytes pmkid(16U, 0x42U);
  sel.pmkid = pmkid.data();
  uint8_t buf[64];
  const size_t length = Ie::buildRsn(sel, buf, sizeof(buf));
  IS_EQUAL(length, 2U + 20U + 18U);
  Ie::Rsn out;
  IS_TRUE(Ie::parseRsn(buf, length, out));
  IS_EQUAL(out.akms, Ie::suiteBit(Ie::akmSae));
  IS_EQUAL(out.capabilities, static_cast<uint16_t>(mfpc | mfpr));
  IS_EQUAL(out.pmkidCount, 1U);
  IS_EQUAL(Ie::buildRsn(sel, buf, 20U), 0U);
  END_IT
}

bool test_parse_key_data() {
  IT("parses GTK, IGTK and Transition Disable KDEs up to the padding");
  Bytes kd = rsn(4U, { 4U }, { 8U }, mfpc);
  kd.insert(kd.end(), { 221U, 22U, 0x00, 0x0f, 0xac, 1U, 0x01U, 0U });
  kd.insert(kd.end(), 16U, 0x77U);
  kd.insert(kd.end(), { 221U, 28U, 0x00, 0x0f, 0xac, 9U, 4U, 0U, 1U, 0U, 0U, 0U, 0U, 0U });
  kd.insert(kd.end(), 16U, 0x99U);
  kd.insert(kd.end(), { 221U, 5U, 0x50, 0x6f, 0x9a, 0x20U, 0x01U });
  kd.insert(kd.end(), { 221U, 0U, 0U, 0U });
  Ie::KeyData out;
  IS_TRUE(Ie::parseKeyData(kd.data(), kd.size(), out));
  IS_EQUAL(out.rsnCount, 1U);
  IS_EQUAL(out.gtkLength, 18U);
  IS_EQUAL(out.gtk[2], 0x77U);
  IS_EQUAL(out.igtkLength, 24U);
  IS_TRUE(out.hasTransitionDisable);
  IS_EQUAL(out.transitionDisable, 1U);
  Bytes broken = kd;
  broken.resize(20U);
  broken[1] = 40U;
  IS_FALSE(Ie::parseKeyData(broken.data(), broken.size(), out));
  END_IT
}

// --- Policy --------------------------------------------------------------------------------

bool test_policy_prefers_sae_in_transition_mode() {
  IT("picks SAE with PMF on a WPA2/WPA3 transition AP, and H2E when the RSNXE offers it");
  Policy::Settings s;
  const Policy::Decision d = decide(s, rsn(4U, { 4U }, { 2U, 8U }, mfpc), rsnxH2e);
  IS_TRUE(d.verdict == Policy::Verdict::Rsn);
  IS_EQUAL(d.akm, Ie::akmSae);
  IS_TRUE(d.pmf);
  IS_TRUE(d.h2e);
  IS_EQUAL(d.ownCapabilities, mfpc);
  END_IT
}

bool test_policy_wpa2_only_ap() {
  IT("joins a WPA2-PSK CCMP AP without PMF in auto mode, and not in WPA3-only mode");
  Policy::Settings s;
  const Policy::Decision d = decide(s, rsn(4U, { 4U }, { 2U }, 0U));
  IS_TRUE(d.verdict == Policy::Verdict::Rsn);
  IS_EQUAL(d.akm, Ie::akmPsk);
  IS_FALSE(d.pmf);
  IS_EQUAL(d.ownCapabilities, 0U);
  s.mode = Policy::Mode::Wpa3Only;
  IS_TRUE(decide(s, rsn(4U, { 4U }, { 2U }, 0U)).verdict == Policy::Verdict::Reject);
  END_IT
}

bool test_policy_transition_disable() {
  IT("refuses WPA2 on a transition AP once the AP disabled transition mode");
  Policy::Settings s;
  s.transitionDisabled = true;
  IS_TRUE(decide(s, rsn(4U, { 4U }, { 2U }, mfpc)).verdict == Policy::Verdict::Reject);
  IS_EQUAL(decide(s, rsn(4U, { 4U }, { 2U, 8U }, mfpc)).akm, Ie::akmSae);
  END_IT
}

bool test_policy_rejects_weak_ciphers() {
  IT("refuses TKIP-only pairwise, WEP group and, unless allowed, a TKIP group key");
  Policy::Settings s;
  IS_TRUE(decide(s, rsn(2U, { 2U }, { 2U }, 0U)).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(s, rsn(1U, { 4U }, { 2U }, 0U)).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(s, rsn(2U, { 4U, 2U }, { 2U }, 0U)).verdict == Policy::Verdict::Reject);
  s.allowTkipGroup = true;
  const Policy::Decision d = decide(s, rsn(2U, { 4U, 2U }, { 2U }, mfpc));
  IS_TRUE(d.verdict == Policy::Verdict::Rsn);
  IS_EQUAL(d.groupCipher, 2U);
  IS_FALSE(d.pmf);
  END_IT
}

bool test_policy_sae_needs_pmf() {
  IT("does not use SAE with an AP that cannot do PMF, nor one that requires PMF without offering it");
  Policy::Settings s;
  const Policy::Decision d = decide(s, rsn(4U, { 4U }, { 2U, 8U }, 0U));
  IS_EQUAL(d.akm, Ie::akmPsk);
  IS_TRUE(decide(s, rsn(4U, { 4U }, { 8U }, 0U)).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(s, rsn(4U, { 4U }, { 2U }, mfpr)).verdict == Policy::Verdict::Reject);
  END_IT
}

bool test_policy_pmf_required_setting() {
  IT("with PMF required, refuses APs without it and sets MFPR in its own element");
  Policy::Settings s;
  s.pmf = Policy::Pmf::Required;
  IS_TRUE(decide(s, rsn(4U, { 4U }, { 2U }, 0U)).verdict == Policy::Verdict::Reject);
  const Policy::Decision d = decide(s, rsn(4U, { 4U }, { 2U }, mfpc));
  IS_TRUE(d.pmf);
  IS_EQUAL(d.ownCapabilities, static_cast<uint16_t>(mfpc | mfpr));
  END_IT
}

bool test_policy_open_and_legacy() {
  IT("joins an open network only without a password, and never WEP or WPA1");
  Policy::Settings s;
  IS_TRUE(decide(s, Bytes(), Bytes(), false).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(s, Bytes(), Bytes(), true).verdict == Policy::Verdict::Reject);
  s.havePassword = false;
  IS_TRUE(decide(s, Bytes(), Bytes(), false).verdict == Policy::Verdict::Open);
  IS_TRUE(decide(s, Bytes(), Bytes(), true).verdict == Policy::Verdict::Reject);
  END_IT
}

bool test_policy_psk_sha256() {
  IT("prefers PSK-SHA256 over PSK when the AP offers PMF");
  Policy::Settings s;
  IS_EQUAL(decide(s, rsn(4U, { 4U }, { 2U, 6U }, mfpc)).akm, Ie::akmPskSha256);
  END_IT
}

bool test_policy_raw_psk_skips_sae() {
  IT("does not choose SAE with a 64-digit PSK, which SAE cannot run from");
  Policy::Settings s;
  s.pskOnly = true;
  const Bytes transition = rsn(4U, { 4U }, { 2U, 6U, 8U }, mfpc);
  IS_EQUAL(decide(s, transition, rsnxH2e).akm, Ie::akmPskSha256);
  s.mode = Policy::Mode::Wpa3Only;
  IS_TRUE(decide(s, transition, rsnxH2e).verdict == Policy::Verdict::Reject);
  END_IT
}

// --- PMF -----------------------------------------------------------------------------------

namespace {

  const uint8_t staMac[6] = { 0x40, 0xf5, 0x20, 0x33, 0x76, 0x5d };
  const uint8_t apMac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
  const uint8_t tkKey[16] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f };

  std::vector<Bytes> actions;
  bool onChannel = true;
  int32_t disconnects = 0;
  uint16_t disconnectReason = 0U;
  bool onAction(void*, const uint8_t* body, size_t length) {
    if(!onChannel) { return false; }
    actions.emplace_back(body, body + length);
    return true;
  }
  void onDisconnect(void*, uint16_t reason) {
    disconnects++;
    disconnectReason = reason;
  }
  uint8_t nextRandom = 1U;
  void onRandom(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) { out[i] = nextRandom++; }
  }
  Pmf::Callbacks pmfCallbacks() {
    Pmf::Callbacks c;
    c.sendAction = onAction;
    c.disconnect = onDisconnect;
    c.random = onRandom;
    return c;
  }

  Bytes header(uint8_t subtype, const uint8_t* to) {
    Bytes f = { subtype, 0U, 0U, 0U };
    f.insert(f.end(), to, to + 6);
    f.insert(f.end(), apMac, apMac + 6);
    f.insert(f.end(), apMac, apMac + 6);
    f.insert(f.end(), { 0x10U, 0x00U });
    return f;
  }

  // A frame the AP protected with the TK.
  Bytes fromAp(Bytes plain, uint64_t pn) {
    plain.resize(plain.size() + 16U);
    const size_t length = Crypto::ccmpProtectManagement(tkKey, pn, 0U, plain.data(), plain.size() - 16U);
    plain.resize(length);
    return plain;
  }

  void freshPmf() {
    actions.clear();
    onChannel = true;
    disconnects = 0;
    disconnectReason = 0U;
  }

}  // namespace

bool test_pmf_drops_unprotected_deauth_and_queries() {
  IT("drops an unprotected deauthentication and starts an SA Query for reason 7");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  size_t length = deauth.size();
  IS_TRUE(pmf.receive(deauth.data(), length, 1000U) == Pmf::Rx::Drop);
  IS_TRUE(pmf.saQueryRunning());
  IS_EQUAL(actions.size(), 1U);
  IS_EQUAL(actions[0][0], 8U);
  IS_EQUAL(actions[0][1], 0U);
  END_IT
}

bool test_pmf_sa_query_answered_keeps_association() {
  IT("ends the SA Query without disconnecting when the AP answers with a protected response");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 6U, 0U });
  size_t length = deauth.size();
  (void)pmf.receive(deauth.data(), length, 0U);
  Bytes response = header(0xd0U, staMac);
  response.insert(response.end(), { 8U, 1U, actions[0][2], actions[0][3] });
  Bytes unprotected = response;
  length = unprotected.size();
  IS_TRUE(pmf.receive(unprotected.data(), length, 50U) == Pmf::Rx::Drop);   // unprotected: not trusted
  IS_TRUE(pmf.saQueryRunning());
  Bytes protectedResponse = fromAp(response, 1U);
  length = protectedResponse.size();
  IS_TRUE(pmf.receive(protectedResponse.data(), length, 60U) == Pmf::Rx::Consumed);
  IS_FALSE(pmf.saQueryRunning());
  pmf.poll(2000U);
  IS_EQUAL(disconnects, 0);
  END_IT
}

bool test_pmf_sa_query_timeout_disconnects() {
  IT("retries the SA Query every 201 ms and disconnects after 1000 ms without an answer");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xa0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  size_t length = deauth.size();
  (void)pmf.receive(deauth.data(), length, 0U);
  for(uint32_t t = 0U; t < 1000U; t += 10U) { pmf.poll(t); }
  IS_EQUAL(actions.size(), 5U);
  IS_EQUAL(disconnects, 0);
  pmf.poll(1000U);
  IS_EQUAL(disconnects, 1);
  IS_EQUAL(disconnectReason, 2U);
  END_IT
}

bool test_pmf_sa_query_waits_for_the_channel() {
  IT("gives the AP its full second to answer once the radio is back on its channel");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xa0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  size_t length = deauth.size();
  onChannel = false;
  (void)pmf.receive(deauth.data(), length, 0U);
  for(uint32_t t = 0U; t < 3000U; t += 100U) { pmf.poll(t); }
  IS_EQUAL(actions.size(), 0U);
  IS_EQUAL(disconnects, 0);
  IS_TRUE(pmf.saQueryRunning());
  onChannel = true;
  for(uint32_t t = 3000U; t < 3700U; t += 100U) { pmf.poll(t); }
  IS_TRUE(actions.size() >= 3U);
  IS_EQUAL(disconnects, 0);
  for(uint32_t t = 3700U; t < 4300U; t += 100U) { pmf.poll(t); }
  IS_EQUAL(disconnects, 1);
  END_IT
}

bool test_pmf_sa_query_rate_limited() {
  IT("starts no second SA Query within 10 s of the first");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  size_t length = deauth.size();
  (void)pmf.receive(deauth.data(), length, 0U);
  Bytes response = header(0xd0U, staMac);
  response.insert(response.end(), { 8U, 1U, actions[0][2], actions[0][3] });
  Bytes p = fromAp(response, 1U);
  length = p.size();
  (void)pmf.receive(p.data(), length, 10U);
  length = deauth.size();
  (void)pmf.receive(deauth.data(), length, 5000U);
  IS_FALSE(pmf.saQueryRunning());
  length = deauth.size();
  (void)pmf.receive(deauth.data(), length, 10001U);
  IS_TRUE(pmf.saQueryRunning());
  END_IT
}

bool test_pmf_answers_sa_query_request() {
  IT("answers a protected SA Query request with the same transaction ID");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes request = header(0xd0U, staMac);
  request.insert(request.end(), { 8U, 0U, 0xab, 0xcd });
  Bytes p = fromAp(request, 5U);
  size_t length = p.size();
  IS_TRUE(pmf.receive(p.data(), length, 0U) == Pmf::Rx::Consumed);
  IS_EQUAL(actions.size(), 1U);
  IS_TRUE(actions[0] == (Bytes{ 8U, 1U, 0xab, 0xcd }));
  END_IT
}

bool test_pmf_decrypts_protected_deauth_and_checks_replay() {
  IT("decrypts a protected deauthentication, and drops it when replayed");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 3U, 0U });
  const Bytes p = fromAp(deauth, 9U);
  Bytes first = p;
  size_t length = first.size();
  IS_TRUE(pmf.receive(first.data(), length, 0U) == Pmf::Rx::Decrypted);
  IS_EQUAL(length, deauth.size());
  IS_EQUAL(first[24], 3U);
  Bytes replay = p;
  length = replay.size();
  IS_TRUE(pmf.receive(replay.data(), length, 0U) == Pmf::Rx::Drop);
  END_IT
}

bool test_pmf_bip_broadcast_deauth() {
  IT("accepts a broadcast deauthentication only with a valid MME and a fresh IPN");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
  const uint8_t igtk[16] = { 0x4e, 0xa9, 0x54, 0x3e, 0x09, 0xcf, 0x2b, 0x1e, 0xca, 0x66, 0xff, 0xc5, 0x8b, 0xde, 0xcb, 0xcf };
  const uint8_t start[6] = { 3U, 0U, 0U, 0U, 0U, 0U };
  IS_TRUE(pmf.setIgtk(4U, start, igtk));
  Bytes plain = header(0xc0U, broadcast);
  plain.insert(plain.end(), { 2U, 0U });
  size_t length = plain.size();
  Bytes noMme = plain;
  IS_TRUE(pmf.receive(noMme.data(), length, 0U) == Pmf::Rx::Drop);
  // MME: ID, length, key ID 4, IPN 4, MIC over AAD || body || MME with a zero MIC.
  Bytes framed = plain;
  framed.insert(framed.end(), { 76U, 16U, 4U, 0U, 4U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U });
  uint8_t aad[20];
  aad[0] = framed[0];
  aad[1] = framed[1];
  memcpy(aad + 2, framed.data() + 4, 18U);
  const Crypto::Chunk chunks[2] = { { aad, sizeof(aad) }, { framed.data() + 24, framed.size() - 24U } };
  uint8_t mac[16];
  Crypto::aesCmac128(igtk, chunks, 2U, mac);
  memcpy(framed.data() + framed.size() - 8U, mac, 8U);
  Bytes good = framed;
  length = good.size();
  IS_TRUE(pmf.receive(good.data(), length, 0U) == Pmf::Rx::Pass);
  Bytes replayed = framed;
  length = replayed.size();
  IS_TRUE(pmf.receive(replayed.data(), length, 0U) == Pmf::Rx::Drop);
  END_IT
}

bool test_pmf_protect_roundtrip() {
  IT("protects an outgoing deauthentication so the AP's side can decrypt it");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = { 0xc0U, 0U, 0U, 0U };
  deauth.insert(deauth.end(), apMac, apMac + 6);
  deauth.insert(deauth.end(), staMac, staMac + 6);
  deauth.insert(deauth.end(), apMac, apMac + 6);
  deauth.insert(deauth.end(), { 0x20U, 0U, 3U, 0U });
  const size_t plainLength = deauth.size();
  deauth.resize(plainLength + Pmf::overhead);
  const size_t length = pmf.protect(deauth.data(), plainLength, deauth.size());
  IS_EQUAL(length, plainLength + 16U);
  uint64_t pn = 0U;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tkKey, deauth.data(), length, &pn), plainLength);
  IS_EQUAL(pn, 1U);
  IS_EQUAL(deauth[24], 3U);
  IS_TRUE(Pmf::isRobust(deauth.data(), plainLength));
  const Bytes publicAction = { 0xd0U, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4U, 0U };
  IS_FALSE(Pmf::isRobust(publicAction.data(), publicAction.size()));
  END_IT
}

bool test_pmf_protect_with_shared_pn() {
  IT("protects with the packet number it is given and refuses one that is not higher than the last");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, apMac);
  deauth.insert(deauth.end(), { 3U, 0U });
  const size_t plainLength = deauth.size();
  Bytes first = deauth;
  first.resize(plainLength + Pmf::overhead);
  const size_t length = pmf.protect(first.data(), plainLength, first.size(), 41U);
  IS_EQUAL(length, plainLength + Pmf::overhead);
  uint64_t pn = 0U;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tkKey, first.data(), length, &pn), plainLength);
  IS_EQUAL(pn, 41U);
  Bytes same = deauth;
  same.resize(plainLength + Pmf::overhead);
  IS_EQUAL(pmf.protect(same.data(), plainLength, same.size(), 41U), 0U);
  IS_EQUAL(pmf.protect(same.data(), plainLength, same.size(), 7U), 0U);
  IS_EQUAL(pmf.protect(same.data(), plainLength, same.size(), 42U), plainLength + Pmf::overhead);
  END_IT
}

bool test_pmf_rekey_keeps_igtk() {
  IT("takes a rekeyed TK with fresh packet numbers and keeps the IGTK");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  const uint8_t igtk[16] = { 0x4e, 0xa9, 0x54, 0x3e, 0x09, 0xcf, 0x2b, 0x1e, 0xca, 0x66, 0xff, 0xc5, 0x8b, 0xde, 0xcb, 0xcf };
  const uint8_t start[6] = { 3U, 0U, 0U, 0U, 0U, 0U };
  IS_TRUE(pmf.setIgtk(4U, start, igtk));
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 3U, 0U });
  Bytes old = fromAp(deauth, 50U);
  size_t length = old.size();
  IS_TRUE(pmf.receive(old.data(), length, 0U) == Pmf::Rx::Decrypted);

  const uint8_t newTk[16] = { 0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0xaf };
  pmf.rekeyPairwise(newTk);
  IS_TRUE(pmf.isActive());
  Bytes stale = fromAp(deauth, 60U);
  length = stale.size();
  IS_TRUE(pmf.receive(stale.data(), length, 0U) == Pmf::Rx::Drop);
  Bytes fresh = deauth;
  fresh.resize(fresh.size() + 16U);
  fresh.resize(Crypto::ccmpProtectManagement(newTk, 1U, 0U, fresh.data(), deauth.size()));
  length = fresh.size();
  IS_TRUE(pmf.receive(fresh.data(), length, 0U) == Pmf::Rx::Decrypted);

  const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
  Bytes framed = header(0xc0U, broadcast);
  framed.insert(framed.end(), { 2U, 0U, 76U, 16U, 4U, 0U, 4U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U });
  uint8_t aad[20];
  aad[0] = framed[0];
  aad[1] = framed[1];
  memcpy(aad + 2, framed.data() + 4, 18U);
  const Crypto::Chunk chunks[2] = { { aad, sizeof(aad) }, { framed.data() + 24, framed.size() - 24U } };
  uint8_t mac[16];
  Crypto::aesCmac128(igtk, chunks, 2U, mac);
  memcpy(framed.data() + framed.size() - 8U, mac, 8U);
  length = framed.size();
  IS_TRUE(pmf.receive(framed.data(), length, 0U) == Pmf::Rx::Pass);
  END_IT
}

bool test_pmf_inactive_passes_unprotected() {
  IT("passes an unprotected frame while protection is off");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  size_t length = deauth.size();
  IS_TRUE(pmf.receive(deauth.data(), length, 0U) == Pmf::Rx::Pass);
  END_IT
}

bool test_pmf_inactive_drops_protected() {
  IT("without a key drops a protected deauthentication or action, which an earlier association's key made");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  for(const uint8_t subtype : { uint8_t{ 0xc0U }, uint8_t{ 0xa0U }, uint8_t{ 0xd0U } }) {
    Bytes plain = header(subtype, staMac);
    plain.insert(plain.end(), { 2U, 0U, 0U, 0U });
    Bytes sealed = fromAp(plain, 5U);
    size_t length = sealed.size();
    IS_TRUE(pmf.receive(sealed.data(), length, 0U) == Pmf::Rx::Drop);
    IS_EQUAL(length, sealed.size());
    length = plain.size();
    IS_TRUE(pmf.receive(plain.data(), length, 0U) == Pmf::Rx::Pass);
  }
  END_IT
}

bool test_parse_rsn_cut_at_every_length() {
  IT("takes an RSN element that ends between two fields, with the standard's defaults, and none that ends within one");
  Bytes whole = rsn(4U, { 4U }, { 8U }, mfpc);
  whole.insert(whole.end(), { 1U, 0U });
  whole.insert(whole.end(), 16U, 0xabU);
  whole.insert(whole.end(), { 0x00, 0x0f, 0xac, 12U });
  const size_t full = whole.size() - 2U;
  for(size_t body = 0U; body <= full; body++) {
    Bytes cut(whole.begin(), whole.begin() + static_cast<Bytes::difference_type>(2U + body));
    cut[1] = static_cast<uint8_t>(body);
    Ie::Rsn out;
    const bool pmkidCut = (body >= 22U) && (body < 38U);
    const bool right = (body == 2U) || (body == 6U) || (body == 12U) || ((body >= 18U) && !pmkidCut);
    IS_EQUAL(Ie::parseRsn(cut.data(), cut.size(), out), right);
    if(!right) { continue; }
    IS_EQUAL(out.pairwise, Ie::suiteBit(4U));
    IS_EQUAL(out.akms, Ie::suiteBit((body >= 18U) ? 8U : 1U));
    IS_EQUAL(out.capabilities, (body >= 20U) ? mfpc : 0U);
    IS_EQUAL(out.pmkidCount, (body >= 38U) ? 1U : 0U);
    IS_EQUAL(out.groupMgmtCipher, (body == full) ? 12U : Ie::cipherBipCmac128);
  }
  Bytes other = whole;
  other[0] = 221U;
  Ie::Rsn out;
  IS_FALSE(Ie::parseRsn(other.data(), other.size(), out));
  Bytes foreign = whole;                             // a vendor's suites are none of ours
  foreign[5] = 0x50U;
  foreign[11] = 0x50U;
  foreign[17] = 0x50U;
  IS_TRUE(Ie::parseRsn(foreign.data(), foreign.size(), out));
  IS_EQUAL(out.groupCipher, Ie::cipherUnknown);
  IS_EQUAL(out.pairwise | out.akms, 0U);
  END_IT
}

bool test_rsnx_forms() {
  IT("reads hash-to-element only from a whole RSNXE with its bit set");
  const Bytes forms[] = { { 244U, 1U, 0x20U }, { 244U, 1U }, { 244U, 0U, 0x20U }, { 244U, 2U, 0x20U }, { 243U, 1U, 0x20U }, { 244U, 1U, 0xdfU } };
  // cppcheck-suppress useStlAlgorithm
  for(const Bytes& form : forms) { IS_EQUAL(Ie::rsnxHasH2e(form.data(), form.size()), &form == &forms[0]); }
  uint8_t out[3];
  IS_EQUAL(Ie::buildRsnxH2e(out, 2U), 0U);
  END_IT
}

bool test_wmm_needs_every_octet() {
  IT("recognises WMM by each octet of its header");
  const Bytes info = { 221U, 7U, 0x00, 0x50, 0xf2, 2U, 0U, 1U, 0U };
  IS_TRUE(Ie::hasWmm(info.data(), info.size()));
  // cppcheck-suppress useStlAlgorithm
  for(const size_t at : { 0U, 2U, 3U, 4U, 5U, 7U }) {
    Bytes other = info;
    other[at] ^= 0x04U;
    IS_FALSE(Ie::hasWmm(other.data(), other.size()));
  }
  const Bytes bare = { 221U, 6U, 0x00, 0x50, 0xf2, 2U, 0U, 1U };
  IS_FALSE(Ie::hasWmm(bare.data(), bare.size()));
  END_IT
}

bool test_key_data_forms() {
  IT("takes keys only from whole KDEs of the right OUI and type, and the first of two RSN elements");
  const auto kde = [](uint8_t oui, uint8_t type, size_t content) -> Bytes {
    Bytes b = { 221U, static_cast<uint8_t>(4U + content) };
    if(oui == 0U) {
      b.insert(b.end(), { 0x00, 0x0f, 0xac });
    } else {
      b.insert(b.end(), { 0x50, 0x6f, 0x9a });
    }
    b.push_back(type);
    b.insert(b.end(), content, 0x5aU);
    b.shrink_to_fit();
    return b;
  };
  struct Case {
    Bytes data;
    bool gtk = false;
    bool igtk = false;
    bool transition = false;
  };
  Bytes renamed = kde(0U, 1U, 18U);
  renamed[0] = 220U;
  const Case cases[] = {
    { kde(0U, 1U, 18U), true, false, false },
    { kde(0U, 1U, 2U), false, false, false },
    { kde(1U, 1U, 18U), false, false, false },
    { renamed, false, false, false },
    { kde(0U, 9U, 24U), false, true, false },
    { kde(0U, 9U, 8U), false, false, false },
    { kde(1U, 9U, 24U), false, false, false },
    { kde(0U, 3U, 24U), false, false, false },
    { kde(1U, 0x20U, 1U), false, false, true },
    { kde(1U, 0x20U, 0U), false, false, false },
    { kde(0U, 0x20U, 1U), false, false, false },
    { kde(1U, 0x21U, 1U), false, false, false },
    { { 221U, 3U, 0x00, 0x0f, 0xac }, false, false, false },
  };
  for(const Case& c : cases) {
    Ie::KeyData out;
    IS_TRUE(Ie::parseKeyData(c.data.data(), c.data.size(), out));
    IS_EQUAL(out.gtk != nullptr, c.gtk);
    IS_EQUAL(out.igtk != nullptr, c.igtk);
    IS_EQUAL(out.hasTransitionDisable, c.transition);
  }
  const Bytes gtk = kde(0U, 1U, 18U);
  Bytes list = { 48U, 1U, 1U, 48U, 1U, 2U, 7U, 0U };   // an empty element is not the padding
  list.insert(list.end(), gtk.begin(), gtk.end());
  Ie::KeyData out;
  IS_TRUE(Ie::parseKeyData(list.data(), list.size(), out));
  IS_EQUAL(out.rsnCount, 2U);
  IS_TRUE(out.rsn == list.data());
  IS_TRUE(out.gtk != nullptr);
  Bytes padded = { 221U, 0U };                          // but this one is, and nothing follows it
  padded.insert(padded.end(), gtk.begin(), gtk.end());
  IS_TRUE(Ie::parseKeyData(padded.data(), padded.size(), out));
  IS_TRUE(out.gtk == nullptr);
  for(size_t length = 2U; length < gtk.size(); length++) { IS_FALSE(Ie::parseKeyData(gtk.data(), length, out)); }
  END_IT
}

bool test_policy_refusals() {
  IT("refuses each network its settings or the network's own contradictions rule out");
  Policy::Settings s;
  s.havePassword = true;
  const Bytes wpa2 = rsn(4U, { 4U }, { 2U }, 0U);
  IS_TRUE(decide(s, wpa2).verdict == Policy::Verdict::Rsn);
  IS_TRUE(decide(s, rsn(4U, { 2U }, { 2U }, 0U)).verdict == Policy::Verdict::Reject);          // TKIP pairwise
  IS_TRUE(decide(s, rsn(4U, { 4U }, { 2U }, mfpr)).verdict == Policy::Verdict::Reject);        // requires what it cannot do
  Bytes otherBip = rsn(4U, { 4U }, { 2U }, mfpc | mfpr);
  IS_TRUE(decide(s, otherBip).pmf);
  otherBip.insert(otherBip.end(), { 0U, 0U, 0x00, 0x0f, 0xac, 11U });                          // BIP-GMAC-128
  otherBip[1] = static_cast<uint8_t>(otherBip.size() - 2U);
  IS_TRUE(decide(s, otherBip).verdict == Policy::Verdict::Reject);
  otherBip[20] = static_cast<uint8_t>(mfpc);                                                    // not required: without PMF
  IS_TRUE(decide(s, otherBip).verdict == Policy::Verdict::Rsn);
  IS_FALSE(decide(s, otherBip).pmf);
  Policy::Settings required = s;
  required.pmf = Policy::Pmf::Required;
  IS_TRUE(decide(required, otherBip).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(required, wpa2).verdict == Policy::Verdict::Reject);
  required.allowTkipGroup = true;
  s.allowTkipGroup = true;
  IS_TRUE(decide(s, rsn(2U, { 4U }, { 2U }, mfpc)).verdict == Policy::Verdict::Rsn);
  IS_TRUE(decide(required, rsn(2U, { 4U }, { 2U }, mfpc)).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(s, rsn(2U, { 4U }, { 2U }, mfpc | mfpr)).verdict == Policy::Verdict::Reject);
  Policy::Settings open;
  open.havePassword = false;
  IS_TRUE(decide(open, wpa2).verdict == Policy::Verdict::Reject);
  IS_TRUE(decide(open, Bytes(), Bytes(), false).verdict == Policy::Verdict::Open);
  Policy::Settings strict = open;
  strict.mode = Policy::Mode::Wpa3Only;
  IS_TRUE(decide(strict, Bytes(), Bytes(), false).verdict == Policy::Verdict::Reject);
  strict = open;
  strict.pmf = Policy::Pmf::Required;
  IS_TRUE(decide(strict, Bytes(), Bytes(), false).verdict == Policy::Verdict::Reject);
  END_IT
}

bool test_policy_akm_needs_its_conditions() {
  IT("uses PSK-SHA256 only when offered and with PMF, and hash-to-element only with SAE");
  Policy::Settings s;
  s.havePassword = true;
  IS_EQUAL(decide(s, rsn(4U, { 4U }, { 2U, 6U }, 0U)).akm, Ie::akmPsk);
  const Policy::Decision psk = decide(s, rsn(4U, { 4U }, { 2U }, mfpc), rsnxH2e);
  IS_EQUAL(psk.akm, Ie::akmPsk);
  IS_FALSE(psk.h2e);
  END_IT
}

bool test_pmf_robust_frames() {
  IT("counts deauthentication, disassociation and action frames as robust, but for the categories sent before any key");
  for(uint32_t subtype = 0U; subtype < 16U; subtype++) {
    Bytes f = header(static_cast<uint8_t>(subtype << 4), staMac);
    const bool action = subtype == 13U;
    const bool leaving = (subtype == 10U) || (subtype == 12U);
    IS_EQUAL(Pmf::isRobust(f.data(), f.size()), leaving);   // an action frame needs its category
    IS_FALSE(Pmf::isRobust(f.data(), f.size() - 1U));
    f.push_back(8U);
    IS_EQUAL(Pmf::isRobust(f.data(), f.size()), leaving || action);
    f.back() = 4U;
    f[1] = 0x40U;                                    // protected: the category cannot be read
    IS_EQUAL(Pmf::isRobust(f.data(), f.size()), leaving || action);
  }
  Bytes f = header(0xd0U, staMac);
  f.push_back(0U);
  for(uint32_t category = 0U; category < 256U; category++) {
    f.back() = static_cast<uint8_t>(category);
    const bool open = (category == 4U) || (category == 7U) || (category == 11U) || (category == 15U) || ((category >= 20U) && (category <= 22U)) || (category == 127U);
    IS_EQUAL(Pmf::isRobust(f.data(), f.size()), !open);
  }
  END_IT
}

bool test_pmf_peer_frames() {
  IT("tells an ESP-NOW peer's protected action frame by its key id");
  Bytes f = header(0xd0U, staMac);
  f[1] = 0x40U;
  f.insert(f.end(), { 1U, 0U, 0U, 0xe0U, 0U, 0U, 0U, 0U });
  f.resize(f.size() + 8U);
  IS_TRUE(Pmf::isPeerProtected(f.data(), f.size()));
  IS_FALSE(Pmf::isPeerProtected(f.data(), f.size() - 1U));
  for(const uint8_t flags : { 0x20U, 0x60U, 0xa0U, 0xc0U }) {   // a link's key, two group keys, no ExtIV
    f[27] = flags;
    IS_FALSE(Pmf::isPeerProtected(f.data(), f.size()));
  }
  f[27] = 0xe0U;
  f[1] = 0U;
  IS_FALSE(Pmf::isPeerProtected(f.data(), f.size()));
  f[1] = 0x40U;
  f[0] = 0xc0U;
  IS_FALSE(Pmf::isPeerProtected(f.data(), f.size()));
  END_IT
}

bool test_pmf_leaves_foreign_frames() {
  IT("neither judges nor counts a frame of another type or sender, or one too short for a header, and drops one for another receiver");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  for(uint8_t i = 0U; i < 4U; i++) {
    Bytes f = deauth;
    if(i == 0U) { f[0] = 0x08U; }                    // data
    if(i == 1U) { f[15] ^= 0x01U; }                  // another transmitter
    if(i == 2U) { f[9] ^= 0x02U; }                   // another receiver
    if(i == 3U) { f = header(0x80U, staMac); }       // a beacon
    size_t length = f.size();
    IS_TRUE(pmf.receive(f.data(), length, 0U) == ((i == 2U) ? Pmf::Rx::Drop : Pmf::Rx::Pass));
  }
  for(size_t length = 0U; length < 24U; length++) {
    Bytes cut(deauth.begin(), deauth.begin() + static_cast<Bytes::difference_type>(length));
    size_t left = length;
    IS_TRUE(pmf.receive(cut.data(), left, 0U) == Pmf::Rx::Pass);
  }
  IS_TRUE(actions.empty());
  END_IT
}

bool test_pmf_which_unprotected_frames_ask() {
  IT("asks the AP only after an unprotected deauthentication or disassociation of reason 6 or 7, dropping all others");
  for(uint8_t i = 0U; i < 7U; i++) {
    freshPmf();
    Pmf pmf(pmfCallbacks());
    pmf.begin(staMac, apMac, tkKey);
    Bytes f = header((i == 1U) ? 0xa0U : ((i == 2U) ? 0xd0U : 0xc0U), staMac);
    f.insert(f.end(), { static_cast<uint8_t>((i == 1U) ? 6U : 7U), 0U });
    if(i == 2U) { f[24] = 3U; }                      // block ack
    if(i == 3U) { f[24] = 1U; }
    if(i == 4U) { f[25] = 1U; }
    if(i == 5U) { f.pop_back(); }
    if(i == 6U) { f.resize(24U); }
    f.shrink_to_fit();
    size_t length = f.size();
    IS_TRUE(pmf.receive(f.data(), length, 0U) == Pmf::Rx::Drop);
    IS_EQUAL(actions.size(), (i < 2U) ? 1U : 0U);
  }
  END_IT
}

bool test_pmf_group_frames() {
  IT("takes a group frame only whole, unencrypted and under an IGTK it holds");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  const uint8_t igtk[16] = { 0x4e, 0xa9, 0x54, 0x3e, 0x09, 0xcf, 0x2b, 0x1e, 0xca, 0x66, 0xff, 0xc5, 0x8b, 0xde, 0xcb, 0xcf };
  const uint8_t zeroKey[16] = { 0U };
  const uint8_t start[6] = { 3U, 0U, 0U, 0U, 0U, 0U };
  for(const uint16_t keyId : { uint16_t{ 0U }, uint16_t{ 3U }, uint16_t{ 6U }, uint16_t{ 260U } }) { IS_FALSE(pmf.setIgtk(keyId, start, igtk)); }
  const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
  const auto signedFrame = [&broadcast](const uint8_t* key, uint16_t keyId, uint64_t ipn, uint8_t fc1) -> Bytes {
    Bytes f = header(0xc0U, broadcast);
    f[1] = fc1;
    f.insert(f.end(), { 2U, 0U });
    const size_t length = f.size();
    f.resize(length + Crypto::mmeLength);
    (void)Crypto::bipProtect(key, keyId, ipn, f.data(), length);
    return f;
  };
  const auto receive = [&pmf](Bytes f) -> Pmf::Rx {
    f.shrink_to_fit();
    size_t length = f.size();
    return pmf.receive(f.data(), length, 0U);
  };
  IS_TRUE(receive(signedFrame(zeroKey, 4U, 9U, 0U)) == Pmf::Rx::Drop);   // no IGTK yet, only zeros
  IS_TRUE(receive(signedFrame(zeroKey, 5U, 9U, 0U)) == Pmf::Rx::Drop);
  IS_TRUE(pmf.setIgtk(5U, start, igtk));
  IS_TRUE(receive(signedFrame(zeroKey, 4U, 9U, 0U)) == Pmf::Rx::Drop);
  // cppcheck-suppress useStlAlgorithm
  for(const uint16_t keyId : { uint16_t{ 0U }, uint16_t{ 3U }, uint16_t{ 6U }, uint16_t{ 261U } }) {
    IS_TRUE(receive(signedFrame(igtk, keyId, 9U, 0U)) == Pmf::Rx::Drop);
  }
  IS_TRUE(receive(signedFrame(igtk, 5U, 9U, 0x40U)) == Pmf::Rx::Drop);
  const Bytes good = signedFrame(igtk, 5U, 9U, 0U);
  for(size_t length = 24U; length < good.size(); length++) { IS_TRUE(receive(Bytes(good.begin(), good.begin() + static_cast<Bytes::difference_type>(length))) == Pmf::Rx::Drop); }
  IS_TRUE(receive(good) == Pmf::Rx::Pass);
  END_IT
}

bool test_pmf_action_frames() {
  IT("hands on every protected action frame but whole SA Queries, and ends its own only on the ID it sent");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  pmf.begin(staMac, apMac, tkKey);
  Bytes deauth = header(0xc0U, staMac);
  deauth.insert(deauth.end(), { 7U, 0U });
  size_t length = deauth.size();
  IS_TRUE(pmf.receive(deauth.data(), length, 0U) == Pmf::Rx::Drop);
  IS_EQUAL(actions.size(), 1U);
  const Bytes id(actions[0].begin() + 2, actions[0].end());
  uint64_t pn = 0U;                                  // the first packet number may be zero
  const auto receive = [&pmf, &pn](const Bytes& content) -> Pmf::Rx {
    Bytes f = header(0xd0U, staMac);
    f.insert(f.end(), content.begin(), content.end());
    f = fromAp(f, pn++);
    size_t left = f.size();
    return pmf.receive(f.data(), left, 0U);
  };
  IS_TRUE(receive({ 3U, 1U, id[0], id[1] }) == Pmf::Rx::Decrypted);   // block ack
  IS_TRUE(receive({ 8U, 1U, id[0] }) == Pmf::Rx::Decrypted);
  IS_TRUE(receive({ 8U, 2U, id[0], id[1] }) == Pmf::Rx::Decrypted);
  IS_TRUE(receive({ 8U, 1U, id[0], static_cast<uint8_t>(id[1] ^ 1U) }) == Pmf::Rx::Consumed);
  Bytes other = header(0xc0U, staMac);               // not an action frame, though it reads like one
  other.insert(other.end(), { 8U, 1U, id[0], id[1] });
  other = fromAp(other, pn++);
  length = other.size();
  IS_TRUE(pmf.receive(other.data(), length, 0U) == Pmf::Rx::Decrypted);
  pmf.poll(300U);
  IS_EQUAL(actions.size(), 2U);                      // still asking
  IS_TRUE(receive({ 8U, 1U, id[0], id[1] }) == Pmf::Rx::Consumed);
  pmf.poll(5000U);
  IS_EQUAL(actions.size(), 2U);
  IS_EQUAL(disconnects, 0);
  END_IT
}

bool test_pmf_protect_refusals() {
  IT("protects nothing without a key, below a header, for a group or without room, and uses no packet number for it");
  freshPmf();
  Pmf pmf(pmfCallbacks());
  Bytes deauth = header(0xc0U, apMac);
  deauth.insert(deauth.end(), { 3U, 0U });
  const size_t length = deauth.size();
  deauth.resize(length + Pmf::overhead);
  IS_EQUAL(pmf.protect(deauth.data(), length, deauth.size()), 0U);
  IS_EQUAL(pmf.protect(deauth.data(), length, deauth.size(), 5U), 0U);
  pmf.begin(staMac, apMac, tkKey);
  Bytes group = deauth;
  group[4] = 0xffU;
  IS_EQUAL(pmf.protect(deauth.data(), 23U, deauth.size()), 0U);
  IS_EQUAL(pmf.protect(deauth.data(), 23U, deauth.size(), 5U), 0U);
  IS_EQUAL(pmf.protect(deauth.data(), length, deauth.size() - 1U), 0U);
  IS_EQUAL(pmf.protect(deauth.data(), length, deauth.size() - 1U, 5U), 0U);
  IS_EQUAL(pmf.protect(group.data(), length, group.size()), 0U);
  IS_EQUAL(pmf.protect(group.data(), length, group.size(), 5U), 0U);
  IS_EQUAL(pmf.protect(deauth.data(), length, deauth.size()), deauth.size());
  uint64_t pn = 0U;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tkKey, deauth.data(), deauth.size(), &pn), length);
  IS_EQUAL(pn, 1U);
  END_IT
}

bool test_pmf_without_callbacks() {
  IT("does without its callbacks: it drops, asks nobody and leaves without a word");
  freshPmf();
  for(const bool withRandom : { false, true }) {
    Pmf::Callbacks c;
    if(withRandom) { c.random = onRandom; }
    Pmf pmf(c);
    pmf.begin(staMac, apMac, tkKey);
    Bytes f = header(0xc0U, staMac);
    f.insert(f.end(), { 7U, 0U });
    size_t length = f.size();
    IS_TRUE(pmf.receive(f.data(), length, 0U) == Pmf::Rx::Drop);
    f = header(0xd0U, staMac);
    f.insert(f.end(), { 8U, 0U, 1U, 2U });
    f = fromAp(f, 1U);
    length = f.size();
    IS_TRUE(pmf.receive(f.data(), length, 0U) == Pmf::Rx::Consumed);
    pmf.poll(5000U);
  }
  IS_TRUE(actions.empty());
  END_IT
}

int main() {
  SUITE("WifiPolicy");
  test_parse_rsn_fields();
  test_parse_rsn_rejects_overruns();
  test_find_element_stops_at_malformed_list();
  test_wmm_element_is_recognised();
  test_wmm_info_element_is_built();
  test_wmm_parameter_element_is_built();
  test_build_rsn_roundtrip();
  test_parse_key_data();
  test_policy_prefers_sae_in_transition_mode();
  test_policy_wpa2_only_ap();
  test_policy_transition_disable();
  test_policy_rejects_weak_ciphers();
  test_policy_sae_needs_pmf();
  test_policy_pmf_required_setting();
  test_policy_open_and_legacy();
  test_policy_psk_sha256();
  test_policy_raw_psk_skips_sae();
  test_pmf_drops_unprotected_deauth_and_queries();
  test_pmf_sa_query_answered_keeps_association();
  test_pmf_sa_query_timeout_disconnects();
  test_pmf_sa_query_waits_for_the_channel();
  test_pmf_sa_query_rate_limited();
  test_pmf_answers_sa_query_request();
  test_pmf_decrypts_protected_deauth_and_checks_replay();
  test_pmf_bip_broadcast_deauth();
  test_pmf_protect_roundtrip();
  test_pmf_protect_with_shared_pn();
  test_pmf_rekey_keeps_igtk();
  test_pmf_inactive_passes_unprotected();
  test_pmf_inactive_drops_protected();
  test_parse_rsn_cut_at_every_length();
  test_rsnx_forms();
  test_wmm_needs_every_octet();
  test_key_data_forms();
  test_policy_refusals();
  test_policy_akm_needs_its_conditions();
  test_pmf_robust_frames();
  test_pmf_peer_frames();
  test_pmf_leaves_foreign_frames();
  test_pmf_which_unprotected_frames_ask();
  test_pmf_group_frames();
  test_pmf_action_frames();
  test_pmf_protect_refusals();
  test_pmf_without_callbacks();
  FINISH
}
