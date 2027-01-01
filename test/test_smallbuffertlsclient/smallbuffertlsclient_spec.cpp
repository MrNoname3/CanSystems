#include "smallBufferTlsClient.hpp"
#include "BDDTest.h"
#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <vector>

// Which receive buffer each connection gets, and what is left to report after a failed one.

namespace {
  /// @brief Stands in for the core's client: answers each connect() from a script.
  class FakeTls {
  public:
    struct Attempt {
      int32_t result;
      int32_t error;
      int32_t agreed;
      uint8_t up;
    };

    virtual ~FakeTls() = default;

    virtual int connect(const char* /*host*/, uint16_t /*port*/) {
      received.push_back(receiveSize);
      current = script.at(received.size() - 1U);
      return current.result;
    }
    void setBufferSizes(int receive, int send) {
      receiveSize = receive;
      sendSize = send;
    }
    int getMFLNStatus() const { return current.agreed; }
    uint8_t connected() const { return current.up; }
    int getLastSSLError(char* text, size_t size) const {
      (void)snprintf(text, size, "error %d", current.error);
      return current.error;
    }
    bool stop() {
      stops++;
      current = {};
      return true;
    }

    virtual size_t write(const uint8_t* /*data*/, size_t size) {
      writes++;
      setFakeMillis(millis() + writeTakesMs);
      return takes ? size : 0U;
    }
    virtual size_t write(uint8_t value) { return write(&value, 1U); }

    uint32_t writes = 0U;
    uint32_t writeTakesMs = 0U;
    bool takes = true;
    std::vector<Attempt> script;
    std::vector<int32_t> received;                                  // Receive buffer of each connect().
    int32_t receiveSize = 0;
    int32_t sendSize = 0;
    int32_t stops = 0;

  private:
    Attempt current{};
  };

  using Client = SmallBufferTlsClient<FakeTls, 2500U>;
  constexpr FakeTls::Attempt agreed = { 1, 0, 1, 1U };
  constexpr FakeTls::Attempt ignored = { 1, 0, 0, 1U };
}  // namespace

bool test_an_agreeing_server_gets_the_small_buffer() {
  IT("a server that agrees to small records is connected to once, with the small buffer");
  Client client;
  client.script = { agreed, agreed };
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_TRUE((client.received == std::vector<int32_t>{ Client::smallSize, Client::smallSize }));
  IS_EQUAL(client.sendSize, Client::smallSize);
  IS_EQUAL(client.stops, 0);
  IS_FALSE(client.usesFullBuffer());
  END_IT
}

bool test_a_server_that_ignores_the_offer_gets_the_full_buffer() {
  IT("a server that ignores the offer is connected to again with the full buffer, and only once");
  Client client;
  client.script = { ignored, ignored, ignored };
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_EQUAL(client.stops, 1);
  IS_TRUE(client.usesFullBuffer());
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_TRUE((client.received == std::vector<int32_t>{ Client::smallSize, Client::fullSize, Client::fullSize }));
  END_IT
}

bool test_a_large_record_in_the_handshake_gets_the_full_buffer() {
  IT("a record too large for the buffer during the handshake brings the full buffer");
  Client client;
  client.script = { { 0, 6, 0, 0U }, ignored };
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_TRUE((client.received == std::vector<int32_t>{ Client::smallSize, Client::fullSize }));
  IS_EQUAL(client.getConnectError(), 0);
  END_IT
}

bool test_a_large_record_nobody_vouched_for_is_forgotten() {
  IT("a large record from a peer that never completed a handshake does not keep the full buffer");
  Client client;
  client.script = { { 0, 6, 0, 0U }, { 0, 6, 0, 0U }, agreed };
  IS_EQUAL(client.connect("broker", 1U), 0);
  IS_FALSE(client.usesFullBuffer());
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_TRUE((client.received == std::vector<int32_t>{ Client::smallSize, Client::fullSize, Client::smallSize }));
  END_IT
}

bool test_a_refused_offer_is_remembered_when_the_second_connect_fails() {
  IT("an offer the server itself turned down stays turned down when the second connect fails");
  Client client;
  client.script = { ignored, { 0, 62, 0, 0U }, ignored };
  IS_EQUAL(client.connect("broker", 1U), 0);
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_TRUE((client.received == std::vector<int32_t>{ Client::smallSize, Client::fullSize, Client::fullSize }));
  END_IT
}

bool test_any_other_failure_is_not_retried() {
  IT("a failure that is not about the record size is reported, not retried");
  Client client;
  client.script = { { 0, 62, 0, 0U } };
  IS_EQUAL(client.connect("broker", 1U), 0);
  IS_EQUAL(client.received.size(), 1U);
  IS_FALSE(client.usesFullBuffer());
  END_IT
}

bool test_a_link_that_drops_at_once_is_not_retried() {
  IT("a link that drops right after the handshake does not count as a refused offer");
  Client client;
  client.script = { { 1, 0, 0, 0U } };
  IS_EQUAL(client.connect("broker", 1U), 1);
  IS_EQUAL(client.received.size(), 1U);
  IS_FALSE(client.usesFullBuffer());
  END_IT
}

bool test_the_error_outlives_stop() {
  IT("the error of a failed connect is still there after stop()");
  Client client;
  client.script = { { 0, 62, 0, 0U } };
  IS_EQUAL(client.connect("broker", 1U), 0);
  (void)client.stop();
  IS_EQUAL(client.getConnectError(), 62);
  IS_EQUAL(strcmp(client.getConnectErrorText(), "error 62"), 0);
  END_IT
}

bool test_a_stalled_link_is_waited_for_once() {
  IT("a send that waited in vain is the last to try, until told to or connected again");
  Client client;
  client.script = { agreed, agreed };
  const uint8_t data[3] = { 1U, 2U, 3U };
  (void)client.connect("broker", 1U);
  client.takes = false;
  client.writeTakesMs = 2499U;                                      // Refused, but not for want of room.
  IS_EQUAL(client.write(data, sizeof(data)), 0U);
  client.writeTakesMs = 2500U;
  IS_EQUAL(client.write(data, sizeof(data)), 0U);
  IS_EQUAL(client.writes, 2U);
  client.takes = true;
  IS_EQUAL(client.write(data, sizeof(data)), 0U);
  IS_EQUAL(client.write(uint8_t{ 1U }), 0U);
  IS_EQUAL(client.writes, 2U);
  client.retryStalled();
  IS_EQUAL(client.write(data, sizeof(data)), 3U);                   // Slow, but taken.
  IS_EQUAL(client.write(uint8_t{ 1U }), 1U);
  client.takes = false;
  (void)client.write(data, sizeof(data));
  client.takes = true;
  (void)client.connect("broker", 1U);
  IS_EQUAL(client.write(data, sizeof(data)), 3U);
  END_IT
}

int main() {
  SUITE("SmallBufferTlsClient");
  test_an_agreeing_server_gets_the_small_buffer();
  test_a_server_that_ignores_the_offer_gets_the_full_buffer();
  test_a_large_record_in_the_handshake_gets_the_full_buffer();
  test_a_large_record_nobody_vouched_for_is_forgotten();
  test_a_refused_offer_is_remembered_when_the_second_connect_fails();
  test_any_other_failure_is_not_retried();
  test_a_link_that_drops_at_once_is_not_retried();
  test_the_error_outlives_stop();
  test_a_stalled_link_is_waited_for_once();
  FINISH
}
