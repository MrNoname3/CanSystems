#include <mbedtls/ssl.h>
#include "BDDTest.h"
#include <memory>
#include <time.h>
#include <vector>

// Which certificates end the handshake, and the state a refused one leaves behind.

struct sslclient_context {
  int32_t last_error = 0;
  mbedtls_ssl_context ssl_ctx{};
  mbedtls_x509_crt ca_cert{};
  std::vector<mbedtls_x509_crt*> chain;                             // What the verification walks, the trusted end first.
};

/// @brief The verification without a calendar: only the hook can object.
int ssl_starttls_handshake(sslclient_context* client) {
  uint32_t flags = 0U;
  int32_t depth = static_cast<int32_t>(client->chain.size());
  for(mbedtls_x509_crt* certificate : client->chain) {
    depth--;
    if(client->ssl_ctx.verify != nullptr) { (void)client->ssl_ctx.verify(client->ssl_ctx.verifyArgument, certificate, depth, &flags); }
  }
  return (flags == 0U) ? 3 : -0x2700;
}

#include "dateCheckingTlsClient.hpp"

namespace {
  constexpr time_t hour = 3600;
  constexpr time_t day = 24 * hour;

  /// @brief Stands in for the core's client.
  class FakeTls {
  public:
    virtual ~FakeTls() = default;
    virtual int connect(const char* /*host*/, uint16_t /*port*/) {
      plainStart = _stillinPlainStart;
      sslclient->ssl_ctx = {};
      up = reachable;
      return reachable ? 1 : 0;
    }
    void setPlainStart() { _stillinPlainStart = true; }
    void stop() { up = false; }

    sslclient_context& context() { return *sslclient; }
    bool inPlainStart() const { return _stillinPlainStart; }

    bool reachable = true;
    bool plainStart = false;                                        // Whether connect() was told to leave the handshake out.
    bool up = false;

  protected:
    std::shared_ptr<sslclient_context> sslclient = std::make_shared<sslclient_context>();
    bool _stillinPlainStart = false;
  };

  using Client = DateCheckingTlsClient<FakeTls>;

  mbedtls_x509_time at(time_t moment) {
    struct tm utc{};
    (void)gmtime_r(&moment, &utc);
    return { utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec };
  }

  mbedtls_x509_crt valid(time_t from, time_t to) {
    const time_t now = time(nullptr);
    return { at(now + from), at(now + to), nullptr };
  }

  /// @brief Connects to a server whose certificate has the given dates.
  int32_t connectWith(Client& client, mbedtls_x509_crt leaf) {
    client.context().chain = { &client.context().ca_cert, &leaf };
    client.context().ca_cert = valid(-day, day);
    const int32_t result = client.connect("broker", 1U);
    client.context().chain.clear();
    return result;
  }
}  // namespace

bool test_a_certificate_in_its_period_is_accepted() {
  IT("a certificate within its period connects, up to the hour");
  Client client;
  IS_EQUAL(connectWith(client, valid(-day, day)), 1);
  IS_EQUAL(connectWith(client, valid(-hour, hour)), 1);
  IS_EQUAL(connectWith(client, valid(-400 * day, 400 * day)), 1);
  IS_TRUE(client.up);
  IS_TRUE(client.plainStart);
  IS_FALSE(client.inPlainStart());
  END_IT
}

bool test_an_expired_certificate_is_refused() {
  IT("an expired certificate ends the connection and leaves the error to report");
  // cppcheck-suppress useStlAlgorithm ; each value is its own assertion
  for(const time_t since : { hour, day, 40 * day, 400 * day }) {
    Client client;
    IS_EQUAL(connectWith(client, valid(-500 * day, -since)), 0);
    IS_FALSE(client.up);
    IS_FALSE(client.inPlainStart());
    IS_EQUAL(client.context().last_error, -0x2700);
  }
  END_IT
}

bool test_a_certificate_from_the_future_is_refused() {
  IT("a certificate that is not valid yet is refused");
  // cppcheck-suppress useStlAlgorithm ; each value is its own assertion
  for(const time_t until : { hour, day, 40 * day, 400 * day }) {
    Client client;
    IS_EQUAL(connectWith(client, valid(until, 500 * day)), 0);
    IS_FALSE(client.up);
  }
  END_IT
}

bool test_an_intermediate_is_checked_and_an_anchor_is_not() {
  IT("an expired intermediate is refused, an expired member of the trust store is not");
  mbedtls_x509_crt leaf = valid(-day, day);
  mbedtls_x509_crt intermediate = valid(-2 * day, -day);
  mbedtls_x509_crt secondAnchor = valid(-2 * day, -day);
  Client client;
  client.context().ca_cert = valid(-2 * day, -day);
  client.context().ca_cert.next = &secondAnchor;
  client.context().chain = { &client.context().ca_cert, &leaf };
  IS_EQUAL(client.connect("broker", 1U), 1);
  client.context().chain = { &secondAnchor, &leaf };
  IS_EQUAL(client.connect("broker", 1U), 1);
  client.context().chain = { &secondAnchor, &intermediate, &leaf };
  IS_EQUAL(client.connect("broker", 1U), 0);
  END_IT
}

bool test_an_unreachable_server_fails() {
  IT("a connection that never opened fails without a handshake");
  Client client;
  client.reachable = false;
  IS_EQUAL(connectWith(client, valid(-day, day)), 0);
  IS_FALSE(client.inPlainStart());
  IS_EQUAL(client.context().last_error, 0);
  END_IT
}

int main() {
  SUITE("DateCheckingTlsClient");
  test_a_certificate_in_its_period_is_accepted();
  test_an_expired_certificate_is_refused();
  test_a_certificate_from_the_future_is_refused();
  test_an_intermediate_is_checked_and_an_anchor_is_not();
  test_an_unreachable_server_fails();
  FINISH
}
