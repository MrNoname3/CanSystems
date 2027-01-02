// The station's management frame protection, with the test as its access point and as a stranger
// who can send anything but what takes a key.
#include <cstdio>
#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaPmf.hpp"

namespace {
  using Esp8266Wpa::Pmf;
  namespace Crypto = Esp8266Wpa::Crypto;
  using Bytes = std::vector<uint8_t>;

  constexpr uint8_t own[6] = { 2U, 0U, 0U, 0U, 0U, 1U };
  constexpr uint8_t ap[6] = { 2U, 0U, 0U, 0U, 0U, 2U };
  constexpr uint8_t group[6] = { 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU };
  constexpr uint8_t pairwiseKey[16] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U };
  constexpr uint8_t integrityKey[16] = { 9U, 9U, 9U };
  constexpr uint8_t deauth = 0xc0U, action = 0xd0U;

  struct Sent {
    std::vector<Bytes> actions;
    std::vector<uint16_t> disconnects;
    bool takes = true;                              // whether the radio is on the channel
  } sent;
  uint8_t nextRandom = 0U;

  Pmf::Callbacks callbacks() {
    Pmf::Callbacks c;
    c.sendAction = [](void* /*context*/, const uint8_t* body, size_t length) -> bool {
      if(sent.takes) { sent.actions.emplace_back(body, body + length); }
      return sent.takes;
    };
    c.disconnect = [](void* /*context*/, uint16_t reason) -> void { sent.disconnects.push_back(reason); };
    c.random = [](uint8_t* out, size_t length) -> void {
      for(size_t i = 0U; i < length; i++) { out[i] = ++nextRandom; }
    };
    return c;
  }

  Bytes frameOf(uint8_t subtype, const uint8_t* to, const Bytes& body, const uint8_t* from = ap) {
    Bytes f(24U, 0U);
    f[0] = subtype;
    memcpy(&f[4], to, 6U);
    memcpy(&f[10], from, 6U);
    memcpy(&f[16], from, 6U);
    f.insert(f.end(), body.begin(), body.end());
    return f;
  }

  Bytes encrypted(Bytes f, uint64_t pn, const uint8_t* key = pairwiseKey) {
    const size_t length = f.size();
    f.resize(length + Pmf::overhead);
    f.resize(Crypto::ccmpProtectManagement(key, pn, 0U, f.data(), length));
    return f;
  }

  Bytes withMic(Bytes f, uint64_t ipn, uint16_t keyId = 4U) {
    const size_t length = f.size();
    f.resize(length + Crypto::mmeLength);
    f.resize(Crypto::bipProtect(integrityKey, keyId, ipn, f.data(), length));
    return f;
  }

  Pmf::Rx receive(Pmf& pmf, Bytes f, uint32_t nowMs = 0U) {
    size_t length = f.size();
    return pmf.receive(f.data(), length, nowMs);
  }

  // The deauthentication of an access point that started again and knows nobody.
  bool refusedBy(Pmf& pmf, uint32_t nowMs) { return receive(pmf, frameOf(deauth, own, { 7U, 0U }), nowMs) == Pmf::Rx::Drop; }

  void begin(Pmf& pmf) {
    sent = Sent();
    pmf.begin(own, ap, pairwiseKey);
  }
}   // namespace

bool test_query_finds_a_lost_association() {
  IT("asks after an unprotected deauthentication, and leaves when nobody answers");
  Pmf pmf(callbacks());
  begin(pmf);
  IS_TRUE(refusedBy(pmf, 0xfffffff0U));             // the answer is waited for while the clock starts over
  IS_EQUAL(sent.actions.size(), 1U);
  IS_TRUE(pmf.saQueryRunning());
  for(uint32_t waited = 0U; waited < 1000U; waited += 10U) { pmf.poll(0xfffffff0U + waited); }
  IS_EQUAL(sent.actions.size(), 5U);
  IS_EQUAL(sent.disconnects.size(), 0U);
  pmf.poll(0xfffffff0U + 1000U);
  IS_EQUAL(sent.disconnects.size(), 1U);
  IS_FALSE(pmf.saQueryRunning());
  END_IT
}

bool test_query_answered() {
  IT("stays when the access point answers one of its questions, and only then");
  Pmf pmf(callbacks());
  begin(pmf);
  IS_TRUE(refusedBy(pmf, 0U));
  pmf.poll(201U);
  const Bytes first = sent.actions.front();
  IS_TRUE(receive(pmf, frameOf(action, own, { 8U, 1U, first[2], first[3] })) == Pmf::Rx::Drop);   // readable: anybody's
  IS_TRUE(receive(pmf, encrypted(frameOf(action, own, { 8U, 1U, 0xeeU, 0xeeU }), 1U)) == Pmf::Rx::Consumed);
  IS_TRUE(pmf.saQueryRunning());
  IS_TRUE(receive(pmf, encrypted(frameOf(action, own, { 8U, 1U, first[2], first[3] }), 2U)) == Pmf::Rx::Consumed);
  IS_FALSE(pmf.saQueryRunning());
  pmf.poll(5000U);
  IS_EQUAL(sent.disconnects.size(), 0U);
  END_IT
}

bool test_query_holdoff() {
  IT("asks once in ten seconds however many deauthentications come, and again any time after that");
  // cppcheck-suppress useStlAlgorithm ; each time is its own run
  for(const uint32_t later : { 10000U, 86400000U, 0x7fffffffU, 0x80002710U, 0xc0000000U }) {
    Pmf pmf(callbacks());
    begin(pmf);
    for(uint32_t now = 0U; now < 10000U; now += 100U) {
      IS_TRUE(refusedBy(pmf, now));
      if(now == 0U) {
        const Bytes question = sent.actions.back();
        IS_TRUE(receive(pmf, encrypted(frameOf(action, own, { 8U, 1U, question[2], question[3] }), 1U)) == Pmf::Rx::Consumed);
      }
    }
    IS_EQUAL(sent.actions.size(), 1U);
    IS_TRUE(refusedBy(pmf, later));
    IS_EQUAL(sent.actions.size(), 2U);
  }
  END_IT
}

bool test_query_off_channel() {
  IT("does not count the time in which it cannot ask");
  Pmf pmf(callbacks());
  begin(pmf);
  sent.takes = false;
  IS_TRUE(refusedBy(pmf, 0U));
  for(uint32_t now = 0U; now < 30000U; now += 50U) { pmf.poll(now); }
  IS_EQUAL(sent.disconnects.size(), 0U);
  sent.takes = true;
  for(uint32_t now = 30000U; now < 31500U; now += 50U) { pmf.poll(now); }
  IS_EQUAL(sent.disconnects.size(), 1U);
  END_IT
}

bool test_pairwise_numbers() {
  IT("takes each packet number once, past 32 bits too, and begins again with a new key");
  Pmf pmf(callbacks());
  begin(pmf);
  const Bytes leave = frameOf(deauth, own, { 3U, 0U });
  IS_TRUE(receive(pmf, encrypted(leave, 0xffffffffU)) == Pmf::Rx::Decrypted);
  IS_TRUE(receive(pmf, encrypted(leave, 0xffffffffU)) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, encrypted(leave, 0U)) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, encrypted(leave, 0x100000000U)) == Pmf::Rx::Decrypted);
  IS_TRUE(receive(pmf, encrypted(leave, 0x100000000U)) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, encrypted(leave, 0xffffffffffffU)) == Pmf::Rx::Decrypted);
  pmf.rekeyPairwise(integrityKey);
  IS_TRUE(receive(pmf, encrypted(leave, 0xffffffffffffU)) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, encrypted(leave, 1U, integrityKey)) == Pmf::Rx::Decrypted);
  END_IT
}

bool test_sent_numbers() {
  IT("uses no packet number twice for what it sends");
  Pmf pmf(callbacks());
  begin(pmf);
  Bytes f = frameOf(deauth, ap, { 3U, 0U }, own);
  const size_t length = f.size();
  f.resize(length + Pmf::overhead);
  IS_EQUAL(pmf.protect(f.data(), length, f.size() - 1U, 1U), 0U);
  IS_EQUAL(pmf.protect(f.data(), length, f.size(), 0xffffffffU), f.size());
  IS_EQUAL(pmf.protect(f.data(), length, f.size(), 0xffffffffU), 0U);
  f = frameOf(deauth, ap, { 3U, 0U }, own);
  f.resize(length + Pmf::overhead);
  IS_EQUAL(pmf.protect(f.data(), length, f.size()), f.size());
  uint64_t pn = 0U;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(pairwiseKey, f.data(), f.size(), &pn), length);
  IS_TRUE(pn == 0x100000000U);
  END_IT
}

bool test_group_frames() {
  IT("takes a group frame only with the access point's check value and a new number");
  Pmf pmf(callbacks());
  begin(pmf);
  const Bytes leave = frameOf(deauth, group, { 3U, 0U });
  const uint8_t start[6] = { 0xfeU, 0xffU, 0xffU, 0xffU, 0U, 0U };
  IS_TRUE(receive(pmf, withMic(leave, 1U)) == Pmf::Rx::Drop);                                     // no key yet
  IS_FALSE(pmf.setIgtk(3U, start, integrityKey));
  IS_TRUE(pmf.setIgtk(4U, start, integrityKey));
  IS_TRUE(receive(pmf, leave) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, withMic(leave, 0xfffffffeU)) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, withMic(leave, 0xffffffffU)) == Pmf::Rx::Pass);
  IS_TRUE(receive(pmf, withMic(leave, 0x100000000U)) == Pmf::Rx::Pass);
  IS_TRUE(receive(pmf, withMic(leave, 0xffffffffU)) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, withMic(leave, 0x100000001U, 5U)) == Pmf::Rx::Drop);                       // the other key
  Bytes changed = withMic(leave, 0x100000001U);
  changed[24] ^= 1U;
  IS_TRUE(receive(pmf, changed) == Pmf::Rx::Drop);
  END_IT
}

bool test_who_is_heard() {
  IT("looks only at frames of its access point to itself, and passes those that need no protection");
  Pmf pmf(callbacks());
  const Bytes leave = frameOf(deauth, own, { 7U, 0U });
  IS_TRUE(receive(pmf, leave) == Pmf::Rx::Pass);                                                  // no association
  IS_TRUE(receive(pmf, encrypted(leave, 1U)) == Pmf::Rx::Drop);
  begin(pmf);
  const uint8_t other[6] = { 2U, 9U, 9U, 9U, 9U, 9U };
  IS_TRUE(receive(pmf, frameOf(deauth, other, { 7U, 0U })) == Pmf::Rx::Drop);
  IS_TRUE(receive(pmf, frameOf(deauth, own, { 7U, 0U }, other)) == Pmf::Rx::Pass);
  IS_TRUE(receive(pmf, frameOf(action, own, { 4U, 0U })) == Pmf::Rx::Pass);
  IS_TRUE(receive(pmf, frameOf(0x80U, own, { 0U })) == Pmf::Rx::Pass);
  IS_TRUE(receive(pmf, frameOf(deauth, own, { 2U, 0U })) == Pmf::Rx::Drop);                       // no reason to ask
  IS_TRUE(receive(pmf, frameOf(deauth, own, {})) == Pmf::Rx::Drop);
  IS_EQUAL(sent.actions.size(), 0U);
  IS_TRUE(receive(pmf, encrypted(frameOf(action, own, { 8U, 0U, 5U, 6U }), 1U)) == Pmf::Rx::Consumed);
  IS_TRUE(sent.actions.back() == (Bytes{ 8U, 1U, 5U, 6U }));                                      // answers a question itself
  END_IT
}

int main() {
  SUITE("esp8266Wpa: management frame protection");
  test_query_finds_a_lost_association();
  test_query_answered();
  test_query_holdoff();
  test_query_off_channel();
  test_pairwise_numbers();
  test_sent_numbers();
  test_group_frames();
  test_who_is_heard();
  FINISH
}
