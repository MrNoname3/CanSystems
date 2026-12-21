#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "wifiSecurityCrypto.hpp"
#include "wifiSecuritySae.hpp"
#include "wifiSecuritySaeAuth.hpp"

namespace {

  namespace Crypto = WifiSecurity::Crypto;
  namespace Sae = WifiSecurity::Sae;
  using WifiSecurity::SaeAuth;
  using Bytes = std::vector<uint8_t>;

  std::vector<Bytes> sent;

  bool onSend(void*, const uint8_t* body, size_t length) {
    sent.emplace_back(body, body + length);
    return true;
  }

  uint32_t counter = 0U;
  void onRandom(uint8_t* out, size_t length) {
    size_t done = 0U;
    while(done < length) {
      uint8_t block[32];
      const uint8_t c[4] = { static_cast<uint8_t>(counter >> 24), static_cast<uint8_t>(counter >> 16), static_cast<uint8_t>(counter >> 8), static_cast<uint8_t>(counter) };
      counter++;
      const Crypto::Chunk chunk = { c, sizeof(c) };
      Crypto::hmacSha256(reinterpret_cast<const uint8_t*>("sae auth"), 8U, &chunk, 1U, block);
      const size_t take = ((length - done) < 32U) ? (length - done) : 32U;
      memcpy(out + done, block, take);
      done += take;
    }
  }

  SaeAuth::Callbacks callbacks() {
    SaeAuth::Callbacks c;
    c.send = onSend;
    c.random = onRandom;
    return c;
  }

  const uint8_t sta[6] = { 0x40, 0xf5, 0x20, 0x33, 0x76, 0x5d };
  const uint8_t ap[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

  void pwe(uint8_t out[Sae::pointLength]) {
    uint8_t pt[Sae::pointLength];
    (void)Sae::derivePt(reinterpret_cast<const uint8_t*>("sae-test"), 8U, reinterpret_cast<const uint8_t*>("correct horse"), 13U, nullptr, 0U, pt);
    (void)Sae::derivePweFromPt(pt, sta, ap, out);
  }

  void putLe16(Bytes& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xffU));
    b.push_back(static_cast<uint8_t>(v >> 8));
  }

  uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
  }

  // The AP side.
  struct Ap {
    Sae::Exchange exchange;
    uint8_t element[Sae::pointLength];
    Ap() {
      pwe(element);
      (void)exchange.makeCommit(element, onRandom);
    }
    Bytes commit(uint16_t status) const {
      Bytes b;
      putLe16(b, 3U);
      putLe16(b, 1U);
      putLe16(b, status);
      putLe16(b, 19U);
      b.insert(b.end(), exchange.ownScalar(), exchange.ownScalar() + 32);
      b.insert(b.end(), exchange.ownElement(), exchange.ownElement() + 64);
      return b;
    }
    // Takes the station's commit (scalar and element at the given offset).
    bool take(const Bytes& stationCommit, size_t offset) {
      return exchange.processPeerCommit(stationCommit.data() + offset, stationCommit.data() + offset + 32, nullptr, 0U);
    }
    Bytes confirm(uint16_t sc) const {
      Bytes b;
      putLe16(b, 3U);
      putLe16(b, 2U);
      putLe16(b, 0U);
      putLe16(b, sc);
      uint8_t c[32];
      exchange.makeConfirm(sc, c);
      b.insert(b.end(), c, c + 32);
      return b;
    }
  };

  SaeAuth::Outcome deliver(SaeAuth& auth, const Bytes& b) {
    return auth.receive(b.data(), b.size());
  }

}  // namespace

bool test_hunt_and_peck_exchange_completes() {
  IT("completes a hunting-and-pecking style exchange (status 0) with matching PMKs");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  const Bytes commit = sent.back();
  IS_EQUAL(commit.size(), 8U + 96U);
  IS_EQUAL(le16(commit.data() + 4), 0U);
  IS_EQUAL(le16(commit.data() + 6), 19U);
  Ap apSide;
  IS_TRUE(apSide.take(commit, 8U));
  IS_TRUE(deliver(auth, apSide.commit(0U)) == SaeAuth::Outcome::Sent);
  const Bytes confirm = sent.back();
  IS_EQUAL(le16(confirm.data() + 2), 2U);
  IS_EQUAL(le16(confirm.data() + 6), 1U);
  IS_TRUE(apSide.exchange.checkConfirm(1U, confirm.data() + 8));
  IS_TRUE(deliver(auth, apSide.confirm(1U)) == SaeAuth::Outcome::Accepted);
  IS_EQUAL(memcmp(auth.pmk(), apSide.exchange.pmk(), 32U), 0);
  IS_EQUAL(memcmp(auth.pmkid(), apSide.exchange.pmkid(), 16U), 0);
  END_IT
}

bool test_h2e_signals_status_126() {
  IT("sends hash-to-element commits with status 126 and accepts the AP's");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, true) == SaeAuth::Outcome::Sent);
  IS_EQUAL(le16(sent.back().data() + 4), 126U);
  Ap apSide;
  IS_TRUE(apSide.take(sent.back(), 8U));
  IS_TRUE(deliver(auth, apSide.commit(126U)) == SaeAuth::Outcome::Sent);
  IS_TRUE(deliver(auth, apSide.confirm(1U)) == SaeAuth::Outcome::Accepted);
  END_IT
}

bool test_h2e_mismatch_fails() {
  IT("fails when the AP answers a hash-to-element commit with status 0, or the other way round");
  sent.clear();
  uint8_t element[Sae::pointLength];
  pwe(element);
  Ap apSide;
  SaeAuth h2e(callbacks());
  IS_TRUE(h2e.start(element, true) == SaeAuth::Outcome::Sent);
  IS_TRUE(deliver(h2e, apSide.commit(0U)) == SaeAuth::Outcome::Failed);
  SaeAuth hp(callbacks());
  IS_TRUE(hp.start(element, false) == SaeAuth::Outcome::Sent);
  IS_TRUE(deliver(hp, apSide.commit(126U)) == SaeAuth::Outcome::Failed);
  END_IT
}

bool test_anti_clogging_token_hunt_and_peck() {
  IT("resends its commit with the token after the group when the AP asks (status 76)");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  const Bytes first = sent.back();
  Bytes request;
  putLe16(request, 3U);
  putLe16(request, 1U);
  putLe16(request, 76U);
  putLe16(request, 19U);
  const Bytes token = { 0xde, 0xad, 0xbe, 0xef, 0x01 };
  request.insert(request.end(), token.begin(), token.end());
  IS_TRUE(deliver(auth, request) == SaeAuth::Outcome::Sent);
  const Bytes second = sent.back();
  IS_EQUAL(second.size(), first.size() + token.size());
  IS_EQUAL(memcmp(second.data() + 8, token.data(), token.size()), 0);
  IS_EQUAL(memcmp(second.data() + 8 + token.size(), first.data() + 8, 96U), 0);
  Ap apSide;
  IS_TRUE(apSide.take(second, 8U + token.size()));
  IS_TRUE(deliver(auth, apSide.commit(0U)) == SaeAuth::Outcome::Sent);
  IS_TRUE(deliver(auth, apSide.confirm(1U)) == SaeAuth::Outcome::Accepted);
  END_IT
}

bool test_anti_clogging_token_h2e_container() {
  IT("takes a hash-to-element token from its container element and sends it back in one");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, true) == SaeAuth::Outcome::Sent);
  const Bytes first = sent.back();
  Bytes request;
  putLe16(request, 3U);
  putLe16(request, 1U);
  putLe16(request, 76U);
  putLe16(request, 19U);
  const Bytes token = { 0x11, 0x22, 0x33 };
  request.push_back(255U);
  request.push_back(static_cast<uint8_t>(1U + token.size()));
  request.push_back(93U);
  request.insert(request.end(), token.begin(), token.end());
  IS_TRUE(deliver(auth, request) == SaeAuth::Outcome::Sent);
  const Bytes second = sent.back();
  IS_EQUAL(memcmp(second.data(), first.data(), first.size()), 0);
  IS_EQUAL(second[first.size()], 255U);
  IS_EQUAL(second[first.size() + 2U], 93U);
  IS_EQUAL(memcmp(second.data() + first.size() + 3U, token.data(), token.size()), 0);
  Bytes bare = request;
  bare.resize(8U);
  bare.insert(bare.end(), token.begin(), token.end());   // not wrapped: refused
  SaeAuth other(callbacks());
  IS_TRUE(other.start(element, true) == SaeAuth::Outcome::Sent);
  IS_TRUE(deliver(other, bare) == SaeAuth::Outcome::Failed);
  END_IT
}

bool test_bad_confirm_is_ignored() {
  IT("drops a confirm that does not verify and accepts the genuine one after it");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  Ap apSide;
  IS_TRUE(apSide.take(sent.back(), 8U));
  IS_TRUE(deliver(auth, apSide.commit(0U)) == SaeAuth::Outcome::Sent);
  Bytes forged = apSide.confirm(1U);
  forged[20] ^= 0x01U;
  IS_TRUE(deliver(auth, forged) == SaeAuth::Outcome::Ignored);
  IS_FALSE(auth.isAccepted());
  IS_TRUE(deliver(auth, apSide.confirm(1U)) == SaeAuth::Outcome::Accepted);
  END_IT
}

bool test_reflected_commit_is_ignored() {
  IT("silently discards its own commit reflected back");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  const Bytes reflected = sent.back();
  IS_TRUE(deliver(auth, reflected) == SaeAuth::Outcome::Ignored);
  IS_TRUE(auth.isActive());
  END_IT
}

bool test_rejected_groups_listing_19_fails() {
  IT("fails when the AP's Rejected Groups element lists group 19");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, true) == SaeAuth::Outcome::Sent);
  Ap apSide;
  Bytes commit = apSide.commit(126U);
  commit.push_back(255U);
  commit.push_back(3U);
  commit.push_back(92U);
  putLe16(commit, 19U);
  IS_TRUE(deliver(auth, commit) == SaeAuth::Outcome::Failed);
  END_IT
}

bool test_retransmits_then_gives_up() {
  IT("retransmits its commit five times on timeout and then fails");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  for(int i = 0; i < 5; i++) {
    IS_TRUE(auth.timeout() == SaeAuth::Outcome::Sent);
    IS_TRUE(sent.back() == sent.front());
  }
  IS_TRUE(auth.timeout() == SaeAuth::Outcome::Failed);
  IS_EQUAL(sent.size(), 6U);
  END_IT
}

bool test_confirm_retransmission_increments_counter() {
  IT("raises the send-confirm counter on each confirm retransmission");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  Ap apSide;
  IS_TRUE(apSide.take(sent.back(), 8U));
  IS_TRUE(deliver(auth, apSide.commit(0U)) == SaeAuth::Outcome::Sent);
  IS_TRUE(auth.timeout() == SaeAuth::Outcome::Sent);
  IS_EQUAL(le16(sent.back().data() + 6), 2U);
  IS_TRUE(apSide.exchange.checkConfirm(2U, sent.back().data() + 8));
  END_IT
}

bool test_error_status_fails_with_it() {
  IT("fails with the AP's status for an unsupported group, and ignores a confirm before any commit");
  sent.clear();
  SaeAuth auth(callbacks());
  uint8_t element[Sae::pointLength];
  pwe(element);
  IS_TRUE(auth.start(element, false) == SaeAuth::Outcome::Sent);
  Ap apSide;
  IS_TRUE(deliver(auth, apSide.confirm(1U)) == SaeAuth::Outcome::Ignored);
  Bytes refusal;
  putLe16(refusal, 3U);
  putLe16(refusal, 1U);
  putLe16(refusal, 77U);
  IS_TRUE(deliver(auth, refusal) == SaeAuth::Outcome::Failed);
  IS_EQUAL(auth.failureStatus(), 77U);
  END_IT
}

int main() {
  SUITE("WifiSaeAuth");
  test_hunt_and_peck_exchange_completes();
  test_h2e_signals_status_126();
  test_h2e_mismatch_fails();
  test_anti_clogging_token_hunt_and_peck();
  test_anti_clogging_token_h2e_container();
  test_bad_confirm_is_ignored();
  test_reflected_commit_is_ignored();
  test_rejected_groups_listing_19_fails();
  test_retransmits_then_gives_up();
  test_confirm_retransmission_increments_counter();
  test_error_status_fails_with_it();
  FINISH
}
