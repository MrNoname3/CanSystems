#pragma once

#include <Arduino.h>    /// Arduino core functions and types.
#include "IPAddress.h"  /// IP address representation.
#include "Client.h"     /// Abstract TCP client interface.
#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
#include <functional>   /// std::function for the message callback.
#endif

#define MQTT_VERSION_3_1 3    // NOLINT(modernize-macro-to-enum) — MQTT protocol version 3.1.
#define MQTT_VERSION_3_1_1 4  // NOLINT(modernize-macro-to-enum) — MQTT protocol version 3.1.1.

// MQTT_VERSION : Pick the version.
// #define MQTT_VERSION MQTT_VERSION_3_1
#ifndef MQTT_VERSION
#define MQTT_VERSION MQTT_VERSION_3_1_1
#endif

// MQTT_MAX_PACKET_SIZE : Maximum packet size. Override with setBufferSize().
#ifndef MQTT_MAX_PACKET_SIZE
#define MQTT_MAX_PACKET_SIZE 256
#endif

// MQTT_KEEPALIVE : Keep-alive interval in seconds. Override with setKeepAlive().
#ifndef MQTT_KEEPALIVE
#define MQTT_KEEPALIVE 15
#endif

// MQTT_PING_INTERVAL : Quiet seconds before a PINGREQ is due. Override with setPingInterval().
//   Held at or below MQTT_KEEPALIVE; the gap between the two is room to ask a lost ping again.
#ifndef MQTT_PING_INTERVAL
#define MQTT_PING_INTERVAL MQTT_KEEPALIVE
#endif

// MQTT_SOCKET_TIMEOUT : Socket timeout interval in seconds. Override with setSocketTimeout().
#ifndef MQTT_SOCKET_TIMEOUT
#define MQTT_SOCKET_TIMEOUT 2
#endif

// MQTT_MAX_TRANSFER_SIZE : Limit data per network write call (needed for Arduino WiFi Shield).
//   Leave undefined to send the entire MQTT packet in a single write call.
// #define MQTT_MAX_TRANSFER_SIZE 80

/// @brief Lightweight MQTT client for embedded Arduino-compatible systems.
///
/// Supports MQTT 3.1 and 3.1.1, retain flags and Last Will. Publishing is QoS 0; an inbound
/// QoS 1 PUBLISH is acknowledged, and a subscription may ask for QoS 0 or 1.
class PubSubClient final {
private:
  // clang-format off
  enum PacketType : uint8_t {
    MQTTCONNECT     = 1U << 4U,   // Client request to connect to Server.
    MQTTCONNACK     = 2U << 4U,   // Connect Acknowledgment.
    MQTTPUBLISH     = 3U << 4U,   // Publish message.
    MQTTPUBACK      = 4U << 4U,   // Publish Acknowledgment.
    MQTTPUBREC      = 5U << 4U,   // Publish Received (assured delivery part 1).
    MQTTPUBREL      = 6U << 4U,   // Publish Release (assured delivery part 2).
    MQTTPUBCOMP     = 7U << 4U,   // Publish Complete (assured delivery part 3).
    MQTTSUBSCRIBE   = 8U << 4U,   // Client Subscribe request.
    MQTTSUBACK      = 9U << 4U,   // Subscribe Acknowledgment.
    MQTTUNSUBSCRIBE = 10U << 4U,  // Client Unsubscribe request.
    MQTTUNSUBACK    = 11U << 4U,  // Unsubscribe Acknowledgment.
    MQTTPINGREQ     = 12U << 4U,  // PING Request.
    MQTTPINGRESP    = 13U << 4U,  // PING Response.
    MQTTDISCONNECT  = 14U << 4U,  // Client is Disconnecting.
    MQTTReserved    = 15U << 4U,  // Reserved.
  };
  enum Qos : uint8_t {
    MQTTQOS0 = 0U << 1U,  // Quality of Service level 0 — at most once.
    MQTTQOS1 = 1U << 1U,  // Quality of Service level 1 — at least once.
    MQTTQOS2 = 2U << 1U,  // Quality of Service level 2 — exactly once.
  };
  // clang-format on

  static constexpr uint8_t MQTT_MAX_HEADER_SIZE = 5U;                                           // Maximum MQTT fixed + variable header size in bytes.
  static constexpr uint16_t defaultBufferSize = static_cast<uint16_t>(MQTT_MAX_PACKET_SIZE);    // Default packet buffer size.
  static constexpr uint16_t defaultKeepAlive = static_cast<uint16_t>(MQTT_KEEPALIVE);           // Default keep-alive interval in seconds.
  static constexpr uint16_t defaultSocketTimeout = static_cast<uint16_t>(MQTT_SOCKET_TIMEOUT);  // Default socket timeout in seconds.
  static constexpr uint16_t defaultPingInterval = static_cast<uint16_t>(MQTT_PING_INTERVAL);     // Default quiet time before a PINGREQ is due.
  static constexpr uint32_t pingRetryIntervalMs = 1000U;                                        // Least time between two attempts to hand the same PINGREQ over.
  static constexpr uint32_t pingReaskIntervalMs = 4000U;                                        // Least time before a ping already on the wire is asked for again.
  static constexpr uint8_t brokerPatienceNumerator = 7U;                                        // A session ends here at 7/5 of a keep-alive interval;
  static constexpr uint8_t brokerPatienceDenominator = 5U;                                      // a broker stops waiting at 3/2 of one.
  static constexpr uint8_t subscribeFailureCode = 0x80U;                                        // SUBACK return code for a filter the broker would not grant.
  static constexpr uint8_t subscribeMaxGrantedQos = 0x02U;                                      // Largest SUBACK return code that names a granted qos; every code between this and the failure one is reserved.
  static constexpr uint8_t highestNamedConnAckCode = 5U;                                        // Largest CONNACK return code the State enum has a name for.
  static constexpr uint8_t connAckSessionPresent = 0x01U;                                       // Bit 0 of the CONNACK acknowledge flags: the broker holds a session for this client id.

#if defined(ESP8266) || defined(ESP32) || defined(NATIVE_TEST)
  using MqttCallback = std::function<void(char*, uint8_t*, uint32_t)>;  // Callback type for received MQTT messages (ESP).
#else
  using MqttCallback = void (*)(char*, uint8_t*, uint32_t);  // Callback type for received MQTT messages.
#endif

public:
  /// @brief MQTT connection state codes returned by state().
  // clang-format off
  enum class State : int8_t {
    PROTOCOL_ERROR          = -7,  // A packet arrived that the standard forbids; the session was ended here.
    PACKET_TOO_LARGE        = -6,  // A packet the buffer cannot hold, arriving or being built; the session was ended here.
    CONNECT_REFUSED         = -5,  // Broker refused the connect with a code the standard leaves undefined.
    CONNECTION_TIMEOUT      = -4,  // Server did not answer within socketTimeout.
    CONNECTION_LOST         = -3,  // TCP connection dropped unexpectedly.
    CONNECT_FAILED          = -2,  // TCP connection to broker failed.
    DISCONNECTED            = -1,  // Client is not connected.
    CONNECTED               =  0,  // Successfully connected to broker.
    CONNECT_BAD_PROTOCOL    =  1,  // Broker rejected unsupported protocol version.
    CONNECT_BAD_CLIENT_ID   =  2,  // Broker rejected the client identifier.
    CONNECT_UNAVAILABLE     =  3,  // Broker is unavailable.
    CONNECT_BAD_CREDENTIALS =  4,  // Invalid username or password.
    CONNECT_UNAUTHORIZED    =  5,  // Client is not authorized to connect.
  };
  // clang-format on

  /// @brief Constructs a PubSubClient with a TCP client.
  /// @param client Reference to the TCP client used for the connection.
  explicit PubSubClient(Client& client);

  /// @brief Constructs a PubSubClient with a server IP address.
  /// @param addr Server IP address.
  /// @param port Server port number.
  /// @param client Reference to the TCP client.
  PubSubClient(const IPAddress& addr, uint16_t port, Client& client);

  /// @brief Constructs a PubSubClient with a server IP byte array and callback.
  /// @param ip Pointer to a 4-byte array holding the server IP address.
  /// @param port Server port number.
  /// @param callback Callback invoked when a message is received.
  /// @param client Reference to the TCP client.
  PubSubClient(const uint8_t* ip, uint16_t port, MqttCallback callback, Client& client);

  /// @brief Constructs a PubSubClient with a server domain name and callback.
  /// @param domain Null-terminated server domain name string.
  /// @param port Server port number.
  /// @param callback Callback invoked when a message is received.
  /// @param client Reference to the TCP client.
  PubSubClient(const char* domain, uint16_t port, MqttCallback callback, Client& client);

  /// @brief Default destructor.
  ~PubSubClient() = default;

  PubSubClient(const PubSubClient&) = delete;             // Delete copy constructor.
  PubSubClient& operator=(const PubSubClient&) = delete;  // Delete copy assignment operator.
  PubSubClient(PubSubClient&&) = delete;                  // Delete move constructor.
  PubSubClient& operator=(PubSubClient&&) = delete;       // Delete move assignment operator.

  /// @brief Sets the MQTT server by IP address.
  /// @param serverIp Server IP address.
  /// @param serverPort Server port number.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setServer(const IPAddress& serverIp, uint16_t serverPort);

  /// @brief Sets the MQTT server by IP byte array.
  /// @param serverIp Pointer to a 4-byte array holding the server IP address.
  /// @param serverPort Server port number.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setServer(const uint8_t* serverIp, uint16_t serverPort);

  /// @brief Sets the MQTT server by domain name.
  /// @param serverDomain Null-terminated server domain name.
  /// @param serverPort Server port number.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setServer(const char* serverDomain, uint16_t serverPort);

  /// @brief Sets the callback invoked when an MQTT message is received.
  /// @details Runs with the message still in the packet buffer, from loop() or from whichever call
  /// had to finish a part-read message. Publishing from it is allowed: the buffer is the callback's
  /// to overwrite by then. Calling loop() from it is not.
  /// @param messageCallback Function to call on message arrival.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setCallback(MqttCallback messageCallback);

  /// @brief Sets whether retained messages reach the callback; they do by default.
  /// @details A broker sends one on every subscribe, long after it was published. One that arrives
  /// while the subscription stands is not marked retained, whatever its publisher asked for.
  /// @param deliver `false` to acknowledge them without calling the callback.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setDeliverRetained(bool deliver);

  /// @brief Sets the MQTT keep-alive interval - what the broker is told to wait for.
  /// @details The ping interval is capped by the new value, and released back up to what it was
  /// asked for when the cap allows it again.
  /// @param seconds Keep-alive interval in seconds.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setKeepAlive(uint16_t seconds);

  /// @brief Sets how long a quiet link waits before proving itself with a PINGREQ.
  /// @details Separate from the keep-alive: that is the broker's patience, this is how often the
  /// client shows it is there. The gap between them is what a lost ping can be asked again in.
  /// @param seconds Quiet time before a ping is due, in seconds; held at the keep-alive when
  /// it is asked to go above it.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setPingInterval(uint16_t seconds);

  /// @brief Sets the socket read timeout.
  /// @param timeout Socket timeout in seconds.
  /// @return Reference to this instance for method chaining.
  PubSubClient& setSocketTimeout(uint16_t timeout);

  /// @brief Resizes the internal packet buffer.
  /// @param size New buffer size in bytes; must be between 1 and MQTT_MAX_PACKET_SIZE.
  /// @return `true` if the size is valid and was applied; otherwise `false`.
  [[nodiscard]] bool setBufferSize(uint16_t size);

  /// @brief Connects to the MQTT broker with the given client ID.
  /// @param id Null-terminated MQTT client identifier.
  /// @return `true` if the connection was established; otherwise `false`.
  [[nodiscard]] bool connect(const char* id);

  /// @brief Connects to the MQTT broker with credentials.
  /// @param id Null-terminated MQTT client identifier.
  /// @param user Null-terminated username; may be `nullptr`.
  /// @param pass Null-terminated password; may be `nullptr`.
  /// @return `true` if the connection was established; otherwise `false`.
  [[nodiscard]] bool connect(const char* id, const char* user, const char* pass);

  /// @brief Connects to the MQTT broker with a Last Will message.
  /// @param id Null-terminated MQTT client identifier.
  /// @param willTopic Null-terminated Last Will topic.
  /// @param willQos QoS level the broker publishes the Last Will at (0, 1 or 2); more is refused.
  /// @param willRetain Whether the broker should retain the Last Will message.
  /// @param willMessage Null-terminated Last Will payload; may be `nullptr`.
  /// @return `true` if the connection was established; otherwise `false`.
  [[nodiscard]] bool connect(const char* id, const char* willTopic, uint8_t willQos, bool willRetain, const char* willMessage);

  /// @brief Connects to the MQTT broker with credentials and a Last Will message.
  /// @param id Null-terminated MQTT client identifier.
  /// @param user Null-terminated username; may be `nullptr`.
  /// @param pass Null-terminated password; may be `nullptr`.
  /// @param willTopic Null-terminated Last Will topic.
  /// @param willQos QoS level the broker publishes the Last Will at (0, 1 or 2); more is refused.
  /// @param willRetain Whether the broker should retain the Last Will message.
  /// @param willMessage Null-terminated Last Will payload; may be `nullptr`.
  /// @return `true` if the connection was established; otherwise `false`.
  [[nodiscard]] bool connect(const char* id, const char* user, const char* pass, const char* willTopic, uint8_t willQos, bool willRetain, const char* willMessage);

  /// @brief Connects to the MQTT broker with full options.
  /// @param id Null-terminated MQTT client identifier.
  /// @param user Null-terminated username; may be `nullptr`.
  /// @param pass Null-terminated password; may be `nullptr`.
  /// @param willTopic Null-terminated Last Will topic; may be `nullptr` to disable.
  /// @param willQos QoS level the broker publishes the Last Will at (0, 1 or 2); more is refused.
  /// @param willRetain Whether the broker should retain the Last Will message.
  /// @param willMessage Null-terminated Last Will payload; may be `nullptr`.
  /// @param cleanSession Whether to request a clean session from the broker.
  /// @return `true` if the connection was established; otherwise `false`.
  [[nodiscard]] bool connect(const char* id, const char* user, const char* pass, const char* willTopic, uint8_t willQos, bool willRetain, const char* willMessage, bool cleanSession);

  /// @brief Sends an MQTT DISCONNECT packet and closes the TCP connection.
  void disconnect();

  /// @brief Publishes a string payload to a topic.
  /// @param topic Null-terminated MQTT topic; `nullptr` is refused.
  /// @param payload Null-terminated payload string; may be `nullptr` for an empty payload.
  /// @param retained Whether the broker should retain the message (default: `false`).
  /// @return `true` if the message was sent successfully; otherwise `false`.
  [[nodiscard]] bool publish(const char* topic, const char* payload, bool retained = false);

  /// @brief Publishes a binary payload to a topic.
  /// @param topic Null-terminated MQTT topic; `nullptr` is refused.
  /// @param payload Pointer to the payload buffer.
  /// @param plength Payload length in bytes.
  /// @param retained Whether the broker should retain the message (default: `false`).
  /// @return `true` if the message was sent successfully; otherwise `false`.
  [[nodiscard]] bool publish(const char* topic, const uint8_t* payload, uint16_t plength, bool retained = false);

  /// @brief Publishes a PROGMEM string payload to a topic.
  /// @param topic Null-terminated MQTT topic; `nullptr` is refused.
  /// @param payload Null-terminated PROGMEM string; may be `nullptr` for an empty payload.
  /// @param retained Whether the broker should retain the message.
  /// @return `true` if the message was sent successfully; otherwise `false`.
  [[nodiscard]] bool publish_P(const char* topic, const char* payload, bool retained);

  /// @brief Publishes a binary PROGMEM payload to a topic.
  /// @param topic Null-terminated MQTT topic; `nullptr` is refused.
  /// @param payload Pointer to PROGMEM payload buffer.
  /// @param plength Payload length in bytes.
  /// @param retained Whether the broker should retain the message.
  /// @return `true` if the message was sent successfully; otherwise `false`.
  [[nodiscard]] bool publish_P(const char* topic, const uint8_t* payload, uint16_t plength, bool retained);

  /// @brief Subscribes to a topic and waits for the broker's answer.
  /// @details Blocks for up to the socket timeout, as the connect handshake does: a subscription
  /// the broker refuses leaves the client connected but deaf, which is worth knowing here rather
  /// than from the silence that follows.
  /// @param topic Null-terminated MQTT topic filter.
  /// @param qos QoS level (0 or 1; default: 0).
  /// @return `true` if the broker granted the subscription; otherwise `false`.
  [[nodiscard]] bool subscribe(const char* topic, uint8_t qos = 0U);

  /// @brief Unsubscribes from a topic.
  /// @param topic Null-terminated MQTT topic filter.
  /// @return `true` if the UNSUBSCRIBE packet was sent; otherwise `false`.
  [[nodiscard]] bool unsubscribe(const char* topic);

  /// @brief Processes incoming MQTT messages and maintains the keep-alive mechanism.
  ///        Must be called regularly from the application loop.
  /// @return `true` if the client is connected; `false` if the connection was lost.
  [[nodiscard]] bool loop();

  /// @brief Checks whether the client is currently connected to the broker.
  ///        Calls tcpClient->flush() and tcpClient->stop() if a dropped connection is detected.
  /// @return `true` if connected; otherwise `false`.
  [[nodiscard]] bool connected();

  /// @brief Returns the current MQTT connection state.
  /// @return The connection state as a State enum value.
  [[nodiscard]] State state() const;

  /// @brief How many keep-alive pings the TCP client refused to take since this object was built.
  /// @details A refusal is retried rather than dropped, so a non-zero count is not itself a fault:
  /// it says the client does refuse writes on this link, which is what tells a keep-alive drop
  /// caused here apart from one caused by the network. Saturates rather than wrapping.
  [[nodiscard]] uint16_t getRefusedPingCount() const;

  /// @brief How many keep-alive answers arrived later than the client was willing to wait before
  /// asking again, since this object was built.
  /// @details Latency, not loss: the request travels over TCP, which does not lose it without the
  /// connection failing with it. Counted once for the ping that was late, not once per ask.
  /// Saturates rather than wrapping.
  [[nodiscard]] uint16_t getLatePingCount() const;

  /// @brief The slowest keep-alive round trip seen since this object was built, in milliseconds.
  /// @details Measured from the PINGREQ of a run going out to the PINGRESP that ends it, so a run
  /// asked again keeps the time of its first ask. Saturates rather than wrapping.
  [[nodiscard]] uint16_t getMaxPingRoundTripMs() const;

private:
  /// @brief Fills the packet buffer with a CONNECT packet.
  /// @details Stops the client and returns 0 when a string would not fit the buffer.
  /// @param id Client id.
  /// @param user Username, or `nullptr` for none.
  /// @param pass Password, or `nullptr` for none.
  /// @param willTopic Last Will topic, or `nullptr` for none.
  /// @param willQos Last Will QoS.
  /// @param willRetain Whether the broker retains the Last Will message.
  /// @param willMessage Last Will payload, or `nullptr` for an empty one.
  /// @param cleanSession Whether the broker discards any previous session.
  /// @return Total buffer length reached, or 0 when a string did not fit.
  [[nodiscard]] uint16_t buildConnectPacket(const char* id, const char* user, const char* pass, const char* willTopic,
                                            uint8_t willQos, bool willRetain, const char* willMessage, bool cleanSession);

  /// @brief Waits for the CONNACK and records what it said.
  /// @details Tears the connection down on a timeout, a malformed answer or a refusal.
  /// @param cleanSession What the CONNECT asked for, which decides whether the answer may offer a
  /// session the broker kept.
  /// @return `true` when the broker accepted the connection; otherwise, `false`.
  [[nodiscard]] bool awaitConnAck(bool cleanSession);

  /// @brief Waits for the SUBACK answering the packet id given, dispatching whatever precedes it.
  /// @details Drops the connection when nothing parseable arrives before the socket timeout: the
  /// bytes already taken off the socket cannot be put back for the session to carry on.
  /// @param packetId Packet id the SUBSCRIBE went out with.
  /// @return `true` when the broker granted the filter; `false` when it refused it or said nothing.
  [[nodiscard]] bool awaitSubAck(uint16_t packetId);

  /// @brief Whether the packet in `buffer` is the SUBACK for the packet id given.
  /// @param packetId Packet id the SUBSCRIBE went out with.
  /// @return `true` when it is that SUBACK; otherwise, `false`.
  [[nodiscard]] bool isSubAckFor(uint16_t packetId) const;

  /// @brief Sends a framed MQTT packet by prepending the fixed and variable-length header.
  /// @param header MQTT fixed-header byte.
  /// @param buf Buffer containing the payload, with MQTT_MAX_HEADER_SIZE bytes reserved at the start.
  /// @param length Payload length in bytes.
  /// @return `true` if all bytes were sent; otherwise `false`.
  bool write(uint8_t header, uint8_t* buf, uint16_t length);

  /// @brief Checks whether a string fits in the remaining buffer space.
  ///        Calls tcpClient->stop() if the string does not fit.
  /// @param length Bytes already used in the buffer.
  /// @param str Null-terminated string to check.
  /// @return `true` if the string fits; otherwise `false`.
  bool checkStringLength(uint16_t length, const char* str) const;

  /// @brief Writes a length-prefixed MQTT string into a byte buffer.
  /// @param string Null-terminated source string.
  /// @param buf Destination buffer.
  /// @param pos Offset in buf to write to.
  /// @return New buffer position after the written string.
  static uint16_t writeString(const char* string, uint8_t* buf, uint16_t pos);

  /// @brief Reads the two-byte big-endian field the packet buffer holds at `pos`.
  /// @details The high byte is widened to 32 bits before it is shifted. Integral promotion would
  /// otherwise make it an `int`, and eight places over is past what a 16-bit one carries.
  /// @param pos Offset of the field's first byte.
  /// @return The value the two bytes spell.
  [[nodiscard]] uint16_t readUint16(uint16_t pos) const;

  /// @brief Builds the MQTT fixed + variable-length header in-place at the start of buf.
  /// @note The header occupies the last `returned_size` bytes of the MQTT_MAX_HEADER_SIZE-byte
  ///       prefix, i.e. starting at buf[MQTT_MAX_HEADER_SIZE - returned_size].
  /// @param header MQTT fixed-header byte.
  /// @param buf Buffer with MQTT_MAX_HEADER_SIZE bytes reserved at the front.
  /// @param length Payload length to encode in the variable-length field.
  /// @return Total header size (fixed byte + variable-length field bytes).
  size_t buildHeader(uint8_t header, uint8_t* buf, uint16_t length);

  /// @brief Keeps the link proven: sends the ping that has fallen due, and asks again for one that
  /// went unanswered or unsent.
  /// @param t Current timestamp from millis().
  /// @return `false` once the run has outlasted what the broker waits through, which ends the session.
  [[nodiscard]] bool servicePing(uint32_t t);

  /// @brief Hands the due keep-alive ping to the TCP client, whether for the first time or again.
  /// @details Says nothing about giving up: one deadline covers the whole run, and `loop()` holds it.
  /// @param t Current timestamp from millis().
  void keepAlivePing(uint32_t t);

  /// @brief How far the reader has got through the packet it is assembling.
  /// @details The reader keeps its place between `loop()` calls, so a packet that arrives in
  /// pieces is continued rather than waited for: nothing below blocks on the socket.
  enum class RxPhase : uint8_t {
    Idle = 0U,     // No packet in progress.
    Header = 1U,   // Collecting the fixed header byte and the remaining-length field.
    Payload = 2U,  // Collecting the bytes the remaining-length field announced.
  };

  /// @brief What one pass over the socket made of the packet in progress.
  enum class RxResult : uint8_t {
    Incomplete = 0U,  // Ran out of bytes; come back next pass.
    Complete = 1U,    // The whole packet is in.
    Malformed = 2U,   // The stream cannot be trusted, and cannot be brought back into step.
    TooLarge = 3U,    // Announced more bytes than the buffer holds; nothing can be made of it.
  };

  /// @brief Takes whatever the socket has ready and dispatches a packet once it is whole.
  /// @param t Current timestamp from millis(), recorded as inbound activity.
  /// @return `false` when the connection was given up, matching `loop()`'s own result.
  [[nodiscard]] bool pumpReader(uint32_t t);

  /// @brief Collects the fixed header and the remaining-length field.
  /// @return `Complete` once the length is known and the phase has moved on to the payload,
  ///         `Incomplete` while bytes of it are still missing, `Malformed` for a fixed header no
  ///         broker sends or a length field that cannot be parsed or that its packet type cannot
  ///         carry, `TooLarge` for one announcing more than the buffer holds.
  RxResult advanceHeader();

  /// @brief Collects the announced payload into the buffer.
  /// @details The header phase has already refused anything that would not fit, so every announced
  /// byte has a place to go.
  /// @return `Complete` once every announced byte has been taken off the socket.
  RxResult advancePayload();

  /// @brief Starts a packet over, whatever became of the last one.
  void resetReader();

  /// @brief Whether a string may be published to as a topic name.
  /// @details At least one character [MQTT-4.7.3-1], and no wildcard, which belongs to filters
  /// alone [MQTT-4.7.1-1].
  /// @param topic Null-terminated topic name.
  /// @return `true` when it may go out as a topic name.
  [[nodiscard]] bool topicNameValid(const char* topic) const;

  /// @brief Whether a string may be subscribed or unsubscribed with as a topic filter.
  /// @details At least one character [MQTT-4.7.3-1]; '#' stands alone or follows a separator and
  /// ends the filter [MQTT-4.7.1-2]; '+' fills a level of its own [MQTT-4.7.1-3].
  /// @param filter Null-terminated topic filter.
  /// @return `true` when it may go out as a topic filter.
  [[nodiscard]] bool topicFilterValid(const char* filter) const;

  /// @brief Whether a fixed-header byte names a packet a broker may send, with the flags its type
  /// is allowed.
  /// @details Table 2.1 gives each type its direction, and five of them never travel towards a
  /// client; Table 2.2 gives each its flags, and a PUBLISH owns its low nibble apart from the
  /// reserved QoS level.
  /// @param header The first byte of the packet.
  /// @return `false` for a byte no conforming broker sends.
  [[nodiscard]] static bool fixedHeaderValid(uint8_t header);

  /// @brief Whether a packet announces a remaining length its type can carry.
  /// @details Most of what a broker sends is one size: a PINGRESP is its fixed header alone, and
  /// an acknowledgement adds the packet identifier it answers. A PUBLISH has to reach its
  /// topic-length field at least, the payload length being derived from that.
  /// @param header The first byte of the packet.
  /// @param remaining What its remaining-length field announced.
  /// @return `false` for a length no conforming broker gives that type.
  [[nodiscard]] static bool remainingLengthValid(uint8_t header, uint32_t remaining);

  /// @brief The state a read that did not produce a packet leaves the session in.
  /// @param result What the reader made of it.
  /// @return The state to report, which names the reason rather than calling every failure a timeout.
  [[nodiscard]] static State readFailureState(RxResult result);

  /// @brief Runs the reader until a whole packet is in or the socket timeout runs out.
  /// @details Only the connect handshake uses this: until the CONNACK arrives there is nothing
  /// else for the caller to get on with, so waiting here costs nothing the main loop would miss.
  /// @return What became of the packet; the bytes are in `buffer`, `rxLen` of them.
  RxResult readPacketBlocking();

  /// @brief Dispatches a packet the reader has finished assembling.
  /// @details Reads it out of `buffer` and answers it: a PUBLISH reaches the callback (and is
  /// acknowledged at QoS 1), a PINGRESP clears the outstanding ping, and a second CONNACK or an
  /// acknowledgement of a delivery this client never started ends the session. The caller starts
  /// the reader over first, the callback sharing the buffer.
  /// @param len Bytes of the packet in `buffer`.
  /// @param llen Bytes its remaining-length field took.
  /// @return `false` for a packet the standard says must not be accepted, which the caller answers
  ///         by ending the session.
  [[nodiscard]] bool dispatchPacket(uint16_t len, uint8_t llen);

  /// @brief Validates and delivers a PUBLISH the reader has finished assembling.
  /// @details Split out of `dispatchPacket()` for its own sake: a PUBLISH carries a topic and an
  /// optional packet id besides the fixed header, and every field the standard puts a rule on is
  /// checked here before the callback ever sees the payload.
  /// @param len Bytes of the packet in `buffer`.
  /// @param llen Bytes its remaining-length field took.
  /// @return `false` for a PUBLISH the standard says must not be accepted.
  [[nodiscard]] bool dispatchPublish(uint16_t len, uint8_t llen);

  /// @brief Finishes and answers a packet the reader is part way through, if there is one.
  /// @details Every outgoing packet is built in the buffer the reader fills, so one written over a
  /// part-read message would have the rest of it read onto the wrong bytes. Blocks for at most the
  /// socket timeout, and only while a message is actually in progress.
  /// @return `false` when the session was given up on rather than settled.
  [[nodiscard]] bool settleReader();

  /// @brief How long a ping run may last, counted from the moment the ping fell due.
  /// @details Seven fifths of a keep-alive interval, less the ping interval: the run starts one
  /// ping interval after the last traffic, and a broker stops waiting at three halves of one - so
  /// the session ends on this side, and with a reason. The subtraction never runs below zero, the
  /// ping interval being held at or below the keep-alive.
  [[nodiscard]] uint32_t pingAnswerBudgetMs() const;

  Client& tcpClient;                              // The TCP client the session runs over; fixed for this object's life.
  uint8_t buffer[defaultBufferSize]{};            // Internal packet buffer, zero-initialised.
  // Bytes of a PROGMEM payload copied out of flash at a time on the way to the link.
  static constexpr uint8_t progmemChunkSize = 32U;

  uint16_t bufferSize = defaultBufferSize;        // Active buffer size; may be reduced by setBufferSize().
  uint16_t keepAlive = defaultKeepAlive;          // Keep-alive interval in seconds; what the broker was told to wait for.
  uint16_t pingInterval = defaultPingInterval;    // Quiet time before a PINGREQ is due, in seconds; never above keepAlive.
  uint16_t wantedPingInterval = defaultPingInterval;  // What setPingInterval() was last asked for, before the keep-alive capped it.
  uint16_t socketTimeout = defaultSocketTimeout;  // Socket read timeout in seconds.
  uint16_t nextMsgId = 0U;                        // Next MQTT message ID (1–65535; 0 is reserved).
  uint32_t lastOutActivity = 0U;                  // Timestamp (ms) of the last outgoing packet.
  uint32_t lastInActivity = 0U;                   // Timestamp (ms) of the last incoming packet.
  RxPhase rxPhase = RxPhase::Idle;                // How far the packet being assembled has got.
  uint16_t rxLen = 0U;                            // Bytes of the packet stored in `buffer`.
  uint8_t rxLengthLength = 0U;                    // Bytes the remaining-length field took.
  uint32_t rxMultiplier = 1U;                     // Place value of the next remaining-length digit.
  uint32_t rxRemaining = 0U;                      // Bytes the remaining-length field announced.
  uint32_t rxPayloadDone = 0U;                    // Announced bytes taken off the socket so far.
  uint32_t rxStartedMs = 0U;                      // millis() when the first byte of the packet arrived.
  bool pingOutstanding = false;                   // `true` if a PINGREQ was sent without a PINGRESP.
  bool pingUnsent = false;                        // `true` while a due PINGREQ has not been taken by the client.
  bool pingReasked = false;                       // `true` once the ping of this run has been asked for a second time.
  uint32_t lastPingAttempt = 0U;                  // Timestamp (ms) of the last attempt to hand the PINGREQ over.
  uint32_t pingDueSince = 0U;                     // Timestamp (ms) at which the ping of the current run fell due.
  uint32_t pingSentMs = 0U;                       // Timestamp (ms) at which the ping of the current run first went out.
  uint16_t refusedPings = 0U;                     // Keep-alive pings the client would not take; saturates at its maximum.
  uint16_t latePings = 0U;                        // Keep-alive answers that arrived after the client asked again; saturates at its maximum.
  uint16_t maxPingRoundTripMs = 0U;               // Slowest keep-alive round trip seen; saturates at its maximum.
  MqttCallback callback = nullptr;                // User callback invoked on message receipt.
  bool deliverRetained = true;                    // `false` keeps retained messages from the callback.
  IPAddress ip;                                   // Server IP address (used when domain is nullptr).
  const char* domain = nullptr;                   // Server domain name; takes priority over ip when set.
  uint16_t port = 0U;                             // Server port number.
  State connectionState = State::DISCONNECTED;    // Current MQTT connection state.
};
