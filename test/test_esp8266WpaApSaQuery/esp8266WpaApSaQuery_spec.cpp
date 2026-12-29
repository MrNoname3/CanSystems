#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaApSaQuery.hpp"
#include "esp8266WpaIe.hpp"

namespace {

  using Esp8266Wpa::ApSaQuery;
  namespace Ie = Esp8266Wpa::Ie;
  using Bytes = std::vector<uint8_t>;

  const Bytes station = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
  const Bytes other = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
  const Bytes ap = { 0x42, 0xf5, 0x20, 0x33, 0x76, 0x00 };

  struct Sent {
    Bytes peer;
    Bytes body;
  };
  std::vector<Sent> sent;
  std::vector<Bytes> expired;
  uint8_t nextRandom = 0x10U;
  bool onChannel = true;

  bool record(void* /*context*/, const uint8_t peer[6], const uint8_t* body, size_t length) {
    if(!onChannel) { return false; }
    sent.push_back({ Bytes(peer, peer + 6), Bytes(body, body + length) });
    return true;
  }

  void counting(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) { out[i] = nextRandom++; }
  }

  void recordExpiry(void* /*context*/, const uint8_t peer[6]) { expired.emplace_back(peer, peer + 6); }

  ApSaQuery::Callbacks callbacks() {
    sent.clear();
    expired.clear();
    onChannel = true;
    nextRandom = 0x10U;
    ApSaQuery::Callbacks c;
    c.send = record;
    c.random = counting;
    c.expired = recordExpiry;
    return c;
  }

  Bytes frame(uint8_t subtype, const Bytes& from, const Bytes& content) {
    Bytes f = { subtype, 0x00, 0x00, 0x00 };
    f.insert(f.end(), ap.begin(), ap.end());
    f.insert(f.end(), from.begin(), from.end());
    f.insert(f.end(), ap.begin(), ap.end());
    f.insert(f.end(), { 0x10, 0x00 });
    f.insert(f.end(), content.begin(), content.end());
    return f;
  }

  ApSaQuery::Verdict receive(ApSaQuery& q, const Bytes& f, bool managementProtected, uint32_t now) {
    return q.receive(f.data(), f.size(), managementProtected, now);
  }

  const Bytes assocBody = { 0x31, 0x04, 0x0a, 0x00 };

}  // namespace

bool test_answers_request() {
  IT("answers a protected station's SA Query request with its transaction identifier");
  ApSaQuery q(callbacks());
  const Bytes request = frame(0xd0U, station, { 0x08, 0x00, 0xab, 0xcd });
  IS_TRUE(receive(q, request, true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_EQUAL(sent.size(), 1U);
  IS_TRUE(sent[0].peer == station);
  IS_TRUE(sent[0].body == Bytes({ 0x08, 0x01, 0xab, 0xcd }));
  IS_TRUE(receive(q, request, false, 0U) == ApSaQuery::Verdict::Consumed);
  IS_EQUAL(sent.size(), 1U);                        // none without protection
  const Bytes truncated = frame(0xd0U, station, { 0x08, 0x00, 0xab });
  IS_TRUE(receive(q, truncated, true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_EQUAL(sent.size(), 1U);
  const Bytes otherAction = frame(0xd0U, station, { 0x04, 0x00, 0xab, 0xcd });
  IS_TRUE(receive(q, otherAction, true, 0U) == ApSaQuery::Verdict::Pass);
  END_IT
}

bool test_comeback_kept() {
  IT("refuses a protected station's association for now, and keeps it when it answers the query");
  ApSaQuery q(callbacks());
  IS_TRUE(receive(q, frame(0x00U, station, assocBody), false, 0U) == ApSaQuery::Verdict::Pass);
  IS_EQUAL(sent.size(), 0U);
  IS_TRUE(receive(q, frame(0x20U, station, assocBody), true, 0U) == ApSaQuery::Verdict::Comeback);
  IS_EQUAL(sent.size(), 1U);
  IS_TRUE(sent[0].body == Bytes({ 0x08, 0x00, 0x10, 0x11 }));
  IS_TRUE(q.running(station.data()));
  IS_TRUE(receive(q, frame(0x00U, station, assocBody), true, 50U) == ApSaQuery::Verdict::Comeback);
  IS_EQUAL(sent.size(), 1U);                        // one query at a time
  IS_TRUE(receive(q, frame(0xd0U, station, { 0x08, 0x01, 0x10, 0x12 }), true, 60U) == ApSaQuery::Verdict::Consumed);
  IS_TRUE(q.running(station.data()));               // not its identifier
  IS_TRUE(receive(q, frame(0xd0U, other, { 0x08, 0x01, 0x10, 0x11 }), true, 60U) == ApSaQuery::Verdict::Consumed);
  IS_TRUE(q.running(station.data()));               // not from it
  IS_TRUE(receive(q, frame(0xd0U, station, { 0x08, 0x01, 0x10, 0x11 }), true, 70U) == ApSaQuery::Verdict::Consumed);
  IS_FALSE(q.running(station.data()));
  IS_FALSE(q.tick(5000U));
  IS_EQUAL(expired.size(), 0U);
  END_IT
}

bool test_comeback_expires() {
  IT("retransmits the query and reports a station that stays silent past the timeout");
  ApSaQuery q(callbacks());
  IS_TRUE(receive(q, frame(0x00U, station, assocBody), true, 1000U) == ApSaQuery::Verdict::Comeback);
  IS_TRUE(q.tick(1000U + ApSaQuery::retryMs - 1U));
  IS_EQUAL(sent.size(), 1U);
  IS_TRUE(q.tick(1000U + ApSaQuery::retryMs));
  IS_EQUAL(sent.size(), 2U);
  IS_TRUE(sent[1].body == sent[0].body);
  IS_TRUE(q.tick(1000U + ApSaQuery::timeoutMs - 1U));
  IS_EQUAL(expired.size(), 0U);
  IS_FALSE(q.tick(1000U + ApSaQuery::timeoutMs));
  IS_EQUAL(expired.size(), 1U);
  IS_TRUE(expired[0] == station);
  IS_FALSE(q.running(station.data()));
  END_IT
}

bool test_query_waits_for_the_channel() {
  IT("gives a station its full time to answer once the radio is back on its channel");
  ApSaQuery q(callbacks());
  onChannel = false;
  IS_TRUE(receive(q, frame(0x00U, station, assocBody), true, 0U) == ApSaQuery::Verdict::Comeback);
  for(uint32_t t = 0U; t < 3000U; t += 100U) { IS_TRUE(q.tick(t)); }
  IS_EQUAL(sent.size(), 0U);
  onChannel = true;
  for(uint32_t t = 3000U; t < 3700U; t += 100U) { IS_TRUE(q.tick(t)); }
  IS_TRUE(sent.size() >= 2U);
  IS_EQUAL(expired.size(), 0U);
  IS_FALSE(q.tick(5000U));
  IS_EQUAL(expired.size(), 1U);
  END_IT
}

bool test_forget_and_limit() {
  IT("drops a departed station's query, and runs one per station up to the limit");
  ApSaQuery q(callbacks());
  Bytes address = station;
  for(size_t i = 0U; i <= ApSaQuery::maxQueries; i++) {
    address[5] = static_cast<uint8_t>(0x40U + i);
    IS_TRUE(receive(q, frame(0x00U, address, assocBody), true, 0U) == ApSaQuery::Verdict::Comeback);
  }
  IS_EQUAL(sent.size(), ApSaQuery::maxQueries);
  IS_FALSE(q.running(address.data()));
  address[5] = 0x40U;
  q.forget(address.data());
  IS_FALSE(q.running(address.data()));
  IS_FALSE(q.tick(ApSaQuery::timeoutMs));
  IS_EQUAL(expired.size(), ApSaQuery::maxQueries - 1U);
  END_IT
}

bool test_authentication_kept() {
  IT("answers a protected station's open-system authentication without letting it through, and drops any other");
  ApSaQuery q(callbacks());
  const Bytes open = { 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 };
  IS_TRUE(receive(q, frame(0xb0U, station, open), false, 0U) == ApSaQuery::Verdict::Pass);
  IS_TRUE(receive(q, frame(0xb0U, station, open), true, 0U) == ApSaQuery::Verdict::Authenticated);
  IS_TRUE(receive(q, frame(0xb0U, station, { 0x01, 0x00, 0x01, 0x00, 0x00, 0x00 }), true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_TRUE(receive(q, frame(0xb0U, station, { 0x00, 0x01, 0x01, 0x00, 0x00, 0x00 }), true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_TRUE(receive(q, frame(0xb0U, station, { 0x00, 0x00, 0x03, 0x00, 0x00, 0x00 }), true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_TRUE(receive(q, frame(0xb0U, station, { 0x00, 0x00, 0x01, 0x01, 0x00, 0x00 }), true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_TRUE(receive(q, frame(0xb0U, station, { 0x00, 0x00, 0x01, 0x00, 0x00 }), true, 0U) == ApSaQuery::Verdict::Consumed);
  IS_EQUAL(sent.size(), 0U);
  IS_FALSE(q.running(station.data()));
  uint8_t body[ApSaQuery::authResponseLength];
  memset(body, 0xff, sizeof(body));
  ApSaQuery::authResponse(body);
  IS_TRUE(Bytes(body, body + sizeof(body)) == Bytes({ 0x00, 0x00, 0x02, 0x00, 0x00, 0x00 }));
  END_IT
}

bool test_comeback_body() {
  IT("builds the refusal with status 30 and a Timeout Interval element carrying the comeback time");
  uint8_t body[ApSaQuery::comebackLength];
  ApSaQuery::comebackResponse(body);
  const Bytes expected = { 0x11, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x38, 0x05, 0x03, 0x14, 0x05, 0x00, 0x00 };
  IS_TRUE(Bytes(body, body + sizeof(body)) == expected);
  END_IT
}

bool test_comeback_read() {
  IT("gives a station the comeback time of a refusal, and none without a sound element");
  uint8_t body[ApSaQuery::comebackLength];
  ApSaQuery::comebackResponse(body);
  const uint32_t tu = Ie::associationComeback(body + 6, sizeof(body) - 6U);
  IS_TRUE((tu * 1024U) / 1000U > ApSaQuery::timeoutMs);
  const Bytes wide = { 0x01, 0x01, 0x82, 0x38, 0x05, 0x03, 0x01, 0x02, 0x03, 0x04 };
  IS_EQUAL(Ie::associationComeback(wide.data(), wide.size()), 0x04030201U);
  const Bytes otherType = { 0x38, 0x05, 0x01, 0x01, 0x00, 0x00, 0x00 };
  IS_EQUAL(Ie::associationComeback(otherType.data(), otherType.size()), 0U);
  const Bytes tooShort = { 0x38, 0x04, 0x03, 0x01, 0x00, 0x00 };
  IS_EQUAL(Ie::associationComeback(tooShort.data(), tooShort.size()), 0U);
  IS_EQUAL(Ie::associationComeback(wide.data(), wide.size() - 1U), 0U);
  IS_EQUAL(Ie::associationComeback(nullptr, 0U), 0U);
  END_IT
}

bool test_a_new_query_after_the_last() {
  IT("asks a station again that associates anew after its last query ended, answered or not");
  // cppcheck-suppress useStlAlgorithm
  for(const bool answered : { false, true }) {
    ApSaQuery q(callbacks());
    const Bytes request = frame(0x00U, station, assocBody);
    IS_TRUE(receive(q, request, true, 0U) == ApSaQuery::Verdict::Comeback);
    IS_EQUAL(sent.size(), 1U);
    if(answered) {
      Bytes response = sent[0].body;
      response[1] = 2U;                              // neither a request nor a response
      IS_TRUE(receive(q, frame(0xd0U, station, response), true, 1U) == ApSaQuery::Verdict::Consumed);
      IS_TRUE(q.running(station.data()));
      response[1] = 1U;
      IS_TRUE(receive(q, frame(0xd0U, station, response), true, 1U) == ApSaQuery::Verdict::Consumed);
    } else {
      IS_FALSE(q.tick(ApSaQuery::timeoutMs));
    }
    IS_FALSE(q.running(station.data()));
    q.forget(station.data());                        // nothing left to forget
    IS_TRUE(receive(q, request, true, 2000U) == ApSaQuery::Verdict::Comeback);
    IS_EQUAL(sent.size(), 2U);
    IS_TRUE(q.running(station.data()));
  }
  END_IT
}

bool test_cut_frames() {
  IT("passes a frame without a whole header or category, and answers no cut query");
  ApSaQuery q(callbacks());
  const Bytes request = frame(0xd0U, station, { 0x08, 0x00, 0xab, 0xcd });
  for(size_t length = 0U; length < request.size(); length++) {
    const Bytes cut(request.begin(), request.begin() + static_cast<Bytes::difference_type>(length));
    IS_TRUE(receive(q, cut, true, 0U) == ((length > 24U) ? ApSaQuery::Verdict::Consumed : ApSaQuery::Verdict::Pass));
  }
  Bytes notAction = request;
  notAction[0] = 0x40U;                              // a probe request whose body begins like one
  IS_TRUE(receive(q, notAction, true, 0U) == ApSaQuery::Verdict::Pass);
  IS_TRUE(sent.empty());
  END_IT
}

bool test_expires_without_a_listener() {
  IT("ends an unanswered query also when nobody asked to be told");
  ApSaQuery::Callbacks c = callbacks();
  c.expired = nullptr;
  ApSaQuery q(c);
  IS_TRUE(receive(q, frame(0x00U, station, assocBody), true, 0U) == ApSaQuery::Verdict::Comeback);
  IS_FALSE(q.tick(ApSaQuery::timeoutMs));
  IS_FALSE(q.running(station.data()));
  END_IT
}

int main() {
  SUITE("ApSaQuery");
  test_answers_request();
  test_comeback_kept();
  test_comeback_expires();
  test_query_waits_for_the_channel();
  test_forget_and_limit();
  test_comeback_body();
  test_comeback_read();
  test_authentication_kept();
  test_a_new_query_after_the_last();
  test_cut_frames();
  test_expires_without_a_listener();
  FINISH
}
