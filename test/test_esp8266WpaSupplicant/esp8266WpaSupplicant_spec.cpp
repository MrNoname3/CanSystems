#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266WpaSupplicant.hpp"

// The authenticator side is built here from the same primitives, so these cases check the
// handshake logic: what is accepted, what is answered and what gets installed. Interoperability
// with real APs is checked on the device.

namespace {

  namespace Crypto = Esp8266Wpa::Crypto;
  namespace Ie = Esp8266Wpa::Ie;
  using Esp8266Wpa::Supplicant;
  using Bytes = std::vector<uint8_t>;

  const uint8_t staAddress[6] = { 0x40, 0xf5, 0x20, 0x33, 0x76, 0x5d };
  const uint8_t apAddress[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
  const uint8_t otherAddress[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x56 };

  // --- What the supplicant did -----------------------------------------------------------
  struct Record {
    std::vector<Bytes> sent;
    std::vector<bool> sentInstallAfter;
    std::vector<bool> sentProtected;
    int32_t pairwiseInstalls = 0;
    Bytes tk;
    int32_t groupInstalls = 0;
    Bytes gtk;
    uint8_t gtkId = 0U;
    bool gtkTx = false;
    Bytes rsc;
    int32_t igtkInstalls = 0;
    uint16_t igtkId = 0U;
    Bytes ipn;
    int32_t completions = 0;
    int32_t deauths = 0;
    uint16_t reason = 0U;
    int32_t transitionDisables = 0;
    uint8_t transitionBitmap = 0U;
  };
  Record record;

  bool onSend(void*, const uint8_t* frame, size_t length, bool installAfter, bool protect) {
    record.sent.emplace_back(frame, frame + length);
    record.sentInstallAfter.push_back(installAfter);
    record.sentProtected.push_back(protect);
    return true;
  }
  // The installation that fails: 1 the PTK's, 2 the GTK's, 3 the IGTK's.
  uint8_t refusedInstall = 0U;
  bool onPairwise(void*, const uint8_t tk[16]) {
    if(refusedInstall == 1U) { return false; }
    record.pairwiseInstalls++;
    record.tk.assign(tk, tk + 16);
    return true;
  }
  bool onGroup(void*, uint8_t, uint8_t keyId, bool tx, const uint8_t* key, size_t length, const uint8_t rsc[6]) {
    if(refusedInstall == 2U) { return false; }
    record.groupInstalls++;
    record.gtkTx = tx;
    record.gtk.assign(key, key + length);
    record.gtkId = keyId;
    record.rsc.assign(rsc, rsc + 6);
    return true;
  }
  bool onIgtk(void*, uint16_t keyId, const uint8_t ipn[6], const uint8_t igtk[16]) {
    if(refusedInstall == 3U) { return false; }
    record.igtkInstalls++;
    record.igtkId = keyId;
    record.ipn.assign(ipn, ipn + 6);
    (void)igtk;
    return true;
  }
  void onCompleted(void*) {
    record.completions++;
  }
  void onDeauth(void*, uint16_t reason) {
    record.deauths++;
    record.reason = reason;
  }
  void onTransition(void*, uint8_t bitmap) {
    record.transitionDisables++;
    record.transitionBitmap = bitmap;
  }
  uint8_t randomByte = 0x40U;
  void onRandom(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) { out[i] = randomByte++; }
  }

  Supplicant::Callbacks callbacks() {
    Supplicant::Callbacks c;
    c.send = onSend;
    c.installPairwise = onPairwise;
    c.installGroup = onGroup;
    c.installIntegrityGroup = onIgtk;
    c.completed = onCompleted;
    c.deauthenticate = onDeauth;
    c.transitionDisable = onTransition;
    c.random = onRandom;
    return c;
  }

  // --- A minimal authenticator -----------------------------------------------------------
  struct Authenticator {
    uint8_t akm = Ie::akmPsk;
    bool pmf = false;
    uint8_t groupCipher = Ie::cipherCcmp;
    uint8_t pmk[32];
    uint8_t anonce[32];
    uint64_t counter = 1U;
    uint8_t kck[16]{};
    uint8_t kek[16]{};
    uint8_t tk[16]{};
    Bytes rsn;
    Bytes rsnx;
    Bytes ownRsn;
    Bytes gtk = Bytes(16U, 0x77U);
    Bytes igtk = Bytes(16U, 0x99U);

    Authenticator() {
      memset(pmk, 0x5a, sizeof(pmk));
      for(size_t i = 0U; i < sizeof(anonce); i++) { anonce[i] = static_cast<uint8_t>(0xa0U + i); }
    }

    uint16_t version() const {
      return (akm == Ie::akmSae) ? 0U : ((akm == Ie::akmPskSha256) ? 3U : 2U);
    }

    void setupElements() {
      Ie::RsnSelection ap;
      ap.akm = akm;
      ap.groupCipher = groupCipher;
      ap.capabilities = pmf ? Ie::capabilityMfpc : 0U;
      uint8_t buf[64];
      rsn.assign(buf, buf + Ie::buildRsn(ap, buf, sizeof(buf)));
      Ie::RsnSelection sta = ap;
      ownRsn.assign(buf, buf + Ie::buildRsn(sta, buf, sizeof(buf)));
      if(akm == Ie::akmSae) {
        rsnx.assign(buf, buf + Ie::buildRsnxH2e(buf, sizeof(buf)));
      }
    }

    Supplicant::Association association() const {
      Supplicant::Association a;
      memcpy(a.ownAddress, staAddress, 6U);
      memcpy(a.apAddress, apAddress, 6U);
      a.akm = akm;
      a.groupCipher = groupCipher;
      a.pmf = pmf;
      memcpy(a.pmk, pmk, sizeof(pmk));
      a.ownRsn = ownRsn.data();
      a.ownRsnLength = ownRsn.size();
      if(!rsnx.empty()) {
        a.ownRsnx = rsnx.data();
        a.ownRsnxLength = rsnx.size();
      }
      Supplicant::apElementsDigest(rsn.data(), rsn.size(), rsnx.empty() ? nullptr : rsnx.data(), rsnx.size(), a.apElements);
      return a;
    }

    Bytes frame(uint16_t info, const uint8_t* nonce, const Bytes& keyData, uint64_t replay) const {
      Bytes f(4U + 95U + keyData.size(), 0U);
      f[0] = 2U;
      f[1] = 3U;
      f[2] = static_cast<uint8_t>((95U + keyData.size()) >> 8);
      f[3] = static_cast<uint8_t>(95U + keyData.size());
      uint8_t* k = f.data() + 4;
      k[0] = 2U;
      k[1] = static_cast<uint8_t>(info >> 8);
      k[2] = static_cast<uint8_t>(info);
      k[4] = 16U;
      for(size_t i = 0U; i < 8U; i++) { k[5U + i] = static_cast<uint8_t>(replay >> (56U - 8U * i)); }
      if(nonce != nullptr) { memcpy(k + 13, nonce, 32U); }
      k[93] = static_cast<uint8_t>(keyData.size() >> 8);
      k[94] = static_cast<uint8_t>(keyData.size());
      if(!keyData.empty()) { memcpy(k + 95, keyData.data(), keyData.size()); }
      return f;
    }

    void sign(Bytes& f) const {
      uint8_t* mic = f.data() + 4 + 77;
      memset(mic, 0, 16U);
      const Crypto::Chunk chunk = { f.data(), f.size() };
      if(akm == Ie::akmPsk) {
        uint8_t full[20];
        Crypto::hmacSha1(kck, 16U, &chunk, 1U, full);
        memcpy(mic, full, 16U);
      } else {
        Crypto::aesCmac128(kck, &chunk, 1U, mic);
      }
    }

    bool micValid(const Bytes& sent) const {
      Bytes copy = sent;
      sign(copy);
      return memcmp(copy.data() + 81, sent.data() + 81, 16U) == 0;
    }

    Bytes message1() {
      return frame(static_cast<uint16_t>(version() | 0x0008U | 0x0080U), anonce, Bytes(), counter++);
    }

    // Derives the PTK from the SNonce of a message 2.
    void derive(const Bytes& message2) {
      const uint8_t* snonce = message2.data() + 4 + 13;
      uint8_t data[76];
      const bool staLower = memcmp(staAddress, apAddress, 6U) < 0;
      memcpy(data, staLower ? staAddress : apAddress, 6U);
      memcpy(data + 6, staLower ? apAddress : staAddress, 6U);
      const bool sLower = memcmp(snonce, anonce, 32U) < 0;
      memcpy(data + 12, sLower ? snonce : anonce, 32U);
      memcpy(data + 44, sLower ? anonce : snonce, 32U);
      uint8_t keys[48];
      if(akm == Ie::akmPsk) {
        Crypto::prfSha1(pmk, 32U, "Pairwise key expansion", data, sizeof(data), keys, sizeof(keys));
      } else {
        Crypto::kdfSha256(pmk, 32U, "Pairwise key expansion", data, sizeof(data), keys, sizeof(keys));
      }
      memcpy(kck, keys, 16U);
      memcpy(kek, keys + 16, 16U);
      memcpy(tk, keys + 32, 16U);
    }

    static void addKde(Bytes& out, const uint8_t oui[3], uint8_t type, const Bytes& body) {
      out.push_back(0xddU);
      out.push_back(static_cast<uint8_t>(4U + body.size()));
      out.insert(out.end(), oui, oui + 3);
      out.push_back(type);
      out.insert(out.end(), body.begin(), body.end());
    }

    Bytes gtkKde(uint8_t keyId, bool tx = false) const {
      Bytes body = { static_cast<uint8_t>((keyId & 3U) | (tx ? 4U : 0U)), 0U };
      body.insert(body.end(), gtk.begin(), gtk.end());
      Bytes out;
      const uint8_t oui[3] = { 0x00, 0x0f, 0xac };
      addKde(out, oui, 1U, body);
      return out;
    }

    Bytes igtkKde(uint8_t keyId = 4U) const {
      Bytes body = { keyId, 0U, 7U, 0U, 0U, 0U, 0U, 0U };
      body.insert(body.end(), igtk.begin(), igtk.end());
      Bytes out;
      const uint8_t oui[3] = { 0x00, 0x0f, 0xac };
      addKde(out, oui, 9U, body);
      return out;
    }

    Bytes wrap(Bytes plain) const {
      if((plain.size() % 8U) != 0U || plain.size() < 16U) {
        plain.push_back(0xddU);
        while((plain.size() % 8U) != 0U || plain.size() < 16U) { plain.push_back(0U); }
      }
      Bytes out(plain.size() + 8U);
      (void)Crypto::aesKeyWrap(kek, plain.data(), plain.size(), out.data());
      return out;
    }

    Bytes defaultKeyData() const {
      Bytes kd = rsn;
      kd.insert(kd.end(), rsnx.begin(), rsnx.end());
      const Bytes g = gtkKde(1U);
      kd.insert(kd.end(), g.begin(), g.end());
      if(pmf) {
        const Bytes i = igtkKde();
        kd.insert(kd.end(), i.begin(), i.end());
      }
      return kd;
    }

    Bytes message3(const Bytes& keyData) {
      Bytes f = frame(static_cast<uint16_t>(version() | 0x0008U | 0x0040U | 0x0080U | 0x0100U | 0x0200U | 0x1000U), anonce, wrap(keyData), counter++);
      f[4 + 61] = 0x2aU;                            // RSC low octet
      sign(f);
      return f;
    }

    Bytes message3() {
      return message3(defaultKeyData());
    }

    Bytes group1(const Bytes& keyData) {
      Bytes f = frame(static_cast<uint16_t>(version() | 0x0010U | 0x0080U | 0x0100U | 0x0200U | 0x1000U), nullptr, wrap(keyData), counter++);
      sign(f);
      return f;
    }
  };

  Supplicant::Outcome deliver(Supplicant& s, Bytes f, bool wasProtected = false, const uint8_t* from = apAddress) {
    return s.receive(from, f.data(), f.size(), wasProtected);
  }

  // Runs messages 1 to 4 and the transmit confirmation.
  bool handshake(Supplicant& s, Authenticator& a) {
    if(deliver(s, a.message1()) != Supplicant::Outcome::Answered) { return false; }
    a.derive(record.sent.back());
    if(!a.micValid(record.sent.back())) { return false; }
    if(deliver(s, a.message3()) != Supplicant::Outcome::Answered) { return false; }
    if(!a.micValid(record.sent.back())) { return false; }
    s.transmitted();
    return s.isCompleted();
  }

  void fresh() {
    record = Record();
    refusedInstall = 0U;
  }

  // Starts an association and answers message 1, so that the AP can sign what comes next.
  bool begun(Supplicant& s, Authenticator& a) {
    fresh();
    a.setupElements();
    if(!s.begin(a.association()) || (deliver(s, a.message1()) != Supplicant::Outcome::Answered)) { return false; }
    a.derive(record.sent.back());
    record.sent.clear();
    return true;
  }

  bool nothingInstalled() {
    return (record.pairwiseInstalls == 0) && (record.groupInstalls == 0) && (record.igtkInstalls == 0) && (record.completions == 0);
  }

  const uint8_t ieee[3] = { 0x00, 0x0f, 0xac };
  constexpr size_t offInfoLow = 4U + 2U;
  constexpr size_t offKeyData = 4U + 95U;

}  // namespace

bool test_psk_handshake_installs_keys() {
  IT("completes a WPA2-PSK handshake and installs the PTK and GTK after message 4 left");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  const Bytes& m2 = record.sent.back();
  IS_EQUAL(m2[4 + 2] & 0x07U, 2U);
  IS_EQUAL(memcmp(m2.data() + 4 + 95, a.ownRsn.data(), a.ownRsn.size()), 0);
  a.derive(m2);
  IS_TRUE(a.micValid(m2));
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  IS_TRUE(record.sentInstallAfter.back());
  IS_EQUAL(record.pairwiseInstalls, 0);
  IS_TRUE(a.micValid(record.sent.back()));
  s.transmitted();
  IS_EQUAL(record.pairwiseInstalls, 1);
  IS_EQUAL(memcmp(record.tk.data(), a.tk, 16U), 0);
  IS_EQUAL(record.groupInstalls, 1);
  IS_TRUE(record.gtk == a.gtk);
  IS_EQUAL(record.gtkId, 1U);
  IS_EQUAL(record.rsc[0], 0x2aU);
  IS_EQUAL(record.completions, 1);
  IS_EQUAL(record.deauths, 0);
  END_IT
}

bool test_sae_handshake_with_pmf() {
  IT("completes an SAE handshake with AES-CMAC MICs, RSNXE and the IGTK under PMF");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  const Bytes& m2 = record.sent[0];
  IS_EQUAL(m2[4 + 2] & 0x07U, 0U);
  IS_EQUAL(memcmp(m2.data() + 4 + 95 + a.ownRsn.size(), a.rsnx.data(), a.rsnx.size()), 0);
  IS_EQUAL(record.igtkInstalls, 1);
  IS_EQUAL(record.igtkId, 4U);
  IS_EQUAL(record.ipn[0], 7U);
  END_IT
}

bool test_psk_sha256_handshake() {
  IT("completes a PSK-SHA256 handshake with descriptor version 3");
  fresh();
  Authenticator a;
  a.akm = Ie::akmPskSha256;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  IS_EQUAL(record.sent[0][4 + 2] & 0x07U, 3U);
  END_IT
}

bool test_message3_without_message1_is_ignored() {
  IT("ignores a message 3 that no message 1 preceded and installs nothing");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  memset(a.kck, 0, 16U);                            // an attacker without the PTK: all-zero keys
  memset(a.kek, 0, 16U);
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Ignored);
  s.transmitted();
  IS_EQUAL(record.pairwiseInstalls, 0);
  IS_EQUAL(record.sent.size(), 0U);
  END_IT
}

bool test_message3_with_other_anonce_fails() {
  IT("tears the association down when message 3 carries another ANonce than message 1");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  Bytes m3 = a.message3();
  m3[4 + 13] ^= 0x01U;
  a.sign(m3);
  IS_TRUE(deliver(s, m3) == Supplicant::Outcome::Failed);
  IS_EQUAL(record.pairwiseInstalls, 0);
  END_IT
}

bool test_message3_rsn_mismatch_fails() {
  IT("tears the association down with reason 17 when message 3 shows another RSN element");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  // The beacon showed SAE only; message 3 claims PSK as well, as a downgrade would.
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  Bytes kd = a.defaultKeyData();
  kd[2 + 2 + 4 + 2 + 4 + 2 + 3] = Ie::akmPsk;
  IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Failed);
  IS_EQUAL(record.reason, 17U);
  IS_EQUAL(record.pairwiseInstalls, 0);
  END_IT
}

bool test_message3_missing_rsnx_fails() {
  IT("tears the association down when message 3 leaves out the RSNXE the AP advertised");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  const Bytes saved = a.rsnx;
  a.rsnx.clear();
  const Bytes kd = a.defaultKeyData();
  a.rsnx = saved;
  IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Failed);
  IS_EQUAL(record.reason, 17U);
  END_IT
}

bool test_pmf_requires_igtk() {
  IT("tears the association down when a PMF message 3 has no IGTK");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  a.pmf = false;
  const Bytes kd = a.defaultKeyData();
  a.pmf = true;
  IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Failed);
  END_IT
}

bool test_retransmitted_message3_does_not_reinstall() {
  IT("answers a retransmitted message 3 again without installing any key a second time");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  IS_FALSE(record.sentInstallAfter.back());
  s.transmitted();
  IS_EQUAL(record.pairwiseInstalls, 1);
  IS_EQUAL(record.groupInstalls, 1);
  IS_EQUAL(record.completions, 1);
  END_IT
}

bool test_replayed_frame_is_ignored() {
  IT("ignores a message 3 whose replay counter was already used");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  const Bytes m3 = a.message3();
  IS_TRUE(deliver(s, m3) == Supplicant::Outcome::Answered);
  const size_t before = record.sent.size();
  IS_TRUE(deliver(s, m3) == Supplicant::Outcome::Ignored);
  IS_EQUAL(record.sent.size(), before);
  END_IT
}

bool test_forged_mic_does_not_advance_replay_counter() {
  IT("ignores a forged frame and still accepts the genuine one behind it");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  const uint64_t genuineCounter = a.counter;
  a.counter = 1000U;
  Bytes forged = a.message3();
  forged[4 + 81] ^= 0x01U;
  IS_TRUE(deliver(s, forged) == Supplicant::Outcome::Ignored);
  a.counter = genuineCounter;
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  END_IT
}

bool test_wrong_descriptor_version_is_ignored() {
  IT("ignores frames whose descriptor version does not fit the AKM");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  Bytes m1 = a.message1();
  m1[4 + 2] = static_cast<uint8_t>((m1[4 + 2] & ~0x07U) | 0x02U);
  IS_TRUE(deliver(s, m1) == Supplicant::Outcome::Ignored);
  END_IT
}

bool test_frames_from_another_address_are_ignored() {
  IT("ignores EAPOL frames that do not come from the AP");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1(), false, otherAddress) == Supplicant::Outcome::Ignored);
  END_IT
}

bool test_plaintext_message1_after_pmf_install_is_ignored() {
  IT("ignores an unprotected message 1 once the PTK is in use under PMF, and rekeys on a protected one");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  IS_TRUE(deliver(s, a.message1(), false) == Supplicant::Outcome::Ignored);
  a.anonce[0] ^= 0xffU;
  IS_TRUE(deliver(s, a.message1(), true) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  IS_TRUE(deliver(s, a.message3(), true) == Supplicant::Outcome::Answered);
  s.transmitted();
  IS_EQUAL(record.pairwiseInstalls, 2);
  IS_EQUAL(memcmp(record.tk.data(), a.tk, 16U), 0);
  END_IT
}

bool test_answers_go_as_the_request_came() {
  IT("answers in the clear until the keys are in and to a repeated message 3, and encrypted in a rekey");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  IS_TRUE(record.sentProtected == std::vector<bool>({ false, false, false }));
  IS_TRUE(deliver(s, a.group1(a.gtkKde(2U)), true) == Supplicant::Outcome::Answered);
  IS_TRUE(record.sentProtected.back());
  a.anonce[0] ^= 0xffU;
  IS_TRUE(deliver(s, a.message1(), true) == Supplicant::Outcome::Answered);
  IS_TRUE(record.sentProtected.back());
  a.derive(record.sent.back());
  IS_TRUE(deliver(s, a.message3(), true) == Supplicant::Outcome::Answered);
  IS_TRUE(record.sentProtected.back());
  IS_TRUE(record.sentInstallAfter.back());
  END_IT
}

bool test_group_rekey_installs_new_gtk_once() {
  IT("installs a new GTK from a group message and does not reinstall the same one");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  a.gtk = Bytes(16U, 0x31U);
  IS_TRUE(deliver(s, a.group1(a.gtkKde(2U))) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.groupInstalls, 2);
  IS_EQUAL(record.gtkId, 2U);
  const Bytes& reply = record.sent.back();
  IS_EQUAL(reply[4 + 2] & 0x30U, 0x10U);            // the key index of the request
  IS_TRUE(a.micValid(reply));
  IS_TRUE(deliver(s, a.group1(a.gtkKde(2U))) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.groupInstalls, 2);
  END_IT
}

bool test_earlier_group_keys_are_not_reinstalled() {
  IT("keeps the counters of a GTK and an IGTK the AP comes back to after another one");
  fresh();
  Authenticator a;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  const Bytes firstGtk = a.gtk;
  const Bytes firstIgtk = a.igtk;
  const Bytes other = Bytes(16U, 0x31U);
  a.gtk = other;
  a.igtk = other;
  Bytes keys = a.gtkKde(2U);
  Bytes integrity = a.igtkKde(5U);
  keys.insert(keys.end(), integrity.begin(), integrity.end());
  IS_TRUE(deliver(s, a.group1(keys), true) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.groupInstalls, 2);
  IS_EQUAL(record.igtkInstalls, 2);
  a.gtk = firstGtk;
  a.igtk = firstIgtk;
  keys = a.gtkKde(1U);
  integrity = a.igtkKde(4U);
  keys.insert(keys.end(), integrity.begin(), integrity.end());
  IS_TRUE(deliver(s, a.group1(keys), true) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.groupInstalls, 2);
  IS_EQUAL(record.igtkInstalls, 2);
  END_IT
}

bool test_igtk_without_pmf_is_ignored() {
  IT("takes the GTK of a group message that also carries an IGTK nobody asked for");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  a.gtk = Bytes(16U, 0x31U);
  Bytes keys = a.gtkKde(2U);
  const Bytes integrity = a.igtkKde();
  keys.insert(keys.end(), integrity.begin(), integrity.end());
  IS_TRUE(deliver(s, a.group1(keys)) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.groupInstalls, 2);
  IS_EQUAL(record.igtkInstalls, 0);
  IS_EQUAL(record.deauths, 0);
  END_IT
}

bool test_group_tx_bit_ignored() {
  IT("installs a GTK as receive-only even when the AP sets its Tx bit");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  a.gtk = Bytes(16U, 0x52U);
  IS_TRUE(deliver(s, a.group1(a.gtkKde(2U, true))) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.groupInstalls, 2);
  IS_FALSE(record.gtkTx);
  END_IT
}

bool test_group_message_before_completion_is_ignored() {
  IT("ignores a group message before the 4-way handshake finished");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  IS_TRUE(deliver(s, a.group1(a.gtkKde(1U))) == Supplicant::Outcome::Ignored);
  IS_EQUAL(record.groupInstalls, 0);
  END_IT
}

bool test_transition_disable_is_reported_after_completion() {
  IT("reports a Transition Disable KDE once the handshake completed");
  fresh();
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  Bytes kd = a.defaultKeyData();
  const uint8_t wfa[3] = { 0x50, 0x6f, 0x9a };
  Authenticator::addKde(kd, wfa, 0x20U, Bytes{ 0x01U });
  IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Answered);
  IS_EQUAL(record.transitionDisables, 0);
  s.transmitted();
  IS_EQUAL(record.transitionDisables, 1);
  IS_EQUAL(record.transitionBitmap, 1U);
  END_IT
}

bool test_transition_disable_needs_sae() {
  IT("ignores a Transition Disable KDE on a WPA2 connection, which it would lock out");
  for(const uint8_t akm : { Ie::akmPsk, Ie::akmPskSha256 }) {
    fresh();
    Authenticator a;
    a.akm = akm;
    a.setupElements();
    Supplicant s(callbacks());
    IS_TRUE(s.begin(a.association()));
    IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
    a.derive(record.sent.back());
    Bytes kd = a.defaultKeyData();
    const uint8_t wfa[3] = { 0x50, 0x6f, 0x9a };
    Authenticator::addKde(kd, wfa, 0x20U, Bytes{ 0x01U });
    IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Answered);
    s.transmitted();
    IS_EQUAL(record.completions, 1);
    IS_EQUAL(record.transitionDisables, 0);
  }
  END_IT
}

bool test_tkip_group_swaps_michael_keys() {
  IT("installs a TKIP group key with its two Michael keys swapped");
  fresh();
  Authenticator a;
  a.groupCipher = Ie::cipherTkip;
  a.setupElements();
  a.gtk.resize(32U);
  for(size_t i = 0U; i < 32U; i++) { a.gtk[i] = static_cast<uint8_t>(i); }
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  IS_EQUAL(record.gtk.size(), 32U);
  IS_EQUAL(record.gtk[16], 24U);
  IS_EQUAL(record.gtk[24], 16U);
  END_IT
}

bool test_bad_key_wrap_is_ignored() {
  IT("ignores a message 3 whose key data does not unwrap");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  Bytes m3 = a.message3();
  m3[4 + 95 + 3] ^= 0x01U;
  a.sign(m3);
  IS_TRUE(deliver(s, m3) == Supplicant::Outcome::Ignored);
  IS_EQUAL(record.pairwiseInstalls, 0);
  END_IT
}

bool test_reset_wipes_state() {
  IT("ignores everything after reset until the next association begins");
  fresh();
  Authenticator a;
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  s.reset();
  IS_FALSE(s.isCompleted());
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Ignored);
  END_IT
}

bool test_begin_refuses() {
  IT("does not begin with an unknown AKM or group cipher, without its elements or without a callback");
  fresh();
  Authenticator a;
  a.setupElements();
  const Bytes long_(Supplicant::maxOwnElementsLength + 1U, 0U);
  for(uint8_t i = 0U; i < 8U; i++) {
    Supplicant::Association association = a.association();
    Supplicant::Callbacks c = callbacks();
    if(i == 0U) { association.akm = 1U; }          // 802.1X
    if(i == 1U) { association.groupCipher = 5U; }  // WEP-104
    if(i == 2U) { association.ownRsn = nullptr; }
    if(i == 3U) {
      association.ownRsn = long_.data();
      association.ownRsnLength = long_.size();
    }
    if(i == 4U) { c.send = nullptr; }
    if(i == 5U) { c.random = nullptr; }
    if(i == 6U) { c.installPairwise = nullptr; }
    if(i == 7U) { c.installGroup = nullptr; }
    Supplicant s(c);
    IS_FALSE(s.begin(association));
    IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Ignored);
  }
  END_IT
}

bool test_idle_has_no_ap() {
  IT("takes no frame while idle, not even from the all-zero address its cleared state holds");
  fresh();
  const uint8_t zero[6] = { 0U };
  for(const uint8_t akm : { Ie::akmPsk, Ie::akmPskSha256, Ie::akmSae }) {
    Authenticator a;
    a.akm = akm;
    Supplicant s(callbacks());
    IS_TRUE(deliver(s, a.message1(), false, zero) == Supplicant::Outcome::Ignored);
  }
  IS_TRUE(record.sent.empty());
  END_IT
}

bool test_cut_frames() {
  IT("ignores every frame that is cut short, whether its length fields say so or not");
  Authenticator a;
  Supplicant s(callbacks());
  IS_TRUE(begun(s, a));
  const Bytes m3 = a.message3();
  for(const Bytes& whole : { a.message1(), m3 }) {
    for(size_t length = 0U; length < whole.size(); length++) {
      Bytes cut(whole.begin(), whole.begin() + static_cast<Bytes::difference_type>(length));
      IS_TRUE(deliver(s, cut) == Supplicant::Outcome::Ignored);
      if(length < 4U) { continue; }
      cut[2] = static_cast<uint8_t>((length - 4U) >> 8);   // the body as long as what is left
      cut[3] = static_cast<uint8_t>(length - 4U);
      if(length == offKeyData) { continue; }               // of a message 1 that is all of it
      IS_TRUE(deliver(s, cut) == Supplicant::Outcome::Ignored);
    }
  }
  IS_TRUE(record.sent.empty());
  IS_EQUAL(record.deauths, 0);
  for(const size_t at : { size_t{ 1U }, size_t{ 4U } }) {  // the packet type and the descriptor
    Bytes other = m3;
    other[at] ^= 0x01U;
    a.sign(other);
    IS_TRUE(deliver(s, other) == Supplicant::Outcome::Ignored);
  }
  Bytes padded = m3;                                       // what follows the body is not part of it
  padded.insert(padded.end(), { 1U, 2U, 3U });
  IS_TRUE(deliver(s, padded) == Supplicant::Outcome::Answered);
  END_IT
}

bool test_message1_key_information() {
  IT("answers a message 1 only with the key information of one");
  Authenticator a;
  fresh();
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  const Bytes m1 = a.message1();
  bool right = true;
  for(uint32_t info = 0U; info < 0x10000U; info++) {
    if((info & 0x0100U) != 0U) { continue; }               // with a MIC it is not a message 1
    Bytes f = m1;
    f[offInfoLow - 1U] = static_cast<uint8_t>(info >> 8);
    f[offInfoLow] = static_cast<uint8_t>(info);
    // Version 2, pairwise, key index 0, ACK; no error, request, encryption or SMK.
    const bool expected = ((info & 0x3c3fU & ~0x0200U) == 0x000aU) && ((info & 0x0080U) != 0U);
    right = right && ((deliver(s, f) == Supplicant::Outcome::Answered) == expected);
  }
  IS_TRUE(right);
  IS_TRUE(nothingInstalled());
  END_IT
}

bool test_signed_message3_key_information() {
  IT("installs nothing from a validly signed message 3 with a key information bit turned over");
  for(uint8_t bit = 0U; bit < 16U; bit++) {
    Authenticator a;
    Supplicant s(callbacks());
    IS_TRUE(begun(s, a));
    Bytes f = a.message3();
    f[(bit < 8U) ? offInfoLow : (offInfoLow - 1U)] ^= static_cast<uint8_t>(1U << (bit % 8U));
    a.sign(f);
    const Supplicant::Outcome outcome = deliver(s, f);
    s.transmitted();
    const bool harmless = (bit == 9U) || (bit >= 14U);     // Secure, and two reserved bits
    IS_EQUAL(outcome == Supplicant::Outcome::Answered, harmless);
    IS_EQUAL(nothingInstalled(), !harmless);
    IS_EQUAL(s.isCompleted(), harmless);
  }
  END_IT
}

bool test_signed_message3_contents() {
  IT("installs nothing from a validly signed message 3 whose contents are wrong");
  for(uint8_t i = 0U; i < 11U; i++) {
    Authenticator a;
    a.akm = Ie::akmSae;
    a.pmf = true;
    Supplicant s(callbacks());
    IS_TRUE(begun(s, a));
    Bytes kd = a.rsn;
    if(i == 0U) { kd.clear(); }                            // no RSN element
    kd.insert(kd.end(), a.rsnx.begin(), a.rsnx.end());
    Bytes gtk = a.gtkKde((i == 1U) ? 0U : 1U);             // the pairwise key's ID
    if(i == 2U) { gtk.clear(); }
    if((i == 3U) || (i == 4U)) {
      Authenticator other = a;
      other.gtk = Bytes((i == 3U) ? 15U : 32U, 0x77U);     // a TKIP key's length
      gtk = other.gtkKde(1U);
    }
    Bytes igtk = a.igtkKde((i == 5U) ? 3U : ((i == 6U) ? 6U : 4U));
    if(i == 7U) {
      igtk.clear();
      Authenticator::addKde(igtk, ieee, 9U, Bytes(23U, 0x04U));
    }
    if(i == 8U) { igtk[2U + 4U + 1U] = 0x01U; }            // key ID 0x0104
    kd.insert(kd.end(), gtk.begin(), gtk.end());
    kd.insert(kd.end(), igtk.begin(), igtk.end());
    Bytes f = a.message3(kd);
    if(i == 9U) { f[4U + 4U] = 32U; }                      // key length
    if(i == 10U) { f[4U + 3U] = 1U; }
    a.sign(f);
    (void)deliver(s, f);
    s.transmitted();
    IS_FALSE(s.isCompleted());
    IS_EQUAL(record.completions, 0);
    IS_EQUAL(record.deauths, 1);
    if((i != 1U) && (i != 5U) && (i != 6U) && (i != 8U)) { IS_TRUE(nothingInstalled()); }
    IS_TRUE((record.groupInstalls == 0) || (i != 1U));
    IS_EQUAL(record.igtkInstalls, (i == 1U) ? 1 : 0);
  }
  END_IT
}

bool test_igtk_id_with_spurious_bits() {
  IT("takes the IGTK of an AP that sets high bits of its key ID");
  Authenticator a;
  a.akm = Ie::akmSae;
  a.pmf = true;
  Supplicant s(callbacks());
  IS_TRUE(begun(s, a));
  Bytes kd = a.rsn;
  kd.insert(kd.end(), a.rsnx.begin(), a.rsnx.end());
  const Bytes gtk = a.gtkKde(1U);
  kd.insert(kd.end(), gtk.begin(), gtk.end());
  Bytes igtk = a.igtkKde(5U);
  igtk[2U + 4U + 1U] = 0x10U;
  kd.insert(kd.end(), igtk.begin(), igtk.end());
  IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Answered);
  s.transmitted();
  IS_TRUE(s.isCompleted());
  IS_EQUAL(record.igtkId, 5U);
  END_IT
}

bool test_signed_wrap_lengths() {
  IT("ignores a validly signed message 3 whose key data has a length no key wrap has");
  Authenticator a;
  Supplicant s(callbacks());
  IS_TRUE(begun(s, a));
  const Bytes whole = a.message3();
  for(size_t length = 0U; length < whole.size() - offKeyData; length++) {
    Bytes f(whole.begin(), whole.begin() + static_cast<Bytes::difference_type>(offKeyData + length));
    f[3] = static_cast<uint8_t>(95U + length);
    f[4U + 94U] = static_cast<uint8_t>(length);
    a.sign(f);
    f[4U + 12U] = static_cast<uint8_t>(a.counter);         // each newer than the last
    a.counter++;
    a.sign(f);
    IS_TRUE(deliver(s, f) == Supplicant::Outcome::Ignored);
  }
  Bytes kd = a.defaultKeyData();
  kd.resize(1024U, 0U);                                    // more than a handshake's key data
  IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Ignored);
  IS_TRUE(nothingInstalled());
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  END_IT
}

bool test_forged_mic_after_completion() {
  IT("drops frames with a wrong MIC once its keys are in, also a group key's");
  Authenticator a;
  fresh();
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  IS_TRUE(handshake(s, a));
  record.sent.clear();
  a.gtk = Bytes(16U, 0x31U);
  for(Bytes f : { a.message3(), a.group1(a.gtkKde(2U)) }) {
    f[4U + 77U] ^= 0x01U;
    IS_TRUE(deliver(s, f, true) == Supplicant::Outcome::Ignored);
  }
  IS_TRUE(record.sent.empty());
  IS_EQUAL(record.groupInstalls, 1);
  IS_TRUE(s.isCompleted());
  END_IT
}

bool test_signed_group_message() {
  IT("takes no validly signed group message that is not one, and ends the association on a bad key");
  for(uint8_t i = 0U; i < 21U; i++) {
    Authenticator a;
    a.pmf = true;
    fresh();
    a.setupElements();
    Supplicant s(callbacks());
    IS_TRUE(s.begin(a.association()));
    IS_TRUE(handshake(s, a));
    record.sent.clear();
    a.gtk = Bytes(16U, 0x31U);
    a.igtk = Bytes(16U, 0x32U);
    Bytes keys = a.gtkKde(2U);
    if(i == 16U) { keys = a.rsn; }                         // no key at all
    if(i == 17U) { keys = a.gtkKde(0U); }
    if(i == 18U) { keys = a.igtkKde(3U); }
    if(i == 19U) { keys = a.igtkKde(5U); }                 // an IGTK on its own is a rekey too
    Bytes f = a.group1(keys);
    if(i < 16U) { f[(i < 8U) ? offInfoLow : (offInfoLow - 1U)] ^= static_cast<uint8_t>(1U << (i % 8U)); }
    a.sign(f);
    const Supplicant::Outcome outcome = deliver(s, f, true);
    // The key index (bits 4 and 5) is only echoed; bit 6 and the top three do not matter here.
    const bool taken = (i == 4U) || (i == 5U) || (i == 6U) || (i == 14U) || (i == 15U) || (i >= 19U);
    IS_EQUAL(outcome == Supplicant::Outcome::Answered, taken);
    IS_EQUAL(record.groupInstalls + record.igtkInstalls, taken ? 3 : 2);
    IS_EQUAL(record.sent.size(), taken ? 1U : 0U);
  }
  END_IT
}

bool test_failed_installations() {
  IT("ends the association when a key does not go in");
  for(uint8_t which = 1U; which <= 4U; which++) {
    Authenticator a;
    a.akm = Ie::akmSae;
    a.pmf = true;
    Supplicant::Callbacks c = callbacks();
    if(which == 4U) { c.installIntegrityGroup = nullptr; }
    Supplicant s(c);
    IS_TRUE(begun(s, a));
    refusedInstall = which;
    IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
    s.transmitted();
    IS_FALSE(s.isCompleted());
    IS_EQUAL(record.completions, 0);
    IS_EQUAL(record.deauths, 1);
  }
  fresh();
  END_IT
}

bool test_optional_callbacks() {
  IT("completes and fails without the callbacks that only report, and reports no transition nobody asked for");
  Supplicant::Callbacks c = callbacks();
  c.completed = nullptr;
  c.deauthenticate = nullptr;
  c.transitionDisable = nullptr;
  for(const bool withKde : { false, true }) {
    Authenticator a;
    Supplicant s(c);
    IS_TRUE(begun(s, a));
    Bytes kd = a.defaultKeyData();
    const uint8_t wfa[3] = { 0x50, 0x6f, 0x9a };
    if(withKde) { Authenticator::addKde(kd, wfa, 0x20U, Bytes{ 0x01U }); }
    IS_TRUE(deliver(s, a.message3(kd)) == Supplicant::Outcome::Answered);
    s.transmitted();
    IS_TRUE(s.isCompleted());
    IS_TRUE(deliver(s, a.message3(a.rsn), true) == Supplicant::Outcome::Failed);
  }
  Authenticator a;
  Supplicant s(callbacks());
  IS_TRUE(begun(s, a));
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  s.transmitted();
  IS_TRUE(s.isCompleted());
  IS_EQUAL(record.transitionDisables, 0);
  END_IT
}

bool test_snonce_lifetime() {
  IT("keeps its SNonce while the AP repeats message 1 and draws a new one after a proven handshake");
  Authenticator a;
  a.counter = 0U;                                          // the first counter an AP may use
  fresh();
  a.setupElements();
  Supplicant s(callbacks());
  IS_TRUE(s.begin(a.association()));
  const auto snonce = []() -> Bytes {
    const Bytes& m2 = record.sent.back();
    return Bytes(m2.begin() + 4 + 13, m2.begin() + 4 + 13 + 32);
  };
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  const Bytes first = snonce();
  IS_TRUE(first != Bytes(32U, 0U));
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  IS_TRUE(snonce() == first);
  a.derive(record.sent.back());
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  s.transmitted();
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);   // no PMF: in the clear too
  IS_TRUE(snonce() != first);
  IS_TRUE(s.isCompleted());                                // the keys in use stay until message 3
  END_IT
}

bool test_message1_before_message4_left() {
  IT("keeps the keys of a message 3 when a message 1, which nobody signs, comes before message 4 has left");
  Authenticator a;
  Supplicant s(callbacks());
  IS_TRUE(begun(s, a));
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  const size_t sent = record.sent.size();
  a.anonce[0] ^= 0xffU;
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Ignored);
  IS_EQUAL(record.sent.size(), sent);
  s.transmitted();
  IS_TRUE(s.isCompleted());
  IS_EQUAL(memcmp(record.tk.data(), a.tk, 16U), 0);
  // The access point that did begin anew repeats it, and now gets its answer.
  IS_TRUE(deliver(s, a.message1()) == Supplicant::Outcome::Answered);
  a.derive(record.sent.back());
  IS_TRUE(deliver(s, a.message3()) == Supplicant::Outcome::Answered);
  s.transmitted();
  IS_TRUE(s.isCompleted());
  IS_EQUAL(record.pairwiseInstalls, 2);
  IS_EQUAL(memcmp(record.tk.data(), a.tk, 16U), 0);
  END_IT
}

int main() {
  SUITE("WifiSupplicant");
  test_psk_handshake_installs_keys();
  test_sae_handshake_with_pmf();
  test_psk_sha256_handshake();
  test_message3_without_message1_is_ignored();
  test_message3_with_other_anonce_fails();
  test_message3_rsn_mismatch_fails();
  test_message3_missing_rsnx_fails();
  test_pmf_requires_igtk();
  test_retransmitted_message3_does_not_reinstall();
  test_replayed_frame_is_ignored();
  test_forged_mic_does_not_advance_replay_counter();
  test_wrong_descriptor_version_is_ignored();
  test_frames_from_another_address_are_ignored();
  test_plaintext_message1_after_pmf_install_is_ignored();
  test_answers_go_as_the_request_came();
  test_group_rekey_installs_new_gtk_once();
  test_earlier_group_keys_are_not_reinstalled();
  test_igtk_without_pmf_is_ignored();
  test_group_tx_bit_ignored();
  test_group_message_before_completion_is_ignored();
  test_transition_disable_is_reported_after_completion();
  test_transition_disable_needs_sae();
  test_tkip_group_swaps_michael_keys();
  test_bad_key_wrap_is_ignored();
  test_reset_wipes_state();
  test_begin_refuses();
  test_idle_has_no_ap();
  test_cut_frames();
  test_message1_key_information();
  test_signed_message3_key_information();
  test_signed_message3_contents();
  test_igtk_id_with_spurious_bits();
  test_signed_wrap_lengths();
  test_forged_mic_after_completion();
  test_signed_group_message();
  test_failed_installations();
  test_optional_callbacks();
  test_snonce_lifetime();
  test_message1_before_message4_left();
  FINISH
}
