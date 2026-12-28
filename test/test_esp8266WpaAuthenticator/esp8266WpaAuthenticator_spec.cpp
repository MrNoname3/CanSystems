#include <cstring>
#include <deque>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaAuthenticator.hpp"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaEapol.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266WpaSupplicant.hpp"

// The station side is the library's own Supplicant, checked against an independent
// authenticator in test_wifiSupplicant, so each end of the handshake is held to the other.

namespace {

  namespace Crypto = Esp8266Wpa::Crypto;
  namespace Ie = Esp8266Wpa::Ie;
  namespace Eapol = Esp8266Wpa::Eapol;
  using Esp8266Wpa::Authenticator;
  using Esp8266Wpa::Supplicant;
  using Bytes = std::vector<uint8_t>;

  const uint8_t apAddress[6] = { 0x42, 0xf5, 0x20, 0x33, 0x76, 0x5d };
  const uint8_t staAddress[6] = { 0x8e, 0x55, 0x7c, 0x15, 0xf5, 0x22 };

  // --- What the authenticator did --------------------------------------------------------
  struct ApRecord {
    std::deque<Bytes> toStation;
    std::vector<Bytes> sent;
    int32_t pairwiseInstalls = 0;
    Bytes pairwiseTk;
    int32_t groupInstalls = 0;
    uint8_t groupKeyId = 0U;
    Bytes gtk;
    int32_t authorizations = 0;
    int32_t deauths = 0;
    uint16_t reason = 0U;
    bool failGroupInstall = false;
    bool failPairwiseInstall = false;
    int32_t integrityInstalls = 0;
    uint16_t integrityKeyId = 0U;
    Bytes igtk;
    bool saeAccepted = true;                        // what saePmk() answers
    uint8_t saePmk[32] = { 0U };
    uint8_t saePmkid[16] = { 0U };
    const Authenticator::Station* second = nullptr;   // frames to this station go to toSecond
    std::deque<Bytes> toSecond;
  };
  ApRecord ap;

  bool apSend(void*, const Authenticator::Station& station, const uint8_t* frame, size_t length) {
    if(&station == ap.second) {
      ap.toSecond.emplace_back(frame, frame + length);
      return true;
    }
    ap.toStation.emplace_back(frame, frame + length);
    ap.sent.emplace_back(frame, frame + length);
    return true;
  }
  bool apPairwise(void*, const Authenticator::Station&, const uint8_t tk[16]) {
    if(ap.failPairwiseInstall) { return false; }
    ap.pairwiseInstalls++;
    ap.pairwiseTk.assign(tk, tk + 16);
    return true;
  }
  bool apGroup(void*, uint8_t keyId, const uint8_t gtk[16]) {
    if(ap.failGroupInstall) { return false; }
    ap.groupInstalls++;
    ap.groupKeyId = keyId;
    ap.gtk.assign(gtk, gtk + 16);
    return true;
  }
  void apSequence(void*, uint8_t rsc[6]) {
    const uint8_t value[6] = { 0x2a, 0x01, 0, 0, 0, 0 };
    memcpy(rsc, value, 6U);
  }
  bool apIntegrity(void*, uint16_t keyId, const uint8_t igtk[16]) {
    ap.integrityInstalls++;
    ap.integrityKeyId = keyId;
    ap.igtk.assign(igtk, igtk + 16);
    return true;
  }
  void apIntegritySequence(void*, uint8_t ipn[6]) {
    const uint8_t value[6] = { 0x07, 0, 0, 0, 0, 0 };
    memcpy(ipn, value, 6U);
  }
  bool apSaePmk(void*, const Authenticator::Station&, const uint8_t** pmk, const uint8_t** pmkid) {
    *pmk = ap.saePmk;
    *pmkid = ap.saePmkid;
    return ap.saeAccepted;
  }
  void apAuthorize(void*, const Authenticator::Station&) {
    ap.authorizations++;
  }
  void apDeauth(void*, const Authenticator::Station&, uint16_t reason) {
    ap.deauths++;
    ap.reason = reason;
  }
  uint8_t apRandomByte = 0x10U;
  void apRandom(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) { out[i] = apRandomByte++; }
  }

  Authenticator::Callbacks apCallbacks() {
    Authenticator::Callbacks c;
    c.send = apSend;
    c.installPairwise = apPairwise;
    c.installGroup = apGroup;
    c.groupSequence = apSequence;
    c.installIntegrityGroup = apIntegrity;
    c.integrityGroupSequence = apIntegritySequence;
    c.saePmk = apSaePmk;
    c.authorize = apAuthorize;
    c.deauthenticate = apDeauth;
    c.random = apRandom;
    return c;
  }

  // --- What the station did --------------------------------------------------------------
  struct StaRecord {
    std::deque<Bytes> toAp;
    int32_t groupInstalls = 0;
    bool installAfter = false;
    Bytes tk;
    Bytes gtk;
    uint8_t gtkId = 0U;
    Bytes rsc;
    Bytes igtk;
    uint16_t igtkId = 0U;
    Bytes ipn;
    int32_t completions = 0;
    int32_t deauths = 0;
  };
  StaRecord sta;
  StaRecord staB;                                   // the second station, where a test has one

  // A supplicant's context is its record; the first station's is null.
  StaRecord& recordOf(void* context) {
    return (context != nullptr) ? *static_cast<StaRecord*>(context) : sta;
  }
  bool staSend(void* context, const uint8_t* frame, size_t length, bool installAfter, bool) {
    StaRecord& r = recordOf(context);
    r.toAp.emplace_back(frame, frame + length);
    r.installAfter = installAfter;
    return true;
  }
  bool staPairwise(void*, const uint8_t tk[16]) {
    sta.tk.assign(tk, tk + 16);
    return true;
  }
  bool staGroup(void* context, uint8_t, uint8_t keyId, bool, const uint8_t* key, size_t length, const uint8_t rsc[6]) {
    StaRecord& r = recordOf(context);
    r.gtk.assign(key, key + length);
    r.gtkId = keyId;
    r.rsc.assign(rsc, rsc + 6);
    r.groupInstalls++;
    return true;
  }
  bool staIntegrity(void* context, uint16_t keyId, const uint8_t ipn[6], const uint8_t igtk[16]) {
    StaRecord& r = recordOf(context);
    r.igtk.assign(igtk, igtk + 16);
    r.igtkId = keyId;
    r.ipn.assign(ipn, ipn + 6);
    return true;
  }
  void staCompleted(void*) {
    sta.completions++;
  }
  void staDeauth(void*, uint16_t) {
    sta.deauths++;
  }
  uint8_t staRandomByte = 0x80U;
  void staRandom(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) { out[i] = staRandomByte++; }
  }

  Supplicant::Callbacks staCallbacks() {
    Supplicant::Callbacks c;
    c.send = staSend;
    c.installPairwise = staPairwise;
    c.installGroup = staGroup;
    c.installIntegrityGroup = staIntegrity;
    c.completed = staCompleted;
    c.deauthenticate = staDeauth;
    c.random = staRandom;
    return c;
  }

  // --- The two ends ------------------------------------------------------------------------
  Bytes rsnElement(uint8_t pairwise = Ie::cipherCcmp, uint8_t akm = Ie::akmPsk, uint16_t capabilities = 0U, const uint8_t* pmkid = nullptr) {
    Ie::RsnSelection s;
    s.pairwiseCipher = pairwise;
    s.akm = akm;
    s.capabilities = capabilities;
    s.pmkid = pmkid;
    uint8_t buf[64];
    return Bytes(buf, buf + Ie::buildRsn(s, buf, sizeof(buf)));
  }

  struct Pair {
    uint8_t apPmk[32];
    uint8_t staPmk[32];
    Bytes assocRsn = rsnElement();                  // what the association request carried
    Bytes staRsn = rsnElement();                    // what message 2 carries
    Authenticator::Config config;
    uint8_t staAkm = Ie::akmPsk;
    bool staPmf = false;
    Authenticator authenticator{ apCallbacks() };
    Authenticator::Station station{ staAddress, nullptr };
    Supplicant supplicant{ staCallbacks() };
    uint32_t now = 1000U;

    Pair() {
      memset(apPmk, 0x5a, sizeof(apPmk));
      memset(staPmk, 0x5a, sizeof(staPmk));
    }

    bool begin() {
      if(!authenticator.begin(apAddress, config, apPmk)) { return false; }
      Supplicant::Association a;
      memcpy(a.ownAddress, staAddress, 6U);
      memcpy(a.apAddress, apAddress, 6U);
      a.akm = staAkm;
      a.pmf = staPmf;
      a.groupCipher = Ie::cipherCcmp;
      memcpy(a.pmk, staPmk, sizeof(a.pmk));
      a.ownRsn = staRsn.data();
      a.ownRsnLength = staRsn.size();
      const size_t rsnxLength = authenticator.beaconElementsLength() - authenticator.rsnElementLength();
      const uint8_t* const rsnx = (rsnxLength > 0U) ? authenticator.beaconElements() + authenticator.rsnElementLength() : nullptr;
      Supplicant::apElementsDigest(authenticator.rsnElement(), authenticator.rsnElementLength(), rsnx, rsnxLength, a.apElements);
      return supplicant.begin(a);
    }

    bool associate() {
      return authenticator.admit(station, assocRsn.data(), assocRsn.size()) && authenticator.start(station, now);
    }

    // Hands the frames in flight to the other end until both queues are empty.
    void pump() {
      while(!ap.toStation.empty() || !sta.toAp.empty()) {
        if(!ap.toStation.empty()) {
          Bytes f = ap.toStation.front();
          ap.toStation.pop_front();
          (void)supplicant.receive(apAddress, f.data(), f.size(), false);
          if(sta.installAfter) {
            sta.installAfter = false;
            supplicant.transmitted();
          }
        }
        if(!sta.toAp.empty()) {
          Bytes f = sta.toAp.front();
          sta.toAp.pop_front();
          (void)authenticator.receive(station, f.data(), f.size(), now);
        }
      }
    }
  };

  void fresh() {
    ap = ApRecord();
    sta = StaRecord();
    staB = StaRecord();
  }

  // A second station on a Pair's authenticator, with its own supplicant and frame queues.
  struct Second {
    const uint8_t address[6] = { 0x8e, 0x55, 0x7c, 0x15, 0xf5, 0x33 };
    Authenticator::Station station{ address, nullptr };
    Supplicant supplicant{ secondCallbacks() };

    static Supplicant::Callbacks secondCallbacks() {
      Supplicant::Callbacks c = staCallbacks();
      c.context = &staB;
      return c;
    }

    bool join(Authenticator& authenticator, const Bytes& rsn, uint32_t now) {
      ap.second = &station;
      Supplicant::Association a;
      memcpy(a.ownAddress, address, 6U);
      memcpy(a.apAddress, apAddress, 6U);
      a.akm = Ie::akmPsk;
      a.groupCipher = Ie::cipherCcmp;
      memset(a.pmk, 0x5a, sizeof(a.pmk));
      a.ownRsn = rsn.data();
      a.ownRsnLength = rsn.size();
      Supplicant::apElementsDigest(authenticator.rsnElement(), authenticator.rsnElementLength(), nullptr, 0U, a.apElements);
      return supplicant.begin(a) && authenticator.admit(station, rsn.data(), rsn.size()) && authenticator.start(station, now);
    }

    void pump(Authenticator& authenticator, uint32_t now) {
      while(!ap.toSecond.empty() || !staB.toAp.empty()) {
        if(!ap.toSecond.empty()) {
          Bytes f = ap.toSecond.front();
          ap.toSecond.pop_front();
          (void)supplicant.receive(apAddress, f.data(), f.size(), false);
          if(staB.installAfter) {
            staB.installAfter = false;
            supplicant.transmitted();
          }
        }
        if(!staB.toAp.empty()) {
          Bytes f = staB.toAp.front();
          staB.toAp.pop_front();
          (void)authenticator.receive(station, f.data(), f.size(), now);
        }
      }
    }
  };

  uint64_t replayOf(const Bytes& frame) {
    uint64_t value = 0U;
    for(size_t i = 0U; i < 8U; i++) { value = (value << 8U) | frame[4U + 5U + i]; }
    return value;
  }

  void setReplay(Bytes& frame, uint64_t value) {
    for(size_t i = 0U; i < 8U; i++) { frame[4U + 5U + i] = static_cast<uint8_t>(value >> (56U - 8U * i)); }
  }

  uint16_t infoOf(const Bytes& frame) {
    return static_cast<uint16_t>((frame[5] << 8) | frame[6]);
  }

  // A handshake up to the station's answer to message 1 (0), message 3 (1) or group message 1 (2),
  // which waits in `answer`; with the station's keys the test can sign what it likes instead.
  struct Reached {
    Pair pair;
    Eapol::Ptk ptk{};
    Bytes answer;

    bool reach(uint8_t which) {
      fresh();
      if(!pair.begin() || !pair.associate()) { return false; }
      const Bytes m1 = ap.toStation.front();
      for(uint8_t i = 0U; i <= which; i++) {
        if((i == 2U) && !pair.authenticator.rekeyGroup(pair.now)) { return false; }
        Bytes f = ap.toStation.front();
        ap.toStation.pop_front();
        if(pair.supplicant.receive(apAddress, f.data(), f.size(), i == 2U) != Supplicant::Outcome::Answered) { return false; }
        if(i == 1U) { pair.supplicant.transmitted(); }
        answer = sta.toAp.front();
        sta.toAp.pop_front();
        if(i == 0U) { Eapol::derivePtk(Ie::akmPsk, pair.staPmk, staAddress, apAddress, m1.data() + 4 + 13, answer.data() + 4 + 13, ptk); }
        Bytes copy = answer;
        if(i < which) { (void)pair.authenticator.receive(pair.station, copy.data(), copy.size(), pair.now); }
      }
      return true;
    }

    Authenticator::Outcome deliverSigned(Bytes f) {
      memset(f.data() + 4 + 77, 0, 16U);
      Eapol::writeMic(Ie::akmPsk, ptk.kck, f.data(), f.size());
      return pair.authenticator.receive(pair.station, f.data(), f.size(), pair.now);
    }
  };

}  // namespace

bool test_group_rekey_with_own_supplicant() {
  IT("replaces the group key through the group key handshake, switching transmission only after the station confirmed");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  const Bytes first = ap.gtk;
  IS_TRUE(p.authenticator.rekeyGroup(p.now));
  IS_TRUE(p.authenticator.isRekeying());
  IS_FALSE(p.authenticator.rekeyGroup(p.now));    // one at a time
  IS_TRUE(p.station.isAuthorized());
  IS_EQUAL(ap.groupInstalls, 1);                    // the old key stays in use until confirmed
  IS_EQUAL(ap.toStation.size(), 1U);
  const Bytes m1 = ap.toStation.front();
  IS_EQUAL(infoOf(m1) & Eapol::infoPairwise, 0U);
  IS_EQUAL(infoOf(m1) & (Eapol::infoAck | Eapol::infoMic | Eapol::infoSecure | Eapol::infoEncrypted), Eapol::infoAck | Eapol::infoMic | Eapol::infoSecure | Eapol::infoEncrypted);
  IS_EQUAL((m1[4U + 3U] << 8) | m1[4U + 4U], 0);   // key length zero
  for(size_t i = 0U; i < Eapol::nonceLength; i++) { IS_EQUAL(m1[4U + 17U + i], 0U); }
  p.pump();
  IS_FALSE(p.authenticator.isRekeying());
  IS_EQUAL(ap.groupInstalls, 2);
  IS_EQUAL(ap.groupKeyId, 2U);
  IS_FALSE(ap.gtk == first);
  IS_TRUE(sta.gtk == ap.gtk);
  IS_EQUAL(sta.gtkId, 2U);
  for(size_t i = 0U; i < 6U; i++) { IS_EQUAL(sta.rsc[i], 0U); }
  IS_EQUAL(ap.deauths, 0);
  IS_FALSE(p.authenticator.tick(p.now + 10000U));
  // The next rekey goes back to key ID 1.
  IS_TRUE(p.authenticator.rekeyGroup(p.now));
  p.pump();
  IS_EQUAL(ap.groupKeyId, 1U);
  IS_TRUE(sta.gtk == ap.gtk);
  IS_EQUAL(sta.gtkId, 1U);
  END_IT
}

bool test_group_rekey_with_pmf() {
  IT("replaces the IGTK with the group key for a station with PMF, alternating key IDs 4 and 5");
  fresh();
  Pair p;
  p.config.psk = false;
  p.config.sae = true;
  p.config.pmf = Authenticator::Pmf::Required;
  p.assocRsn = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc | Ie::capabilityMfpr);
  p.staRsn = p.assocRsn;
  p.staAkm = Ie::akmSae;
  p.staPmf = true;
  memset(ap.saePmk, 0x5a, sizeof(ap.saePmk));
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_EQUAL(sta.igtkId, 4U);
  IS_TRUE(p.authenticator.rekeyGroup(p.now));
  IS_EQUAL(ap.integrityInstalls, 1);
  p.pump();
  IS_EQUAL(ap.integrityInstalls, 2);
  IS_EQUAL(ap.integrityKeyId, 5U);
  IS_TRUE(sta.igtk == ap.igtk);
  IS_EQUAL(sta.igtkId, 5U);
  for(size_t i = 0U; i < 6U; i++) { IS_EQUAL(sta.ipn[i], 0U); }
  IS_TRUE(sta.gtk == ap.gtk);
  IS_EQUAL(sta.gtkId, 2U);
  END_IT
}

bool test_group_rekey_timeout() {
  IT("sends away a station that does not confirm the group key, then switches to the new key");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_TRUE(p.authenticator.rekeyGroup(p.now));
  uint32_t t = p.now;
  for(uint8_t i = 1U; i < Authenticator::maxAttempts; i++) {
    t += Authenticator::retryMs;
    IS_TRUE(p.authenticator.tick(t));
  }
  IS_EQUAL(ap.toStation.size(), static_cast<size_t>(Authenticator::maxAttempts));
  IS_EQUAL(ap.deauths, 0);
  IS_EQUAL(ap.groupInstalls, 1);
  IS_FALSE(p.authenticator.tick(t + Authenticator::retryMs));
  IS_EQUAL(ap.deauths, 1);
  IS_EQUAL(ap.reason, 16U);                         // group key handshake timeout
  IS_FALSE(p.station.isAuthorized());
  IS_EQUAL(ap.groupInstalls, 2);
  IS_FALSE(p.authenticator.isRekeying());
  END_IT
}

bool test_group_rekey_station_leaving() {
  IT("switches to the new group key when the last station still to confirm leaves");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_TRUE(p.authenticator.rekeyGroup(p.now));
  IS_EQUAL(ap.groupInstalls, 1);
  p.authenticator.remove(p.station);
  IS_EQUAL(ap.groupInstalls, 2);
  IS_FALSE(p.authenticator.isRekeying());
  // Without stations a rekey switches at once.
  IS_TRUE(p.authenticator.rekeyGroup(p.now));
  IS_EQUAL(ap.groupInstalls, 3);
  END_IT
}

bool test_group_rekey_joining_station() {
  IT("hands a station that completes its 4-way handshake during a rekey the next group key as well");
  fresh();
  Pair p;
  Second b;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_TRUE(b.join(p.authenticator, rsnElement(), p.now));
  IS_TRUE(p.authenticator.rekeyGroup(p.now));       // A gets group message 1 and holds it
  b.pump(p.authenticator, p.now);                   // B: the 4-way handshake, then the group one
  IS_TRUE(b.station.isAuthorized());
  IS_EQUAL(staB.groupInstalls, 2);
  IS_EQUAL(staB.gtkId, 2U);
  IS_TRUE(p.authenticator.isRekeying());            // A has not confirmed yet
  IS_EQUAL(ap.groupInstalls, 1);
  p.pump();
  IS_FALSE(p.authenticator.isRekeying());
  IS_EQUAL(ap.groupInstalls, 2);
  IS_TRUE(staB.gtk == ap.gtk);
  IS_TRUE(sta.gtk == ap.gtk);
  p.authenticator.remove(b.station);
  END_IT
}

bool test_handshake_with_own_supplicant() {
  IT("completes the 4-way handshake with the library's supplicant, both ends holding the same keys");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_EQUAL(ap.groupInstalls, 1);
  IS_EQUAL(ap.groupKeyId, 1U);
  IS_TRUE(p.associate());
  p.pump();
  IS_EQUAL(sta.completions, 1);
  IS_EQUAL(ap.authorizations, 1);
  IS_TRUE(p.station.isAuthorized());
  IS_EQUAL(ap.pairwiseInstalls, 1);
  IS_TRUE(ap.pairwiseTk == sta.tk);
  IS_TRUE(sta.gtk == ap.gtk);
  IS_EQUAL(sta.gtkId, 1U);
  IS_EQUAL(sta.rsc[0], 0x2aU);
  IS_EQUAL(sta.rsc[1], 0x01U);
  IS_EQUAL(ap.deauths, 0);
  IS_FALSE(p.authenticator.tick(p.now + 10000U));
  END_IT
}

bool test_message3_carries_what_the_standard_asks() {
  IT("sends message 3 with Install, Secure and encrypted key data, and the GTK without the Tx bit");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_EQUAL(ap.sent.size(), 2U);
  const Bytes& m1 = ap.sent[0];
  const Bytes& m3 = ap.sent[1];
  IS_EQUAL(infoOf(m1), 0x008aU);                    // version 2, pairwise, Ack
  IS_EQUAL(infoOf(m3), 0x13caU);                    // + Install, MIC, Secure, Encrypted
  IS_TRUE(replayOf(m3) > replayOf(m1));
  IS_EQUAL(memcmp(m1.data() + 4 + 13, m3.data() + 4 + 13, 32U), 0);   // one ANonce
  END_IT
}

bool test_wrong_password_times_out() {
  IT("ignores a message 2 whose MIC fails and deauthenticates after the last message 1");
  fresh();
  Pair p;
  memset(p.staPmk, 0x5b, sizeof(p.staPmk));
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_EQUAL(ap.sent.size(), 1U);
  for(uint8_t i = 1U; i < Authenticator::maxAttempts; i++) {
    p.now += Authenticator::retryMs;
    IS_TRUE(p.authenticator.tick(p.now));
    p.pump();
  }
  IS_EQUAL(ap.sent.size(), static_cast<size_t>(Authenticator::maxAttempts));
  IS_EQUAL(ap.deauths, 0);
  p.now += Authenticator::retryMs;
  IS_FALSE(p.authenticator.tick(p.now));
  IS_EQUAL(ap.deauths, 1);
  IS_EQUAL(ap.reason, 15U);
  IS_EQUAL(ap.pairwiseInstalls, 0);
  IS_EQUAL(ap.authorizations, 0);
  END_IT
}

bool test_message2_element_mismatch_fails() {
  IT("deauthenticates when message 2 carries another RSN element than the association request");
  fresh();
  Pair p;
  p.assocRsn = rsnElement(Ie::cipherCcmp, Ie::akmPsk, Ie::capabilityMfpc);
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.pump();
  IS_EQUAL(ap.deauths, 1);
  IS_EQUAL(ap.reason, 17U);
  IS_EQUAL(ap.sent.size(), 1U);
  IS_EQUAL(ap.pairwiseInstalls, 0);
  IS_FALSE(p.authenticator.tick(p.now + 10000U));
  END_IT
}

bool test_admit_refuses_other_suites() {
  IT("admits a WPA2 access point only PSK with CCMP and no MFP requirement");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  const Bytes tkip = rsnElement(Ie::cipherTkip);
  const Bytes sae = rsnElement(Ie::cipherCcmp, Ie::akmSae);
  const Bytes mfpr = rsnElement(Ie::cipherCcmp, Ie::akmPsk, static_cast<uint16_t>(Ie::capabilityMfpc | Ie::capabilityMfpr));
  Bytes twoPairwise = rsnElement();
  // After the version and the group suite: a pairwise count of two, CCMP and TKIP.
  twoPairwise[8] = 2U;
  twoPairwise.insert(twoPairwise.begin() + 14, { 0x00, 0x0f, 0xac, 0x02 });
  twoPairwise[1] = static_cast<uint8_t>(twoPairwise.size() - 2U);
  Bytes cut = rsnElement();
  cut.pop_back();
  IS_FALSE(p.authenticator.admit(p.station, tkip.data(), tkip.size()));
  IS_FALSE(p.authenticator.admit(p.station, sae.data(), sae.size()));
  IS_FALSE(p.authenticator.admit(p.station, mfpr.data(), mfpr.size()));
  IS_FALSE(p.authenticator.admit(p.station, twoPairwise.data(), twoPairwise.size()));
  IS_FALSE(p.authenticator.admit(p.station, cut.data(), cut.size()));
  IS_FALSE(p.authenticator.start(p.station, p.now));
  IS_EQUAL(ap.sent.size(), 0U);
  const Bytes mfpc = rsnElement(Ie::cipherCcmp, Ie::akmPsk, Ie::capabilityMfpc);
  IS_TRUE(p.authenticator.admit(p.station, mfpc.data(), mfpc.size()));
  END_IT
}

bool test_message3_retransmission_completes() {
  IT("retransmits message 3 with a new counter and completes on the answer to either copy");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  // Message 1 to the station, message 2 back, message 3 lost.
  Bytes m1 = ap.toStation.front();
  ap.toStation.pop_front();
  (void)p.supplicant.receive(apAddress, m1.data(), m1.size(), false);
  Bytes m2 = sta.toAp.front();
  sta.toAp.pop_front();
  IS_TRUE(p.authenticator.receive(p.station, m2.data(), m2.size(), p.now) == Authenticator::Outcome::Answered);
  const Bytes first = ap.toStation.front();
  ap.toStation.pop_front();
  IS_TRUE(p.authenticator.tick(p.now + Authenticator::retryMs - 1U));
  IS_EQUAL(ap.toStation.size(), 0U);
  p.now += Authenticator::retryMs;
  IS_TRUE(p.authenticator.tick(p.now));
  IS_EQUAL(ap.toStation.size(), 1U);
  IS_TRUE(replayOf(ap.toStation.front()) > replayOf(first));
  // The station answers the first copy, which arrived late.
  ap.toStation.clear();
  Bytes late = first;
  (void)p.supplicant.receive(apAddress, late.data(), late.size(), false);
  p.supplicant.transmitted();
  Bytes m4 = sta.toAp.front();
  sta.toAp.pop_front();
  IS_TRUE(p.authenticator.receive(p.station, m4.data(), m4.size(), p.now) == Authenticator::Outcome::Authorized);
  IS_EQUAL(ap.pairwiseInstalls, 1);
  IS_TRUE(ap.pairwiseTk == sta.tk);
  END_IT
}

bool test_replayed_message4_does_not_reinstall() {
  IT("ignores a replayed message 4 after completion and installs the pairwise key once");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  Bytes m1 = ap.toStation.front();
  ap.toStation.pop_front();
  (void)p.supplicant.receive(apAddress, m1.data(), m1.size(), false);
  Bytes m2 = sta.toAp.front();
  sta.toAp.pop_front();
  (void)p.authenticator.receive(p.station, m2.data(), m2.size(), p.now);
  Bytes m3 = ap.toStation.front();
  ap.toStation.pop_front();
  (void)p.supplicant.receive(apAddress, m3.data(), m3.size(), false);
  p.supplicant.transmitted();
  const Bytes m4 = sta.toAp.front();
  sta.toAp.pop_front();
  Bytes copy = m4;
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Authorized);
  copy = m4;
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  copy = m2;
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  IS_EQUAL(ap.pairwiseInstalls, 1);
  IS_EQUAL(ap.authorizations, 1);
  END_IT
}

bool test_forged_or_malformed_frames_are_ignored() {
  IT("ignores message 4 with a bad MIC, old counters, the Ack or Request bit, and short frames");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  Bytes m1 = ap.toStation.front();
  ap.toStation.pop_front();
  (void)p.supplicant.receive(apAddress, m1.data(), m1.size(), false);
  const Bytes m2 = sta.toAp.front();
  sta.toAp.pop_front();
  Bytes copy = m2;
  copy[4 + 2] = static_cast<uint8_t>(copy[4 + 2] | 0x80U);   // Ack
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  copy = m2;
  copy[4 + 1] = static_cast<uint8_t>(copy[4 + 1] | 0x08U);   // Request
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  copy = m2;
  copy[4 + 12] = static_cast<uint8_t>(copy[4 + 12] + 1U);    // a counter not sent yet
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  copy = Bytes(m2.begin(), m2.begin() + 60);
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  copy = m2;
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Answered);
  Bytes m3 = ap.toStation.front();
  ap.toStation.pop_front();
  (void)p.supplicant.receive(apAddress, m3.data(), m3.size(), false);
  p.supplicant.transmitted();
  const Bytes m4 = sta.toAp.front();
  copy = m4;
  copy[4 + 77] = static_cast<uint8_t>(copy[4 + 77] ^ 0x01U);  // MIC
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  copy = m2;                                                  // message 2 again: an old counter
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Ignored);
  IS_EQUAL(ap.pairwiseInstalls, 0);
  copy = m4;
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Authorized);
  END_IT
}

bool test_only_counters_of_the_message_in_flight_count() {
  IT("ignores a correctly signed message 4 whose counter belongs to no message 3 sent");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  Bytes m1 = ap.toStation.front();
  ap.toStation.pop_front();
  (void)p.supplicant.receive(apAddress, m1.data(), m1.size(), false);
  Bytes m2 = sta.toAp.front();
  sta.toAp.pop_front();
  const Bytes m2Copy = m2;
  IS_TRUE(p.authenticator.receive(p.station, m2.data(), m2.size(), p.now) == Authenticator::Outcome::Answered);
  Bytes m3 = ap.toStation.front();
  ap.toStation.pop_front();
  const uint64_t m3Counter = replayOf(m3);
  (void)p.supplicant.receive(apAddress, m3.data(), m3.size(), false);
  p.supplicant.transmitted();
  const Bytes m4 = sta.toAp.front();
  // The test knows the PMK, so it can sign what it likes with the station's KCK.
  Esp8266Wpa::Eapol::Ptk ptk;
  Esp8266Wpa::Eapol::derivePtk(Ie::akmPsk, p.staPmk, staAddress, apAddress, m1.data() + 4 + 13, m2Copy.data() + 4 + 13, ptk);
  const uint64_t counters[2] = { m3Counter + 1U, replayOf(m1) };
  for(const uint64_t counter : counters) {
    Bytes forged = m4;
    setReplay(forged, counter);
    memset(forged.data() + 4 + 77, 0, 16U);
    Esp8266Wpa::Eapol::writeMic(Ie::akmPsk, ptk.kck, forged.data(), forged.size());
    IS_TRUE(p.authenticator.receive(p.station, forged.data(), forged.size(), p.now) == Authenticator::Outcome::Ignored);
  }
  IS_EQUAL(ap.pairwiseInstalls, 0);
  Bytes copy = m4;
  IS_TRUE(p.authenticator.receive(p.station, copy.data(), copy.size(), p.now) == Authenticator::Outcome::Authorized);
  END_IT
}

bool test_removed_station_is_not_retried() {
  IT("stops retransmitting to a station that was removed mid-handshake");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  p.authenticator.remove(p.station);
  IS_FALSE(p.authenticator.tick(p.now + 10U * Authenticator::retryMs));
  IS_EQUAL(ap.sent.size(), 1U);
  IS_EQUAL(ap.deauths, 0);
  END_IT
}

// A WPA3 transition access point and a station of the given AKM and protection, the SAE
// station's PMK being the one its exchange left.
void transition(Pair& p, uint8_t akm, uint16_t capabilities) {
  p.config.psk = true;
  p.config.sae = true;
  p.config.pmf = Authenticator::Pmf::Capable;
  p.staAkm = akm;
  p.staPmf = (capabilities & Ie::capabilityMfpc) != 0U;
  p.assocRsn = rsnElement(Ie::cipherCcmp, akm, capabilities);
  p.staRsn = p.assocRsn;
  if(akm == Ie::akmSae) {
    memset(ap.saePmk, 0x3c, sizeof(ap.saePmk));
    memset(p.staPmk, 0x3c, sizeof(p.staPmk));
  }
}

bool test_transition_elements() {
  IT("advertises PSK and SAE with MFP capable, followed by an RSNXE with hash-to-element");
  fresh();
  Pair p;
  transition(p, Ie::akmSae, Ie::capabilityMfpc);
  IS_TRUE(p.begin());
  const Bytes expected = { 0x30, 0x18, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x02, 0x00, 0x00, 0x0f, 0xac, 0x02, 0x00, 0x0f, 0xac, 0x08, 0x80, 0x00, 0xf4, 0x01, 0x20 };
  IS_EQUAL(p.authenticator.beaconElementsLength(), expected.size());
  IS_EQUAL(memcmp(p.authenticator.beaconElements(), expected.data(), expected.size()), 0);
  IS_EQUAL(p.authenticator.rsnElementLength(), expected.size() - 3U);
  IS_EQUAL(ap.integrityInstalls, 1);
  IS_EQUAL(ap.integrityKeyId, 4U);
  END_IT
}

bool test_sae_handshake_with_pmf() {
  IT("completes SAE with the exchange's PMK and gives the station the IGTK with its IPN");
  fresh();
  Pair p;
  transition(p, Ie::akmSae, Ie::capabilityMfpc);
  memset(p.apPmk, 0x11, sizeof(p.apPmk));         // the PSK's PMK plays no part
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  IS_EQUAL(p.station.akm(), Ie::akmSae);
  IS_TRUE(p.station.usesPmf());
  p.pump();
  IS_EQUAL(sta.completions, 1);
  IS_EQUAL(ap.authorizations, 1);
  IS_TRUE(ap.pairwiseTk == sta.tk);
  IS_TRUE(sta.igtk == ap.igtk);
  IS_EQUAL(sta.igtkId, 4U);
  IS_EQUAL(sta.ipn[0], 0x07U);
  IS_EQUAL(infoOf(ap.sent[0]) & 0x0007U, 0U);     // AKM-defined descriptor version
  END_IT
}

bool test_psk_station_on_transition() {
  IT("serves a PSK station on a transition access point, with PMF only when it is capable");
  fresh();
  Pair p;
  transition(p, Ie::akmPsk, Ie::capabilityMfpc);
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  IS_TRUE(p.station.usesPmf());
  p.pump();
  IS_EQUAL(sta.completions, 1);
  IS_TRUE(sta.igtk == ap.igtk);
  fresh();
  Pair q;
  transition(q, Ie::akmPsk, 0U);
  IS_TRUE(q.begin());
  IS_TRUE(q.associate());
  IS_FALSE(q.station.usesPmf());
  q.pump();
  IS_EQUAL(sta.completions, 1);
  IS_TRUE(sta.igtk.empty());
  END_IT
}

bool test_sae_admission() {
  IT("admits SAE only with PMF, an accepted exchange and, when one is named, its PMKID");
  fresh();
  Pair p;
  transition(p, Ie::akmSae, Ie::capabilityMfpc);
  memset(ap.saePmkid, 0x77, sizeof(ap.saePmkid));
  IS_TRUE(p.begin());
  const Bytes noPmf = rsnElement(Ie::cipherCcmp, Ie::akmSae, 0U);
  IS_FALSE(p.authenticator.admit(p.station, noPmf.data(), noPmf.size()));
  uint8_t otherPmkid[16];
  memset(otherPmkid, 0x78, sizeof(otherPmkid));
  const Bytes wrongPmkid = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc, otherPmkid);
  IS_FALSE(p.authenticator.admit(p.station, wrongPmkid.data(), wrongPmkid.size()));
  ap.saeAccepted = false;
  const Bytes plain = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc);
  IS_FALSE(p.authenticator.admit(p.station, plain.data(), plain.size()));
  ap.saeAccepted = true;
  const Bytes rightPmkid = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc, ap.saePmkid);
  IS_TRUE(p.authenticator.admit(p.station, rightPmkid.data(), rightPmkid.size()));
  END_IT
}

bool test_sae_needs_fresh_exchange() {
  IT("sends an SAE station without its exchange's PMK back to SAE, and no other station");
  fresh();
  Pair p;
  transition(p, Ie::akmSae, Ie::capabilityMfpc);
  uint8_t exchange[16];
  memset(exchange, 0x77, sizeof(exchange));
  uint8_t other[16];
  memset(other, 0x78, sizeof(other));
  const Bytes plain = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc);
  const Bytes named = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc, exchange);
  const Bytes stale = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc, other);
  const Bytes psk = rsnElement(Ie::cipherCcmp, Ie::akmPsk, Ie::capabilityMfpc, other);
  IS_TRUE(p.begin());
  IS_TRUE(p.authenticator.needsFreshSae(plain.data(), plain.size(), nullptr));
  IS_TRUE(p.authenticator.needsFreshSae(named.data(), named.size(), nullptr));
  IS_TRUE(p.authenticator.needsFreshSae(stale.data(), stale.size(), exchange));
  IS_FALSE(p.authenticator.needsFreshSae(named.data(), named.size(), exchange));
  IS_FALSE(p.authenticator.needsFreshSae(plain.data(), plain.size(), exchange));
  IS_FALSE(p.authenticator.needsFreshSae(psk.data(), psk.size(), nullptr));
  IS_FALSE(p.authenticator.needsFreshSae(stale.data(), stale.size() - 1U, nullptr));
  p.authenticator.end();
  IS_FALSE(p.authenticator.needsFreshSae(stale.data(), stale.size(), nullptr));
  fresh();
  Pair q;
  q.config.sae = false;
  IS_TRUE(q.begin());
  IS_FALSE(q.authenticator.needsFreshSae(stale.data(), stale.size(), nullptr));
  END_IT
}

bool test_pmf_required() {
  IT("refuses a station that cannot protect management frames when the access point requires it");
  fresh();
  Pair p;
  p.config.pmf = Authenticator::Pmf::Required;
  IS_TRUE(p.begin());
  IS_EQUAL(p.authenticator.rsnElement()[20], 0xc0U);   // MFPC and MFPR
  const Bytes unprotected = rsnElement(Ie::cipherCcmp, Ie::akmPsk, 0U);
  IS_FALSE(p.authenticator.admit(p.station, unprotected.data(), unprotected.size()));
  const Bytes capable = rsnElement(Ie::cipherCcmp, Ie::akmPsk, Ie::capabilityMfpc);
  IS_TRUE(p.authenticator.admit(p.station, capable.data(), capable.size()));
  IS_TRUE(p.station.usesPmf());
  END_IT
}

bool test_configurations_refused() {
  IT("refuses SAE without PMF, SAE alone with PMF optional, and missing callbacks");
  fresh();
  Authenticator::Config saeNoPmf;
  saeNoPmf.sae = true;
  Authenticator::Config saeAloneCapable;
  saeAloneCapable.psk = false;
  saeAloneCapable.sae = true;
  saeAloneCapable.pmf = Authenticator::Pmf::Capable;
  Authenticator::Config nothing;
  nothing.psk = false;
  uint8_t pmk[32] = { 0U };
  Authenticator a{ apCallbacks() };
  IS_FALSE(a.begin(apAddress, saeNoPmf, pmk));
  IS_FALSE(a.begin(apAddress, saeAloneCapable, pmk));
  IS_FALSE(a.begin(apAddress, nothing, pmk));
  IS_FALSE(a.begin(apAddress, Authenticator::Config(), nullptr));
  Authenticator::Callbacks noSae = apCallbacks();
  noSae.saePmk = nullptr;
  Authenticator b{ noSae };
  Authenticator::Config transitionMode;
  transitionMode.sae = true;
  transitionMode.pmf = Authenticator::Pmf::Capable;
  IS_FALSE(b.begin(apAddress, transitionMode, pmk));
  Authenticator::Callbacks noIntegrity = apCallbacks();
  noIntegrity.installIntegrityGroup = nullptr;
  Authenticator c{ noIntegrity };
  Authenticator::Config pskPmf;
  pskPmf.pmf = Authenticator::Pmf::Capable;
  IS_FALSE(c.begin(apAddress, pskPmf, pmk));
  END_IT
}

bool test_begin_needs_the_group_key_in() {
  IT("refuses to serve when the group key cannot be installed");
  fresh();
  ap.failGroupInstall = true;
  Pair p;
  IS_FALSE(p.begin());
  const Bytes element = rsnElement();
  IS_FALSE(p.authenticator.admit(p.station, element.data(), element.size()));
  END_IT
}

bool test_begin_needs_every_callback() {
  IT("refuses to serve without any one of the callbacks it cannot do without");
  uint8_t pmk[32] = { 0U };
  for(uint8_t i = 0U; i < 7U; i++) {
    fresh();
    Authenticator::Callbacks c = apCallbacks();
    if(i == 0U) { c.send = nullptr; }
    if(i == 1U) { c.installPairwise = nullptr; }
    if(i == 2U) { c.installGroup = nullptr; }
    if(i == 3U) { c.authorize = nullptr; }
    if(i == 4U) { c.deauthenticate = nullptr; }
    if(i == 5U) { c.random = nullptr; }
    Authenticator a{ c };
    IS_EQUAL(a.begin(apAddress, Authenticator::Config(), pmk), i == 6U);
    IS_EQUAL(ap.integrityInstalls, 0);               // no PMF, no IGTK
  }
  END_IT
}

bool test_admit_malformed_elements() {
  IT("admits no station on a missing, cut or foreign element, with other group ciphers, twice or while not serving");
  fresh();
  Pair p;
  p.config.pmf = Authenticator::Pmf::Capable;
  p.config.sae = true;
  const Bytes good = rsnElement(Ie::cipherCcmp, Ie::akmPsk, Ie::capabilityMfpc);
  IS_FALSE(p.authenticator.admit(p.station, good.data(), good.size()));
  IS_TRUE(p.begin());
  IS_FALSE(p.authenticator.start(p.station, p.now));   // not admitted yet
  IS_FALSE(p.authenticator.admit(p.station, nullptr, good.size()));
  IS_FALSE(p.authenticator.needsFreshSae(nullptr, good.size(), nullptr));
  const Bytes sae = rsnElement(Ie::cipherCcmp, Ie::akmSae, Ie::capabilityMfpc);
  for(size_t length = 0U; length < good.size(); length++) {
    const Bytes cut(good.begin(), good.begin() + static_cast<Bytes::difference_type>(length));
    IS_FALSE(p.authenticator.admit(p.station, cut.data(), cut.size()));
    const Bytes saeCut(sae.begin(), sae.begin() + static_cast<Bytes::difference_type>(length));
    IS_FALSE(p.authenticator.needsFreshSae(saeCut.data(), saeCut.size(), nullptr));
  }
  Bytes other = good;
  other[0] = 0xddU;
  IS_FALSE(p.authenticator.admit(p.station, other.data(), other.size()));
  other = sae;
  other[0] = 0xddU;
  IS_FALSE(p.authenticator.needsFreshSae(other.data(), other.size(), nullptr));
  other = good;
  other[7] = Ie::cipherTkip;                         // the group cipher
  IS_FALSE(p.authenticator.admit(p.station, other.data(), other.size()));
  Bytes managed = good;                              // no PMKID, then a group management cipher
  managed.insert(managed.end(), { 0x00, 0x00, 0x00, 0x0f, 0xac, 11U });
  managed[1] = static_cast<uint8_t>(managed.size() - 2U);
  IS_FALSE(p.authenticator.admit(p.station, managed.data(), managed.size()));
  managed[20] = 0U;                                  // without PMF it does not matter
  IS_TRUE(p.authenticator.admit(p.station, managed.data(), managed.size()));
  IS_FALSE(p.authenticator.admit(p.station, good.data(), good.size()));
  p.authenticator.end();
  IS_FALSE(p.authenticator.start(p.station, p.now));
  IS_FALSE(p.authenticator.rekeyGroup(p.now));
  IS_TRUE(ap.sent.empty());
  END_IT
}

bool test_signed_key_information() {
  IT("takes no validly signed message 2, message 4 or group message 2 with a key information bit turned over");
  for(uint8_t which = 0U; which < 3U; which++) {
    Reached r;
    IS_TRUE(r.reach(which));
    for(uint8_t bit = 0U; bit < 16U; bit++) {
      if((bit == 12U) || (bit >= 14U)) { continue; }   // Encrypted and two reserved bits say nothing here
      Bytes f = r.answer;
      f[(bit < 8U) ? 6U : 5U] ^= static_cast<uint8_t>(1U << (bit % 8U));
      IS_TRUE(r.deliverSigned(f) == Authenticator::Outcome::Ignored);
    }
    for(const size_t at : { size_t{ 1U }, size_t{ 4U } }) {   // the packet type and the descriptor
      Bytes f = r.answer;
      f[at] ^= 0x01U;
      IS_TRUE(r.deliverSigned(f) == Authenticator::Outcome::Ignored);
    }
    Bytes forged = r.answer;
    forged[4U + 77U] ^= 0x01U;
    IS_TRUE(r.pair.authenticator.receive(r.pair.station, forged.data(), forged.size(), r.pair.now) == Authenticator::Outcome::Ignored);
    const Authenticator::Outcome right[3] = { Authenticator::Outcome::Answered, Authenticator::Outcome::Authorized, Authenticator::Outcome::Rekeyed };
    IS_TRUE(r.deliverSigned(r.answer) == right[which]);
  }
  END_IT
}

bool test_cut_answers() {
  IT("ignores every answer that is cut short, whether its length fields say so or not");
  for(uint8_t which = 0U; which < 3U; which++) {
    Reached r;
    IS_TRUE(r.reach(which));
    for(size_t length = 0U; length < r.answer.size(); length++) {
      Bytes cut(r.answer.begin(), r.answer.begin() + static_cast<Bytes::difference_type>(length));
      IS_TRUE(r.pair.authenticator.receive(r.pair.station, cut.data(), cut.size(), r.pair.now) == Authenticator::Outcome::Ignored);
      if(length < 4U) { continue; }
      cut[3] = static_cast<uint8_t>(length - 4U);    // the body as long as what is left
      const Authenticator::Outcome outcome = (length < 4U + 95U) ? r.pair.authenticator.receive(r.pair.station, cut.data(), cut.size(), r.pair.now) : r.deliverSigned(cut);
      IS_TRUE(outcome == Authenticator::Outcome::Ignored);
    }
  }
  END_IT
}

bool test_signed_message2_key_data() {
  IT("sends a station away whose signed message 2 has no RSN element, two of them or a broken list");
  for(uint8_t i = 0U; i < 4U; i++) {
    Reached r;
    IS_TRUE(r.reach(0U));
    const Bytes rsn = r.pair.staRsn;
    Bytes keyData;
    if(i == 1U) { keyData = { 0xddU, 0x04U, 1U, 2U, 3U, 4U }; }
    if(i >= 2U) { keyData = rsn; }
    if(i == 2U) { keyData.insert(keyData.end(), rsn.begin(), rsn.end()); }
    if(i == 3U) { keyData.insert(keyData.end(), { 0xddU, 0x20U, 1U }); }
    Bytes f(r.answer.begin(), r.answer.begin() + 4 + 95);
    f.insert(f.end(), keyData.begin(), keyData.end());
    f[3] = static_cast<uint8_t>(95U + keyData.size());
    f[4U + 94U] = static_cast<uint8_t>(keyData.size());
    IS_TRUE(r.deliverSigned(f) == Authenticator::Outcome::Failed);
    IS_EQUAL(ap.deauths, 1);
    IS_EQUAL(ap.sent.size(), 1U);                    // no message 3
  }
  END_IT
}

bool test_pairwise_key_not_in() {
  IT("authorizes no station whose pairwise key could not be installed");
  Reached r;
  IS_TRUE(r.reach(1U));
  ap.failPairwiseInstall = true;
  IS_TRUE(r.deliverSigned(r.answer) == Authenticator::Outcome::Failed);
  IS_EQUAL(ap.authorizations, 0);
  IS_EQUAL(ap.deauths, 1);
  IS_FALSE(r.pair.station.isAuthorized());
  END_IT
}

bool test_message1_is_repeated_as_it_was() {
  IT("repeats message 1, not a later one, to a station that has not answered it");
  fresh();
  Pair p;
  IS_TRUE(p.begin());
  IS_TRUE(p.associate());
  IS_TRUE(p.authenticator.tick(p.now + Authenticator::retryMs));
  IS_EQUAL(ap.sent.size(), 2U);
  Bytes again = ap.sent[1];
  IS_EQUAL(replayOf(again), replayOf(ap.sent[0]) + 1U);
  setReplay(again, replayOf(ap.sent[0]));
  IS_TRUE(again == ap.sent[0]);
  END_IT
}

bool test_new_group_keys_are_drawn() {
  IT("draws both group keys of a rekey at random, and an IGTK only with PMF");
  for(const bool pmf : { false, true }) {
    fresh();
    Pair p;
    p.config.pmf = pmf ? Authenticator::Pmf::Capable : Authenticator::Pmf::Disabled;
    IS_TRUE(p.begin());
    const Bytes first = ap.gtk;
    const Bytes firstIntegrity = ap.igtk;
    IS_TRUE(p.authenticator.rekeyGroup(p.now));      // no station: done at once
    IS_FALSE(p.authenticator.isRekeying());
    IS_EQUAL(ap.groupInstalls, 2);
    IS_TRUE((ap.gtk != first) && (ap.gtk != Bytes(16U, 0U)));
    IS_EQUAL(ap.integrityInstalls, pmf ? 2 : 0);
    if(pmf) { IS_TRUE((ap.igtk != firstIntegrity) && (ap.igtk != Bytes(16U, 0U)) && (ap.igtk != ap.gtk)); }
  }
  END_IT
}

bool test_removing_one_of_two_stations() {
  IT("goes on with the other station when one of the two is removed");
  for(const bool older : { false, true }) {
    fresh();
    Pair p;
    Second second;
    IS_TRUE(p.begin());
    IS_TRUE(p.associate());
    IS_TRUE(second.join(p.authenticator, p.assocRsn, p.now));
    IS_EQUAL(ap.toStation.size(), 1U);
    IS_EQUAL(ap.toSecond.size(), 1U);
    p.authenticator.remove(older ? p.station : second.station);
    IS_TRUE(p.authenticator.tick(p.now + Authenticator::retryMs));
    IS_EQUAL(ap.toStation.size(), older ? 1U : 2U);
    IS_EQUAL(ap.toSecond.size(), older ? 2U : 1U);
    p.authenticator.end();                           // before the second station goes
  }
  END_IT
}

bool test_works_without_sequences() {
  IT("gives zero sequence counters when nothing tells it the current ones");
  fresh();
  Authenticator::Callbacks c = apCallbacks();
  c.groupSequence = nullptr;
  c.integrityGroupSequence = nullptr;
  Authenticator::Station station{ staAddress, nullptr };   // outlives the authenticator
  Authenticator a{ c };
  Authenticator::Config config;
  config.pmf = Authenticator::Pmf::Capable;
  uint8_t pmk[32];
  memset(pmk, 0x5a, sizeof(pmk));
  IS_TRUE(a.begin(apAddress, config, pmk));
  Pair p;
  p.config = config;
  p.staPmf = true;
  p.assocRsn = rsnElement(Ie::cipherCcmp, Ie::akmPsk, Ie::capabilityMfpc);
  p.staRsn = p.assocRsn;
  IS_TRUE(p.begin());                                // for its supplicant
  IS_TRUE(a.admit(station, p.assocRsn.data(), p.assocRsn.size()) && a.start(station, 0U));
  for(uint8_t i = 0U; i < 2U; i++) {
    Bytes f = ap.toStation.front();
    ap.toStation.pop_front();
    (void)p.supplicant.receive(apAddress, f.data(), f.size(), false);
    f = sta.toAp.front();
    sta.toAp.pop_front();
    (void)a.receive(station, f.data(), f.size(), 0U);
  }
  p.supplicant.transmitted();
  IS_TRUE(station.isAuthorized());
  IS_TRUE(sta.rsc == Bytes(6U, 0U));
  IS_TRUE(sta.ipn == Bytes(6U, 0U));
  END_IT
}

int main() {
  SUITE("WifiAuthenticator");
  test_handshake_with_own_supplicant();
  test_message3_carries_what_the_standard_asks();
  test_wrong_password_times_out();
  test_message2_element_mismatch_fails();
  test_admit_refuses_other_suites();
  test_message3_retransmission_completes();
  test_replayed_message4_does_not_reinstall();
  test_forged_or_malformed_frames_are_ignored();
  test_only_counters_of_the_message_in_flight_count();
  test_removed_station_is_not_retried();
  test_begin_needs_the_group_key_in();
  test_transition_elements();
  test_sae_handshake_with_pmf();
  test_psk_station_on_transition();
  test_sae_admission();
  test_sae_needs_fresh_exchange();
  test_pmf_required();
  test_configurations_refused();
  test_group_rekey_with_own_supplicant();
  test_group_rekey_with_pmf();
  test_group_rekey_timeout();
  test_group_rekey_station_leaving();
  test_group_rekey_joining_station();
  test_begin_needs_every_callback();
  test_admit_malformed_elements();
  test_signed_key_information();
  test_cut_answers();
  test_signed_message2_key_data();
  test_pairwise_key_not_in();
  test_message1_is_repeated_as_it_was();
  test_new_group_keys_are_drawn();
  test_removing_one_of_two_stations();
  test_works_without_sequences();
  FINISH
}
