#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaSae.hpp"
#include "esp8266WpaSaeAuth.hpp"
#include "esp8266WpaSaeResponder.hpp"

// The station side is the library's own SaeAuth, whose frames test_wifiSaeAuth checks against
// the IEEE 802.11 vectors.

namespace {

  using Esp8266Wpa::SaeAuth;
  using Esp8266Wpa::SaeResponder;
  namespace Sae = Esp8266Wpa::Sae;
  namespace Crypto = Esp8266Wpa::Crypto;
  using Bytes = std::vector<uint8_t>;

  const uint8_t apAddress[6] = { 0x42, 0xf5, 0x20, 0x33, 0x76, 0x00 };
  const uint8_t stationA[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0a };
  const uint8_t stationB[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0b };
  const uint8_t stationC[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0c };
  const char* const ssid = "wsbench";
  const char* const password = "correct horse battery";

  uint32_t counter = 0U;
  void random(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i += Crypto::sha256Length) {
      uint8_t block[Crypto::sha256Length];
      counter++;
      const Crypto::Chunk chunk = { reinterpret_cast<const uint8_t*>(&counter), sizeof(counter) };
      Crypto::sha256(&chunk, 1U, block);
      memcpy(out + i, block, ((length - i) < sizeof(block)) ? (length - i) : sizeof(block));
    }
  }

  struct Sent {
    uint8_t peer[6] = { 0U };
    Bytes body;
  };
  std::vector<Sent> fromAp;
  std::vector<Bytes> fromStation;

  bool apSend(void* /*context*/, const uint8_t peer[6], const uint8_t* body, size_t length) {
    Sent sent;
    memcpy(sent.peer, peer, 6U);
    sent.body.assign(body, body + length);
    fromAp.push_back(sent);
    return true;
  }

  bool stationSend(void* /*context*/, const uint8_t* body, size_t length) {
    fromStation.emplace_back(body, body + length);
    return true;
  }

  uint16_t le16(const Bytes& b, size_t at) { return static_cast<uint16_t>(b[at] | (b[at + 1U] << 8)); }

  bool ptFor(const char* pass, uint8_t pt[Sae::pointLength]) {
    return Sae::derivePt(reinterpret_cast<const uint8_t*>(ssid), strlen(ssid), reinterpret_cast<const uint8_t*>(pass), strlen(pass), nullptr, 0U, pt);
  }

  SaeResponder::Callbacks apCallbacks() {
    SaeResponder::Callbacks callbacks;
    callbacks.send = apSend;
    callbacks.random = random;
    return callbacks;
  }

  SaeAuth::Callbacks stationCallbacks() {
    SaeAuth::Callbacks callbacks;
    callbacks.send = stationSend;
    callbacks.random = random;
    return callbacks;
  }

  // A station of `address` with `pass` sends its first commit.
  bool startStation(SaeAuth& station, const uint8_t address[6], const char* pass) {
    uint8_t pt[Sae::pointLength];
    uint8_t pwe[Sae::pointLength];
    fromStation.clear();
    return ptFor(pass, pt) && Sae::derivePweFromPt(pt, address, apAddress, pwe) && (station.start(pwe, true) == SaeAuth::Outcome::Sent);
  }

  bool beginAp(SaeResponder& ap) {
    uint8_t pt[Sae::pointLength];
    fromAp.clear();
    return ptFor(password, pt) && ap.begin(apAddress, pt);
  }

  // Hands the responder a frame and, for a commit it queues, runs its steps through to the answer.
  SaeResponder::Outcome deliver(SaeResponder& ap, const uint8_t peer[6], const uint8_t* body, size_t length, uint32_t nowMs) {
    const size_t before = fromAp.size();
    const SaeResponder::Outcome outcome = ap.receive(peer, body, length, nowMs);
    if(outcome != SaeResponder::Outcome::Queued) { return outcome; }
    bool more = true;
    while(more) { more = ap.work(nowMs); }
    return (fromAp.size() > before) ? SaeResponder::Outcome::Sent : SaeResponder::Outcome::Ignored;
  }

  // Runs a whole exchange for a station; @return the responder's outcome for the station's confirm.
  SaeResponder::Outcome exchange(SaeResponder& ap, SaeAuth& station, const uint8_t address[6], const char* pass, uint32_t nowMs) {
    if(!startStation(station, address, pass)) { return SaeResponder::Outcome::Ignored; }
    fromAp.clear();
    if(deliver(ap, address, fromStation[0].data(), fromStation[0].size(), nowMs) != SaeResponder::Outcome::Sent) { return SaeResponder::Outcome::Ignored; }
    if(fromAp.size() != 2U) { return SaeResponder::Outcome::Ignored; }
    fromStation.clear();
    (void)station.receive(fromAp[0].body.data(), fromAp[0].body.size());
    (void)station.receive(fromAp[1].body.data(), fromAp[1].body.size());
    if(fromStation.size() != 1U) { return SaeResponder::Outcome::Ignored; }
    return deliver(ap, address, fromStation[0].data(), fromStation[0].size(), nowMs);
  }

}  // namespace

bool test_exchange_accepted() {
  IT("completes an exchange with a station: both hold the same PMK and PMKID");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(exchange(ap, station, stationA, password, 0U) == SaeResponder::Outcome::Accepted);
  IS_TRUE(station.isAccepted());
  const uint8_t* pmk = nullptr;
  const uint8_t* pmkid = nullptr;
  IS_TRUE(ap.pmkFor(stationA, &pmk, &pmkid));
  IS_EQUAL(memcmp(pmk, station.pmk(), Sae::keyLength), 0);
  IS_EQUAL(memcmp(pmkid, station.pmkid(), Sae::pmkidLength), 0);
  IS_EQUAL(le16(fromAp[0].body, 4), SaeResponder::statusHashToElement);
  IS_EQUAL(ap.openExchanges(), 0U);
  END_IT
}

bool test_wrong_password() {
  IT("gives a station with the wrong password no PMK: its confirm does not verify");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(exchange(ap, station, stationA, "wrong password", 0U) == SaeResponder::Outcome::Ignored);
  const uint8_t* pmk = nullptr;
  const uint8_t* pmkid = nullptr;
  IS_FALSE(ap.pmkFor(stationA, &pmk, &pmkid));
  END_IT
}

bool test_commit_filters() {
  IT("ignores hunting-and-pecking and group addresses, and refuses another group with status 77");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  Bytes commit = fromStation[0];
  commit[4] = 0U;                                   // status 0: hunting-and-pecking
  IS_TRUE(deliver(ap, stationA, commit.data(), commit.size(), 0U) == SaeResponder::Outcome::Ignored);
  const uint8_t group[6] = { 0x03, 0x00, 0x00, 0x00, 0x00, 0x0a };
  IS_TRUE(deliver(ap, group, fromStation[0].data(), fromStation[0].size(), 0U) == SaeResponder::Outcome::Ignored);
  IS_EQUAL(fromAp.size(), 0U);
  Bytes otherGroup = fromStation[0];
  otherGroup[6] = 20U;
  IS_TRUE(deliver(ap, stationA, otherGroup.data(), otherGroup.size(), 0U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(fromAp.size(), 1U);
  IS_EQUAL(le16(fromAp[0].body, 4), SaeResponder::statusUnsupportedGroup);
  IS_EQUAL(ap.openExchanges(), 0U);
  END_IT
}

bool test_anti_clogging() {
  IT("asks for a token while another exchange is open, and takes the commit that echoes it");
  SaeResponder ap(apCallbacks());
  SaeAuth first(stationCallbacks());
  SaeAuth second(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(first, stationA, password));
  IS_TRUE(deliver(ap, stationA, fromStation[0].data(), fromStation[0].size(), 0U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(ap.openExchanges(), 1U);
  IS_TRUE(startStation(second, stationB, password));
  fromAp.clear();
  IS_TRUE(deliver(ap, stationB, fromStation[0].data(), fromStation[0].size(), 2000U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(fromAp.size(), 1U);
  IS_EQUAL(le16(fromAp[0].body, 4), SaeResponder::statusAntiClogging);
  IS_EQUAL(ap.openExchanges(), 1U);
  // A forged token is asked for again.
  Bytes forged = fromAp[0].body;
  forged[forged.size() - 1U] ^= 0x01U;
  fromStation.clear();
  IS_TRUE(second.receive(forged.data(), forged.size()) == SaeAuth::Outcome::Sent);
  fromAp.clear();
  IS_TRUE(deliver(ap, stationB, fromStation[0].data(), fromStation[0].size(), 2000U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(le16(fromAp[0].body, 4), SaeResponder::statusAntiClogging);
  // The real one is taken.
  const Bytes request = fromAp[0].body;
  fromStation.clear();
  IS_TRUE(second.receive(request.data(), request.size()) == SaeAuth::Outcome::Sent);
  fromAp.clear();
  IS_TRUE(deliver(ap, stationB, fromStation[0].data(), fromStation[0].size(), 2000U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(fromAp.size(), 2U);
  IS_EQUAL(le16(fromAp[0].body, 4), SaeResponder::statusHashToElement);
  IS_EQUAL(ap.openExchanges(), 2U);
  END_IT
}

bool test_rate_limit() {
  IT("computes at most two commits a second and drops the rest unanswered");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  const uint8_t* const peers[3] = { stationA, stationB, stationC };
  for(size_t i = 0U; i < 3U; i++) {
    IS_TRUE(startStation(station, peers[i], password));
    fromAp.clear();
    const SaeResponder::Outcome outcome = deliver(ap, peers[i], fromStation[0].data(), fromStation[0].size(), 100U * i);
    IS_TRUE(outcome == ((i < 2U) ? SaeResponder::Outcome::Sent : SaeResponder::Outcome::Ignored));
    IS_EQUAL(fromAp.size(), (i < 2U) ? 2U : 0U);
    ap.forget(peers[i]);                          // no exchange left open, so no token is asked for
  }
  IS_TRUE(startStation(station, stationC, password));
  IS_TRUE(deliver(ap, stationC, fromStation[0].data(), fromStation[0].size(), 1000U) == SaeResponder::Outcome::Sent);
  END_IT
}

bool test_commit_in_steps() {
  IT("computes a commit in four steps, answering only after the last, and holds off what comes meanwhile");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  const Bytes commit = fromStation[0];
  IS_TRUE(ap.receive(stationA, commit.data(), commit.size(), 0U) == SaeResponder::Outcome::Queued);
  IS_EQUAL(ap.openExchanges(), 1U);
  IS_TRUE(ap.work(0U));
  IS_TRUE(ap.receive(stationA, commit.data(), commit.size(), 10U) == SaeResponder::Outcome::Ignored);
  (void)ap.tick(5000U);
  IS_EQUAL(fromAp.size(), 0U);                      // no retransmission of an answer not yet sent
  IS_TRUE(ap.work(0U));
  IS_EQUAL(fromAp.size(), 0U);
  IS_TRUE(ap.work(10U));
  IS_EQUAL(fromAp.size(), 0U);
  IS_FALSE(ap.work(20U));
  IS_EQUAL(fromAp.size(), 2U);
  IS_EQUAL(le16(fromAp[0].body, 2), 1U);           // commit
  IS_EQUAL(le16(fromAp[1].body, 2), 2U);           // confirm
  IS_FALSE(ap.work(30U));
  IS_EQUAL(fromAp.size(), 2U);
  fromStation.clear();
  (void)station.receive(fromAp[0].body.data(), fromAp[0].body.size());
  (void)station.receive(fromAp[1].body.data(), fromAp[1].body.size());
  IS_TRUE(ap.receive(stationA, fromStation[0].data(), fromStation[0].size(), 40U) == SaeResponder::Outcome::Accepted);
  END_IT
}

bool test_confirm_while_computing() {
  IT("ignores a confirm that arrives before the commit's answer is computed");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(exchange(ap, station, stationA, password, 0U) == SaeResponder::Outcome::Accepted);
  const Bytes confirm = fromStation[0];
  IS_TRUE(startStation(station, stationA, password));
  IS_TRUE(ap.receive(stationA, fromStation[0].data(), fromStation[0].size(), 100U) == SaeResponder::Outcome::Queued);
  IS_TRUE(ap.receive(stationA, confirm.data(), confirm.size(), 100U) == SaeResponder::Outcome::Ignored);
  // Before its keys exist an exchange holds only zeros, from which anyone could compute a confirm.
  const uint8_t zeros[Sae::elementLength] = { 0U };
  const uint8_t sendConfirm[2] = { 0x01, 0x00 };
  const Crypto::Chunk chunks[5] = { { sendConfirm, 2U }, { zeros, Sae::scalarLength }, { zeros, Sae::elementLength }, { zeros, Sae::scalarLength }, { zeros, Sae::elementLength } };
  Bytes forged = { 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00 };
  forged.resize(forged.size() + Sae::keyLength);
  Crypto::hmacSha256(zeros, Sae::keyLength, chunks, 5U, forged.data() + 8);
  IS_TRUE(ap.receive(stationA, forged.data(), forged.size(), 100U) == SaeResponder::Outcome::Ignored);
  IS_EQUAL(ap.openExchanges(), 1U);
  END_IT
}

bool test_bad_commit_dropped_at_its_step() {
  IT("drops a commit whose element is off the curve at the step that finds it, without an answer");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  Bytes offCurve = fromStation[0];
  offCurve[8U + Sae::scalarLength + 5U] ^= 0x01U;   // the element's x
  IS_TRUE(ap.receive(stationA, offCurve.data(), offCurve.size(), 0U) == SaeResponder::Outcome::Queued);
  IS_TRUE(ap.work(0U));
  IS_TRUE(ap.work(0U));
  IS_TRUE(ap.work(0U));
  IS_FALSE(ap.work(0U));
  IS_EQUAL(fromAp.size(), 0U);
  IS_EQUAL(ap.openExchanges(), 0U);
  END_IT
}

bool test_rejected_groups_kept() {
  IT("keys a commit's Rejected Groups list into the exchange, and refuses a list past its limit");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  Bytes listed = fromStation[0];
  listed.insert(listed.end(), { 0xff, 0x03, 0x5c, 0x15, 0x00 });   // rejected: group 21
  fromAp.clear();
  IS_TRUE(deliver(ap, stationA, listed.data(), listed.size(), 0U) == SaeResponder::Outcome::Sent);
  fromStation.clear();
  (void)station.receive(fromAp[0].body.data(), fromAp[0].body.size());
  IS_EQUAL(fromStation.size(), 1U);
  // The station keyed without the list, so its confirm does not verify.
  IS_TRUE(ap.receive(stationA, fromStation[0].data(), fromStation[0].size(), 10U) == SaeResponder::Outcome::Ignored);
  Bytes tooLong = listed;
  tooLong.resize(listed.size() - 5U);
  const size_t groups = SaeResponder::maxRejectedGroupsLength / 2U + 1U;
  tooLong.insert(tooLong.end(), { 0xff, static_cast<uint8_t>(1U + 2U * groups), 0x5c });
  for(size_t i = 0U; i < groups; i++) { tooLong.insert(tooLong.end(), { 0x15, 0x00 }); }
  ap.forget(stationA);                              // no open exchange: no token asked for
  IS_TRUE(ap.receive(stationB, tooLong.data(), tooLong.size(), 5000U) == SaeResponder::Outcome::Ignored);
  IS_TRUE(ap.receive(stationB, listed.data(), listed.size(), 5000U) == SaeResponder::Outcome::Queued);
  END_IT
}

bool test_retransmissions() {
  IT("answers a repeated commit with both frames and a silent peer with its confirm, up to the sync limit");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  const Bytes commit = fromStation[0];
  IS_TRUE(deliver(ap, stationA, commit.data(), commit.size(), 0U) == SaeResponder::Outcome::Sent);
  fromAp.clear();
  IS_TRUE(deliver(ap, stationA, commit.data(), commit.size(), 500U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(fromAp.size(), 2U);
  IS_EQUAL(le16(fromAp[1].body, 6), 2U);           // send-confirm counts up
  fromAp.clear();
  IS_TRUE(ap.tick(1000U));
  IS_EQUAL(fromAp.size(), 0U);                      // 500 ms since the last frame
  IS_TRUE(ap.tick(1500U));
  IS_EQUAL(fromAp.size(), 1U);
  IS_EQUAL(le16(fromAp[0].body, 2), 2U);           // a confirm
  uint32_t now = 1500U;
  for(size_t i = 0U; i < SaeResponder::maxSync; i++) {
    now += SaeResponder::retransmitMs;
    (void)ap.tick(now);
  }
  IS_EQUAL(ap.openExchanges(), 0U);
  END_IT
}

bool test_repeated_commit_limit() {
  IT("stops answering a commit repeated past the sync limit");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  const Bytes commit = fromStation[0];
  IS_TRUE(deliver(ap, stationA, commit.data(), commit.size(), 0U) == SaeResponder::Outcome::Sent);
  for(size_t i = 0U; i < SaeResponder::maxSync; i++) {
    IS_TRUE(deliver(ap, stationA, commit.data(), commit.size(), 10U) == SaeResponder::Outcome::Sent);
  }
  IS_TRUE(deliver(ap, stationA, commit.data(), commit.size(), 10U) == SaeResponder::Outcome::Ignored);
  IS_EQUAL(ap.openExchanges(), 0U);
  END_IT
}

bool test_restarted_station() {
  IT("replaces a station's open exchange when it starts over, without asking it for a token");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  IS_TRUE(deliver(ap, stationA, fromStation[0].data(), fromStation[0].size(), 0U) == SaeResponder::Outcome::Sent);
  IS_TRUE(exchange(ap, station, stationA, password, 1000U) == SaeResponder::Outcome::Accepted);
  IS_EQUAL(ap.openExchanges(), 0U);
  END_IT
}

bool test_accepted_pmk_survives_new_commit() {
  IT("keeps an accepted PMK while a new exchange for the same address runs, and replaces it on success");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(exchange(ap, station, stationA, password, 0U) == SaeResponder::Outcome::Accepted);
  uint8_t firstPmk[Sae::keyLength];
  memcpy(firstPmk, station.pmk(), sizeof(firstPmk));
  SaeAuth intruder(stationCallbacks());
  IS_TRUE(exchange(ap, intruder, stationA, "wrong password", 2000U) == SaeResponder::Outcome::Ignored);
  const uint8_t* pmk = nullptr;
  const uint8_t* pmkid = nullptr;
  IS_TRUE(ap.pmkFor(stationA, &pmk, &pmkid));
  IS_EQUAL(memcmp(pmk, firstPmk, sizeof(firstPmk)), 0);
  ap.forget(stationA);
  IS_TRUE(exchange(ap, station, stationA, password, 4000U) == SaeResponder::Outcome::Accepted);
  IS_TRUE(ap.pmkFor(stationA, &pmk, &pmkid));
  IS_NOT_EQUAL(memcmp(pmk, firstPmk, sizeof(firstPmk)), 0);
  ap.forget(stationA);
  IS_FALSE(ap.pmkFor(stationA, &pmk, &pmkid));
  END_IT
}

bool test_confirm_without_exchange() {
  IT("ignores a confirm that belongs to no open exchange, also a replayed one");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(exchange(ap, station, stationA, password, 0U) == SaeResponder::Outcome::Accepted);
  const Bytes confirm = fromStation[0];
  IS_TRUE(deliver(ap, stationA, confirm.data(), confirm.size(), 100U) == SaeResponder::Outcome::Ignored);
  IS_TRUE(deliver(ap, stationB, confirm.data(), confirm.size(), 100U) == SaeResponder::Outcome::Ignored);
  END_IT
}

bool test_lost_confirm() {
  IT("answers a station that repeats its confirm after acceptance, as the access point's own one was lost");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(startStation(station, stationA, password));
  IS_TRUE(deliver(ap, stationA, fromStation[0].data(), fromStation[0].size(), 0U) == SaeResponder::Outcome::Sent);
  fromStation.clear();
  (void)station.receive(fromAp[0].body.data(), fromAp[0].body.size());   // the confirm after it is lost
  const Bytes first = fromStation[0];
  IS_TRUE(deliver(ap, stationA, first.data(), first.size(), 0U) == SaeResponder::Outcome::Accepted);
  IS_EQUAL(ap.openExchanges(), 0U);
  IS_FALSE(station.isAccepted());
  fromStation.clear();
  IS_TRUE(station.timeout() == SaeAuth::Outcome::Sent);
  const Bytes again = fromStation[0];
  Bytes forged = again;
  forged[20] ^= 0x01U;
  fromAp.clear();
  IS_TRUE(deliver(ap, stationA, first.data(), first.size(), 1000U) == SaeResponder::Outcome::Ignored);      // a replay
  IS_TRUE(deliver(ap, stationA, forged.data(), forged.size(), 1000U) == SaeResponder::Outcome::Ignored);
  IS_EQUAL(fromAp.size(), 0U);
  IS_TRUE(deliver(ap, stationA, again.data(), again.size(), 1000U) == SaeResponder::Outcome::Sent);
  IS_EQUAL(fromAp.size(), 1U);
  IS_EQUAL(le16(fromAp[0].body, 2), 2U);           // a confirm
  IS_EQUAL(le16(fromAp[0].body, 6), 0xffffU);
  IS_TRUE(station.receive(fromAp[0].body.data(), fromAp[0].body.size()) == SaeAuth::Outcome::Accepted);
  const uint8_t* pmk = nullptr;
  const uint8_t* pmkid = nullptr;
  IS_TRUE(ap.pmkFor(stationA, &pmk, &pmkid));
  IS_EQUAL(memcmp(pmk, station.pmk(), Sae::keyLength), 0);
  END_IT
}

bool test_accepted_exchange_ends() {
  IT("answers after acceptance up to the sync limit, and forgets the exchange five seconds after the last answer");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  for(const bool late : { false, true }) {
    const uint32_t start = late ? 20000U : 0U;
    IS_TRUE(startStation(station, stationA, password));
    fromAp.clear();
    IS_TRUE(deliver(ap, stationA, fromStation[0].data(), fromStation[0].size(), start) == SaeResponder::Outcome::Sent);
    fromStation.clear();
    (void)station.receive(fromAp[0].body.data(), fromAp[0].body.size());
    IS_TRUE(deliver(ap, stationA, fromStation[0].data(), fromStation[0].size(), start) == SaeResponder::Outcome::Accepted);
    fromAp.clear();
    if(late) {
      IS_TRUE(ap.tick(start + 4999U));              // kept, and nothing sent unasked
      IS_FALSE(ap.tick(start + 5000U));
      IS_EQUAL(fromAp.size(), 0U);
    }
    size_t answered = 0U;
    for(size_t i = 0U; i < SaeResponder::maxSync; i++) {
      fromStation.clear();
      IS_TRUE(station.timeout() == SaeAuth::Outcome::Sent);
      if(deliver(ap, stationA, fromStation[0].data(), fromStation[0].size(), start + 6000U) == SaeResponder::Outcome::Sent) { answered++; }
    }
    IS_EQUAL(answered, late ? 0U : static_cast<size_t>(SaeResponder::maxSync));
  }
  END_IT
}

bool test_accepted_exchange_makes_room() {
  IT("asks for no token on account of an accepted exchange, and gives its place to a new station");
  SaeResponder ap(apCallbacks());
  SaeAuth station(stationCallbacks());
  IS_TRUE(beginAp(ap));
  IS_TRUE(exchange(ap, station, stationA, password, 0U) == SaeResponder::Outcome::Accepted);
  IS_TRUE(exchange(ap, station, stationB, password, 1000U) == SaeResponder::Outcome::Accepted);
  IS_TRUE(exchange(ap, station, stationC, password, 2000U) == SaeResponder::Outcome::Accepted);
  const uint8_t* pmk = nullptr;
  const uint8_t* pmkid = nullptr;
  IS_TRUE(ap.pmkFor(stationA, &pmk, &pmkid));
  END_IT
}

int main() {
  SUITE("SaeResponder");
  test_exchange_accepted();
  test_wrong_password();
  test_commit_filters();
  test_anti_clogging();
  test_rate_limit();
  test_commit_in_steps();
  test_confirm_while_computing();
  test_bad_commit_dropped_at_its_step();
  test_rejected_groups_kept();
  test_retransmissions();
  test_repeated_commit_limit();
  test_lost_confirm();
  test_accepted_exchange_ends();
  test_accepted_exchange_makes_room();
  test_restarted_station();
  test_accepted_pmk_survives_new_commit();
  test_confirm_without_exchange();
  FINISH
}
