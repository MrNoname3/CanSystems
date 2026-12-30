#include "PubSubClient.h"
#include "ShimClient.h"
#include "Buffer.h"
#include "BDDTest.h"
#include "trace.h"

uint8_t server[] = { 172U, 16U, 0U, 2U };

void callback([[maybe_unused]] char* topic, [[maybe_unused]] uint8_t* payload, [[maybe_unused]] uint32_t length) {
  // handle message arrived
}

bool test_connect_fails_no_network() {
  IT("fails to connect if underlying client doesn't connect");
  ShimClient shimClient;
  shimClient.setAllowConnect(false);
  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECT_FAILED);
  END_IT
}

bool test_connect_fails_on_no_response() {
  IT("fails to connect if no response received after 15 seconds");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);
  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTION_TIMEOUT);
  END_IT
}

bool test_connect_properly_formatted() {
  IT("sends a properly formatted connect packet and succeeds");
  ShimClient shimClient;

  shimClient.setAllowConnect(true);
  const uint8_t expectServer[] = { 172U, 16U, 0U, 2U };
  shimClient.expectConnect(expectServer, 1883);
  const uint8_t connect[] = { 0x10U, 0x18U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0x2U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };

  shimClient.expect(connect, 26U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::DISCONNECTED);

  bool rc = client.connect("client_test1");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTED);

  END_IT
}

bool test_connect_properly_formatted_hostname() {
  IT("accepts a hostname");
  ShimClient shimClient;

  shimClient.setAllowConnect(true);
  shimClient.expectConnect("localhost", 1883U);
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.respond(connack, 4U);

  PubSubClient client("localhost", 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}

bool test_connect_fails_on_bad_rc() {
  IT("fails to connect if a bad return code is received");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x01U };
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);

  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECT_BAD_PROTOCOL);

  END_IT
}

bool test_connect_non_clean_session() {
  IT("sends a properly formatted non-clean session connect packet and succeeds");
  ShimClient shimClient;

  shimClient.setAllowConnect(true);
  const uint8_t expectServer[] = { 172U, 16U, 0U, 2U };
  shimClient.expectConnect(expectServer, 1883);
  const uint8_t connect[] = { 0x10U, 0x18U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0x0U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };

  shimClient.expect(connect, 26U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::DISCONNECTED);

  bool rc = client.connect("client_test1", nullptr, nullptr, nullptr, 0U, false, nullptr, false);
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTED);

  END_IT
}

bool test_connect_accepts_username_password() {
  IT("accepts a username and password");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connect[] = { 0x10U, 0x24U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0xc2U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U, 0x0U, 0x4U, 0x75U, 0x73U, 0x65U, 0x72U, 0x0U, 0x4U, 0x70U, 0x61U, 0x73U, 0x73U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.expect(connect, 0x26U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1", "user", "pass");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}

bool test_connect_accepts_username_no_password() {
  IT("accepts a username but no password");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connect[] = { 0x10U, 0x1eU, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0x82U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U, 0x0U, 0x4U, 0x75U, 0x73U, 0x65U, 0x72U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.expect(connect, 0x20U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1", "user", nullptr);
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}
bool test_connect_accepts_username_blank_password() {
  IT("accepts a username and blank password");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connect[] = { 0x10U, 0x20U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0xc2U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U, 0x0U, 0x4U, 0x75U, 0x73U, 0x65U, 0x72U, 0x0U, 0x0U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.expect(connect, 0x22U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1", "user", "");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}

bool test_connect_ignores_password_no_username() {
  IT("ignores a password but no username");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connect[] = { 0x10U, 0x18U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0x2U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.expect(connect, 26U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1", nullptr, "pass");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}

bool test_connect_with_will() {
  IT("accepts a will");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connect[] = { 0x10U, 0x30U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0xeU, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U, 0x0U, 0x9U, 0x77U, 0x69U, 0x6cU, 0x6cU, 0x54U, 0x6fU, 0x70U, 0x69U, 0x63U, 0x0U, 0xbU, 0x77U, 0x69U, 0x6cU, 0x6cU, 0x4dU, 0x65U, 0x73U, 0x73U, 0x61U, 0x67U, 0x65U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.expect(connect, 0x32U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1", "willTopic", 1U, false, "willMessage");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}

bool test_connect_with_will_username_password() {
  IT("accepts a will, username and password");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connect[] = { 0x10U, 0x40U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0xceU, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U, 0x0U, 0x9U, 0x77U, 0x69U, 0x6cU, 0x6cU, 0x54U, 0x6fU, 0x70U, 0x69U, 0x63U, 0x0U, 0xbU, 0x77U, 0x69U, 0x6cU, 0x6cU, 0x4dU, 0x65U, 0x73U, 0x73U, 0x61U, 0x67U, 0x65U, 0x0U, 0x4U, 0x75U, 0x73U, 0x65U, 0x72U, 0x0U, 0x8U, 0x70U, 0x61U, 0x73U, 0x73U, 0x77U, 0x6fU, 0x72U, 0x64U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.expect(connect, 0x42U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1", "user", "password", "willTopic", 1U, false, "willMessage");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  END_IT
}

bool test_connect_disconnect_connect() {
  IT("connects, disconnects and connects again");
  ShimClient shimClient;

  shimClient.setAllowConnect(true);
  const uint8_t expectServer[] = { 172U, 16U, 0U, 2U };
  shimClient.expectConnect(expectServer, 1883);
  const uint8_t connect[] = { 0x10U, 0x18U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0x2U, 0x0U, 0xfU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };

  shimClient.expect(connect, 26U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);

  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::DISCONNECTED);

  bool rc = client.connect("client_test1");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTED);

  const uint8_t disconnect[] = { 0xE0U, 0x00U };
  shimClient.expect(disconnect, 2U);

  client.disconnect();

  IS_FALSE(client.connected());
  IS_FALSE(shimClient.connected());
  IS_FALSE(shimClient.error());

  state = client.state();
  IS_TRUE(state == PubSubClient::State::DISCONNECTED);

  shimClient.expect(connect, 26U);
  shimClient.respond(connack, 4U);
  rc = client.connect("client_test1");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());
  state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTED);

  END_IT
}

bool test_connect_custom_keepalive() {
  IT("sends a properly formatted connect packet with custom keepalive value");
  ShimClient shimClient;

  shimClient.setAllowConnect(true);
  const uint8_t expectServer[] = { 172U, 16U, 0U, 2U };
  shimClient.expectConnect(expectServer, 1883U);

  // Set keepalive to 300secs == 0x01 0x2c
  const uint8_t connect[] = { 0x10U, 0x18U, 0x0U, 0x4U, 0x4dU, 0x51U, 0x54U, 0x54U, 0x4U, 0x2U, 0x01U, 0x2cU, 0x0U, 0xcU, 0x63U, 0x6cU, 0x69U, 0x65U, 0x6eU, 0x74U, 0x5fU, 0x74U, 0x65U, 0x73U, 0x74U, 0x31U };
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };

  shimClient.expect(connect, 26U);
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::DISCONNECTED);

  client.setKeepAlive(300U);

  bool rc = client.connect("client_test1");
  IS_TRUE(rc);
  IS_FALSE(shimClient.error());

  state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTED);

  END_IT
}

bool test_connect_fails_when_the_packet_is_not_taken() {
  IT("fails to connect when the client does not take the whole connect packet");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);
  shimClient.failNextWrites(1U);
  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECTION_LOST);
  END_IT
}

bool test_connect_answer_that_is_not_a_connack() {
  IT("ends the session when the connect answer is a CONNACK of the wrong size");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  // A packet the broker finished sending, but not one that can say whether the connect was taken.
  const uint8_t truncated[] = { 0x20U, 0x01U, 0x00U };
  shimClient.respond(truncated, 3U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::PROTOCOL_ERROR);
  END_IT
}

bool test_connect_answer_of_the_right_size_but_the_wrong_type() {
  IT("ends the session when a packet the size of a CONNACK is not one");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  // A PUBACK for message 0x1200: four bytes long, and a zero where the return code is read from.
  const uint8_t puback[] = { 0x40U, 0x02U, 0x12U, 0x00U };
  shimClient.respond(puback, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::PROTOCOL_ERROR);
  IS_FALSE(client.connected());
  END_IT
}

bool test_connect_answer_whose_acknowledge_flags_are_not_clear() {
  IT("ends the session on a CONNACK offering a session, and on one with a reserved bit set");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  PubSubClient client(server, 1883U, callback, shimClient);

  // Session Present set over a connect that asked for a clean session, which is answered with that
  // bit clear [MQTT-3.2.2-1]; a broker setting it here has broken the rule.
  const uint8_t sessionPresent[] = { 0x20U, 0x02U, 0x01U, 0x00U };
  shimClient.respond(sessionPresent, 4U);
  IS_FALSE(client.connect("client_test1"));
  IS_TRUE(client.state() == PubSubClient::State::PROTOCOL_ERROR);
  IS_FALSE(client.connected());

  // A reserved bit of the same byte, which no conforming broker sets.
  const uint8_t reservedBit[] = { 0x20U, 0x02U, 0x80U, 0x00U };
  shimClient.respond(reservedBit, 4U);
  IS_FALSE(client.connect("client_test1"));
  IS_TRUE(client.state() == PubSubClient::State::PROTOCOL_ERROR);
  IS_FALSE(client.connected());

  END_IT
}

bool test_connect_accepts_the_session_the_broker_kept() {
  IT("accepts a session the broker kept where a clean one was not asked for");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  PubSubClient client(server, 1883U, callback, shimClient);

  // CleanSession 0 asks the broker to keep this client's state, and a broker holding some says so
  // in the acknowledge flags [MQTT-3.2.2-2]. Every reconnect after the first is answered this way.
  const uint8_t sessionPresent[] = { 0x20U, 0x02U, 0x01U, 0x00U };
  shimClient.respond(sessionPresent, 4U);
  IS_TRUE(client.connect("client_test1", nullptr, nullptr, nullptr, 0U, false, nullptr, false));
  IS_TRUE(client.state() == PubSubClient::State::CONNECTED);
  IS_TRUE(client.connected());

  // The reserved bits beside it stay out of bounds whatever the CONNECT asked for.
  client.disconnect();
  const uint8_t reservedBit[] = { 0x20U, 0x02U, 0x03U, 0x00U };
  shimClient.respond(reservedBit, 4U);
  IS_FALSE(client.connect("client_test1", nullptr, nullptr, nullptr, 0U, false, nullptr, false));
  IS_TRUE(client.state() == PubSubClient::State::PROTOCOL_ERROR);
  IS_FALSE(client.connected());

  END_IT
}

bool test_connect_reports_the_packet_that_would_not_fit() {
  IT("reports the connect packet that did not fit rather than what ended the session before it");
  ShimClient shimClient;

  PubSubClient client(server, 1883U, callback, shimClient);

  // A first connect that fails on its own account, so the state the second one leaves behind can
  // be told from the one it started with.
  shimClient.setAllowConnect(false);
  IS_FALSE(client.connect("client_test1"));
  IS_TRUE(client.state() == PubSubClient::State::CONNECT_FAILED);

  // A client id with nowhere to go: the packet builder stops the client and gives up, and the
  // caller is owed the reason this connect failed, not the reason the last one did.
  shimClient.setAllowConnect(true);
  IS_TRUE(client.setBufferSize(20U));
  IS_FALSE(client.connect("an identifier far past what twenty bytes can frame"));
  IS_TRUE(client.state() == PubSubClient::State::PACKET_TOO_LARGE);
  IS_FALSE(client.connected());
  // Nothing went out: the packet was never finished.
  IS_EQUAL(shimClient.received(), static_cast<uint16_t>(0U));

  END_IT
}

bool test_connect_opens_a_connection_of_its_own() {
  IT("opens a connection for the CONNECT rather than sending it down one already open");
  ShimClient shimClient;
  // A socket open without a session behind it, and a link that will not give another. Reusing the
  // one that is there would put a second CONNECT on it, which [MQTT-3.1.0-2] has the broker close
  // the connection over; the connect is refused here instead, where the caller can see why.
  shimClient.setAllowConnect(false);
  shimClient.setConnected(true);

  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  IS_FALSE(client.connect("client_test1"));
  IS_TRUE(client.state() == PubSubClient::State::CONNECT_FAILED);
  IS_FALSE(client.connected());
  // Nothing was written down the socket that was open.
  IS_EQUAL(shimClient.received(), static_cast<uint16_t>(0U));

  END_IT
}

bool test_connect_refuses_a_will_qos_it_cannot_send() {
  IT("refuses a will qos that does not fit the two bits kept for it");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  // 3 is not a level the standard has, and the bits it needs belong to the flags next to it.
  bool rc = client.connect("client_test1", "willTopic", 3U, false, "willMessage");
  IS_FALSE(rc);
  // Refused on the arguments alone: the broker is never asked.
  IS_EQUAL(shimClient.received(), 0U);

  END_IT
}

bool test_connect_refused_with_an_undefined_code() {
  IT("reports a refusal the standard gives no name to");
  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  // 6 and up are reserved: a broker using one has still refused, and saying so beats carrying the
  // number itself in a state that has no such value.
  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x06U };
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);
  bool rc = client.connect("client_test1");
  IS_FALSE(rc);
  PubSubClient::State state = client.state();
  IS_TRUE(state == PubSubClient::State::CONNECT_REFUSED);

  END_IT
}

bool test_connect_refuses_a_client_id_it_cannot_send() {
  IT("refuses a missing client id, and an empty one outside a clean session");

  ShimClient shimClient;
  shimClient.setAllowConnect(true);

  const uint8_t connack[] = { 0x20U, 0x02U, 0x00U, 0x00U };
  shimClient.respond(connack, 4U);

  PubSubClient client(server, 1883U, callback, shimClient);

  // Every CONNECT carries a client id [MQTT-3.1.3-3]; measuring the length of one that is not
  // there is the first thing the packet builder would do.
  IS_FALSE(client.connect(nullptr));
  // An empty id asks the broker to name this client, which it only does for a clean session
  // [MQTT-3.1.3-7]; with CleanSession 0 it answers 0x02 and closes the connection.
  IS_FALSE(client.connect("", nullptr, nullptr, nullptr, 0U, false, nullptr, false));

  // The same empty id is accepted where the standard allows it.
  IS_TRUE(client.connect("", nullptr, nullptr, nullptr, 0U, false, nullptr, true));

  IS_FALSE(shimClient.error());

  END_IT
}

// Tries one CONNECT with a string that does not fit, and says whether it was refused as such.
static bool refusesToConnect(const char* user, const char* pass, const char* willTopic, const char* willMessage) {
  ShimClient shimClient;
  shimClient.setAllowConnect(true);
  PubSubClient client(server, 1883U, callback, shimClient);
  if(client.connect("id", user, pass, willTopic, 0U, false, willMessage)) { return false; }
  return (client.state() == PubSubClient::State::PACKET_TOO_LARGE) && (shimClient.received() == 0U);
}

bool test_connect_checks_the_length_of_every_string() {
  IT("a will, a user name or a password that does not fit ends the connect before anything is sent");
  // Each case leaves room for every string before the long one, so that each has its own check.
  static char longText[MQTT_MAX_PACKET_SIZE + 100U];
  memset(longText, 'a', sizeof(longText) - 1U);
  IS_TRUE(refusesToConnect(nullptr, nullptr, longText, "m"));
  IS_TRUE(refusesToConnect(nullptr, nullptr, "t", longText));
  IS_TRUE(refusesToConnect(longText, nullptr, nullptr, nullptr));
  IS_TRUE(refusesToConnect("u", longText, nullptr, nullptr));
  END_IT
}

bool test_the_buffer_is_not_made_larger_than_it_is() {
  IT("refuses a buffer size of zero and one past the storage behind it");
  ShimClient shimClient;
  PubSubClient client(server, 1883U, callback, shimClient);
  IS_FALSE(client.setBufferSize(0U));
  IS_FALSE(client.setBufferSize(MQTT_MAX_PACKET_SIZE + 1U));
  IS_TRUE(client.setBufferSize(MQTT_MAX_PACKET_SIZE));

  END_IT
}

int main() {
  SUITE("Connect");

  test_connect_fails_no_network();
  test_connect_fails_on_no_response();
  test_connect_answer_that_is_not_a_connack();
  test_connect_answer_of_the_right_size_but_the_wrong_type();
  test_connect_answer_whose_acknowledge_flags_are_not_clear();
  test_connect_accepts_the_session_the_broker_kept();
  test_connect_fails_when_the_packet_is_not_taken();
  test_connect_opens_a_connection_of_its_own();
  test_connect_reports_the_packet_that_would_not_fit();

  test_connect_properly_formatted();
  test_connect_non_clean_session();
  test_connect_accepts_username_password();
  test_connect_fails_on_bad_rc();
  test_connect_refused_with_an_undefined_code();
  test_connect_refuses_a_client_id_it_cannot_send();
  test_connect_properly_formatted_hostname();

  test_connect_accepts_username_no_password();
  test_connect_accepts_username_blank_password();
  test_connect_ignores_password_no_username();
  test_connect_with_will();
  test_connect_refuses_a_will_qos_it_cannot_send();
  test_connect_with_will_username_password();
  test_connect_disconnect_connect();

  test_connect_custom_keepalive();
  test_connect_checks_the_length_of_every_string();
  test_the_buffer_is_not_made_larger_than_it_is();
  FINISH
}
