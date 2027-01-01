#pragma once

#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <string.h>                                                 /// Methods for string handling.
#include <inttypes.h>                                               /// PRIu32: uint32_t is not unsigned int on every core.
#ifndef MQTT_MAX_PACKET_SIZE                                        /// Ensure the `MQTT_MAX_PACKET_SIZE` macro is defined.
#error "MQTT_MAX_PACKET_SIZE is not defined in platformio.ini file!"
#endif

static_assert(MQTT_MAX_PACKET_SIZE >= 1024U, "MQTT buffer size is too short (minimum: 1024 bytes)!");

#include "networkHandler.hpp"                                       /// Manages the network connection.
#include "connectionLimits.hpp"                                     /// How long each step of connecting may take.
#include <pgmspace.h>                                               /// Provides PROGMEM support for storing data in flash memory.
#ifdef ESP8266
#include <optional>                                                 /// Optional type for conditional storage.
#endif
#include <WiFiClientSecure.h>                                       /// Provides a TCP client with SSL/TLS support.
#include <PubSubClient.h>                                           /// Lightweight MQTT client library for embedded systems.
#include "common.hpp"                                               /// Common definitions and functions.
#include "intrusiveList.hpp"                                        /// Intrusive list of the registered MQTT handlers.
#include "disconnectDiag.hpp"                                       /// Outage bookkeeping behind the [DIAG] message.
#include "reconnectBackoff.hpp"                                     /// Growing wait between reconnect attempts.
#ifdef ESP8266
#include "smallBufferTlsClient.hpp"                                 /// Small TLS receive buffer.
#else
#include "dateCheckingTlsClient.hpp"                                /// Validity period of the broker's certificate.
#endif
#include "configHandler.hpp"                                        /// Retrieves configurations from file system.
#include "taskHandler.hpp"                                          /// Class for task scheduling.
#include <ArduinoJson.h>                                            /// Handle JSON files.
#include "mqttNames.hpp"                                            /// The client name and the topics of the device.
#include "mqttTopics.hpp"                                           /// MQTT topic format strings and derived buffer sizes.
#include "messageRoute.hpp"                                       /// Envelope reading for messages routed between subtopics.
#include "haDiscovery.hpp"                                          /// Home Assistant MQTT auto-discovery handler.
#include "sync.hpp"                                                 /// RecursiveMutex/LockGuard (no-op off-ESP32).

class MqttBase;                                                     // Forward declaration.

/// @brief Manages network and MQTT connectivity for the system.
class Connectivity final : public Task {
public:
  /// @brief Type alias exposing HADiscovery as a nested name for backward compatibility with handlers.
  using HADiscovery = ::HADiscovery;

private:
  static constexpr uint32_t deviceResetTime = Time::hrToMs(3U);     // Time before the device resets due to being offline.
  static constexpr uint32_t onlineSettleTime = Time::minToMs(5U);   // A connection must hold this long before the backoff ladder is cleared.
  static constexpr uint8_t dateTimeStrBufSize = 24U;                // Buffer size for ISO8601 date-time strings.
  // Well under the keep-alive, so a ping that goes missing can be asked about again before the
  // broker stops waiting.
  static constexpr uint16_t mqttPingInterval = 5U;                  // Quiet seconds before the client proves the link with a ping.
  static constexpr const char* const ntpServers[] = { "0.hu.pool.ntp.org", "1.hu.pool.ntp.org", "2.hu.pool.ntp.org" };  // Hungarian NTP pool servers.
  static constexpr const char* tzEuropeBudapest = "CET-1CEST,M3.5.0/2,M10.5.0/3";  // POSIX TZ (CET/CEST, EU DST rules); system time stays UTC, only localtime() applies it.
  // clang-format off
  static constexpr const char PROGMEM mqttProtocolErrorStr[]          = "MQTT_PROTOCOL_ERROR";            // MQTT forbidden packet string.
  static constexpr const char PROGMEM mqttPacketTooLargeStr[]         = "MQTT_PACKET_TOO_LARGE";          // MQTT packet past the buffer string.
  static constexpr const char PROGMEM mqttConnectionTimeoutStr[]      = "MQTT_CONNECTION_TIMEOUT";        // MQTT connection timeout string.
  static constexpr const char PROGMEM mqttConnectionLostStr[]         = "MQTT_CONNECTION_LOST";           // MQTT connection lost string.
  static constexpr const char PROGMEM mqttConnectFailedStr[]          = "MQTT_CONNECT_FAILED";            // MQTT connection failed string.
  static constexpr const char PROGMEM mqttDisconnectedStr[]           = "MQTT_DISCONNECTED";              // MQTT disconnected string.
  static constexpr const char PROGMEM mqttConnectedStr[]              = "MQTT_CONNECTED";                 // MQTT connected string.
  static constexpr const char PROGMEM mqttConnectBadProtocolStr[]     = "MQTT_CONNECT_BAD_PROTOCOL";      // MQTT bad protocol string.
  static constexpr const char PROGMEM mqttConnectBadClientIdStr[]     = "MQTT_CONNECT_BAD_CLIENT_ID";     // MQTT bad client ID string.
  static constexpr const char PROGMEM mqttConnectUnavailableStr[]     = "MQTT_CONNECT_UNAVAILABLE";       // MQTT server unavailable string.
  static constexpr const char PROGMEM mqttConnectBadCredentialsStr[]  = "MQTT_CONNECT_BAD_CREDENTIALS";   // MQTT bad credentials string.
  static constexpr const char PROGMEM mqttConnectUnauthorizedStr[]    = "MQTT_CONNECT_UNAUTHORIZED";      // MQTT unauthorized string.
  static constexpr const char PROGMEM mqttConnectRefusedStr[]         = "MQTT_CONNECT_REFUSED";           // MQTT refused with an undefined code string.
  static constexpr const char PROGMEM mqttUnknownStatusStr[]          = "MQTT_UNKNOWN_STATUS";            // MQTT unknown status string.
  // clang-format on
public:
  /// @brief Constructs a Connectivity instance.
  /// @param networkHandler Reference to the network handler handling WiFi/Ethernet connections.
  /// @param debugLedFunc Function pointer for controlling the debug LED state.
  /// @param armWdtFunc Function pointer for giving the watchdog timer a timeout, which also resets it.
  Connectivity(NetworkHandler& networkHandler, void (*debugLedFunc)(bool state), void (*armWdtFunc)(uint32_t timeMs));

  /// @brief Destructor of the object.
  ~Connectivity() override = default;

  /// @brief Initializes the connectivity system, sitting out the reconnect backoff first and
  /// recording the outcome on the ladder so a boot loop keeps stepping the wait up.
  /// @return `true` if initialization succeeds; otherwise, `false`.
  [[nodiscard]] bool init() override;

  /// @brief Main execution loop for the connectivity system.
  /// @return `true` if the task executes successfully; otherwise, `false`.
  [[nodiscard]] bool run() override;

  /// @brief Sends a message to the MQTT broker.
  /// @param subTopic The subtopic to publish to.
  /// @param payload The message payload.
  /// @return `true`if the message is published successfully; otherwise, `false`.
  [[nodiscard]] bool sendMqttMessage(const char* subTopic, const char* payload);

  /// @brief Registers a callback for handling incoming MQTT messages.
  /// @param mqttBasePtr Pointer to the MQTT base class handling the callback.
  /// @return `true` if the callback is registered successfully; otherwise, `false`.
  bool registerCallback(MqttBase* mqttBasePtr);

  /// @brief The subtopic a handler should answer on right now, or `nullptr` outside a delivery.
  /// @details Valid only during one delivery, and only to a caller holding the connectivity
  /// lock: the string lives for no longer than the delivery does.
  [[nodiscard]] const char* getReplySubtopic() const { return replySubtopic; }

  /// @brief Hands one parsed message to the handler it belongs to. Called from `run()` only, so that
  /// a handler never gets a message while it, or any other, is in the middle of publishing.
  /// @details A message naming a `to` subtopic is delivered to that handler instead of the one
  /// the subscription matched. The envelope is opened once and never re-routed.
  /// @param arrivedOn Subtopic the message was published to.
  /// @param message The parsed payload.
  void deliverMessage(const char* arrivedOn, JsonVariant message);

  /// @brief Publishes a Home Assistant MQTT discovery config for any entity type.
  /// Delegates to `HADiscovery::publishEntity()`; unique_id, topic, availability, and device
  /// blocks are filled in automatically from the known connection credentials.
  /// @param subtopic Entity subtopic — used to build unique_id and complete the topic URL.
  /// @param config Entity-specific discovery configuration (see `HADiscovery::EntityConfig`).
  /// @return `true` if the discovery message was published successfully; otherwise, `false`.
  [[nodiscard]] bool publishEntityDiscovery(const char* subtopic, const HADiscovery::EntityConfig& config);

  /// @brief Publishes a retained MQTT message to senderTopic + subSubTopic.
  /// @param subSubTopic Extended subtopic appended to the sender topic base.
  /// @param payload     The message payload.
  /// @return `true` if published successfully; otherwise, `false`.
  [[nodiscard]] bool publishRetained(const char* subSubTopic, const char* payload);

  /// @brief Publishes to an absolute MQTT topic (no sender-topic prefix), under the MQTT mutex.
  /// Connectivity is the sole owner of the PubSubClient; HADiscovery publishes its
  /// `homeassistant/...` discovery topics through this so every publish is serialized.
  /// @param topic    Absolute MQTT topic.
  /// @param payload  The message payload.
  /// @param retained Whether the broker should retain the message.
  /// @return `true` if published successfully; otherwise, `false`.
  [[nodiscard]] bool publishRaw(const char* topic, const char* payload, bool retained);

  /// @brief Publishes the offline availability status and disconnects from the MQTT broker.
  /// Call before a planned restart to avoid leaving a zombie TCP connection in the broker.
  void shutdownMqtt();

  /// @brief Publishes a HA discovery config for an entity of a sub-device, via HADiscovery.
  /// @param subtopic     Entity subtopic.
  /// @param config       Typed entity discovery configuration.
  /// @param subDevConfig Sub-device identification struct (RAM strings).
  /// @return `true` if published successfully; otherwise, `false`.
  [[nodiscard]] bool publishSubDeviceEntityDiscovery(const char* subtopic,
                                                     const HADiscovery::EntityConfig& config,
                                                     const HADiscovery::SubDeviceConfig& subDevConfig);

  /// @brief Returns the MQTT sender topic base (e.g. "iot/dtos/aabbccddeeff/"). Valid after init().
  [[nodiscard]] const char* getSenderTopic() const { return names.sender; }

  /// @brief Returns the MQTT client name (e.g. "esp32_can_aabbccddeeff"). Valid after init().
  [[nodiscard]] const char* getClientName() const { return names.client; }

  /// @brief Takes the lock that serialises everything this object shares between tasks.
  /// @details That is the PubSubClient, HADiscovery's single payload buffer, and the handler
  /// metadata a discovery payload is built from. The mutex is recursive, so a caller holding it
  /// may go on to publish; off ESP32 the whole thing compiles away.
  /// @note run() holds this across mqttClient.loop() and the whole reconnect, TLS handshake
  /// included, and the wait here is untimed. A task blocking on it can be held off for seconds,
  /// and esp_task_wdt_reset() only feeds the task that calls it - so a second task subscribed to
  /// the task watchdog would have to survive that wait on its own.
  /// @return A guard holding the lock for its lifetime.
  [[nodiscard]] LockGuard lockShared() { return LockGuard(mqttMutex); }

  Connectivity(const Connectivity&) = delete;                       // Delete copy constructor.
  Connectivity& operator=(const Connectivity&) = delete;            // Delete copy assignment operator.
  Connectivity(Connectivity&&) = delete;                            // Delete move constructor.
  Connectivity& operator=(Connectivity&&) = delete;                 // Delete move assignment operator.

private:
  /// @brief Holds MQTT connection credentials.
  struct MqttCredentials {
    char userName[ConfigHandler::getMaxMqttUserNameSize()]{};       // MQTT username.
    char password[ConfigHandler::getMaxMqttPasswordSize()]{};       // MQTT password.
    char serverName[ConfigHandler::getMaxMqttServerUrlSize()]{};    // MQTT server URL.
    uint16_t serverPort = 0U;                                       // MQTT server port.

    /// @brief Initializes all members to default values.
    MqttCredentials() = default;
  };

  /// @brief Brings up the file system, network, clock, credentials and MQTT connection.
  /// @details The body of init(), kept separate so its many failure exits all funnel through the
  /// one place that steps the backoff ladder and stores it.
  /// @return `true` if every step succeeded; otherwise, `false`.
  [[nodiscard]] bool initOnce();

  /// @brief Mounts the file system and reports its usage.
  /// @return `true` if the file system came up; otherwise, `false`.
  [[nodiscard]] bool initFileSystem();

  /// @brief Waits out the backoff rung a previous failed run left in RTC memory.
  void waitOutBackoff();

  /// @brief Brings up the network and sets the clock, with the watchdog's time set for it meanwhile.
  /// @return `true` if both succeeded; otherwise, `false`.
  [[nodiscard]] bool startNetworkAndClock();

  /// @brief Brings up the network interface.
  /// @return `true` if the interface connected; otherwise, `false`.
  [[nodiscard]] bool startNetwork();

  /// @brief Sets the clock over NTP, which x.509 validation needs.
  /// @return `true` if the time was synchronised; otherwise, `false`.
  [[nodiscard]] bool syncClock();

  /// @brief Reads the broker credentials from the config file.
  /// @return `true` if every credential field was read; otherwise, `false`.
  [[nodiscard]] bool loadCredentials();

  /// @brief Builds the client name and the sender, receiver and availability topics from the MAC.
  /// @return `false` when there is no MAC address or a name does not fit; otherwise, `true`.
  [[nodiscard]] bool buildMqttTopics();

  /// @brief Loads the CA certificate into the TLS client.
  /// @return `true` if the certificate was accepted; otherwise, `false`.
  [[nodiscard]] bool loadServerCertificate();

  /// @brief Limits the TLS client to TLS 1.2 or newer with forward-secret AEAD cipher suites.
  /// Applies to every later (re)connect of the client.
  /// @return `true` if the restriction is in place; otherwise, `false`.
  [[nodiscard]] bool restrictTlsOffer();

  /// @brief Points the MQTT client at the broker and installs the receive callback.
  void setupMqttClient();

  /// @brief Keeps a message for the next `run()`; one more than there is room for is dropped.
  /// @param arrivedOn Subtopic the message was published to.
  /// @param message The parsed payload, taken over.
  void holdMessage(const char* arrivedOn, JsonDocument&& message);

  /// @brief Delivers the messages kept since the last `run()`, in the order they came.
  void deliverHeldMessages();

  /// @brief Applies the "haDiscovery" config key to the discovery publisher.
  void applyHaDiscoveryToggle();

  /// @brief Publishes the retained device info topic.
  void publishStartupInfo();

  /// @brief Establishes a connection to the MQTT broker, with the watchdog's time set for it meanwhile.
  /// @return `true` if the connection was successfully established; otherwise, `false`.
  bool connectToMqttServer();

  /// @brief Connects to the MQTT broker, subscribes and announces the device.
  /// @return `true` if the broker took all of it; otherwise, `false`.
  bool openMqttSession();

  /// @brief Answers a message that reached no handler, on the subtopic it arrived on.
  /// @param subTopic Where to publish the refusal.
  void sendRoutingNack(const char* subTopic);

  /// @brief Whether the clock shows a time this firmware can be running at.
  /// @return `false` when it is set to before the firmware was made; otherwise, `true`.
  [[nodiscard]] static bool isClockPlausible();

  /// @brief Synchronizes the system time using NTP.
  /// @return `true` if synchronisation completed within the timeout; `false` if it timed out.
  [[nodiscard]] bool syncNtpTime();

  /// @brief Gives the watchdog timer a timeout and resets it.
  /// @param timeMs Timeout in milliseconds.
  void armWatchdog(uint32_t timeMs) const {
    if(armWdt != nullptr) {
      armWdt(timeMs);
    }
  }

  /// @brief Gives the watchdog the longer time of connecting for as long as it lives.
  class ConnectWatchdog final {
  public:
    explicit ConnectWatchdog(const Connectivity& connectivity) :
      connectivity(connectivity) { connectivity.armWatchdog(ConnectionLimits::connectWatchdogMs); }
    ~ConnectWatchdog() { connectivity.armWatchdog(ConnectionLimits::runWatchdogMs); }

    ConnectWatchdog(const ConnectWatchdog&) = delete;               // Define copy constructor.
    ConnectWatchdog& operator=(const ConnectWatchdog&) = delete;    // Define copy assignment operator.
    ConnectWatchdog(ConnectWatchdog&&) = delete;                    // Define move constructor.
    ConnectWatchdog& operator=(ConnectWatchdog&&) = delete;         // Define move assignment operator.

  private:
    const Connectivity& connectivity;                               // Whose watchdog it is.
  };

  /// @brief Converts MQTT connection state codes to human-readable strings.
  /// @param status The MQTT connection state code.
  /// @return A human-readable string describing the state
  [[nodiscard]] static const char* getMqttStatusStr(PubSubClient::State status);

  /// @brief Shows, logs and accounts for the device going online or offline; nothing when it did neither.
  /// @param actualOnlineState Whether it is online now.
  void updateOnlineState(bool actualOnlineState);

  /// @brief Records a disconnect for later diagnostics publishing.
  /// Stamps the current UTC time and hands the outage to `disconnectDiag`; called once per
  /// outage on the online -> offline transition, so the first (root) cause is kept.
  /// @param actualTime Current millis() timestamp.
  void recordDisconnect(uint32_t actualTime);

  /// @brief Publishes the retained disconnect diagnostics message after a reconnect.
  /// No-op when no disconnect has been recorded (e.g. the first connect after boot).
  /// Diagnostics live in RAM only: an outage ended by the offline MCU reset loses its record
  /// (the reset reason in the info topic covers that case).
  /// @note Samples millis() itself instead of reusing the timestamp run() took at the top of its
  /// iteration: the reconnect, TLS handshake included, happens in between, so the cached value
  /// under-reports the outage by the whole handshake.
  void publishDisconnectDiag();

  /// @brief A message that came while it could not be delivered.
  struct HeldMessage {
    char subtopic[MqttTopics::getSubtopicSize()] = { '\0' };        // Subtopic it was published to.
    JsonDocument body;                                              // The parsed payload.
  };
  static constexpr uint8_t maxHeldMessages = 2U;                    // A publish can bring one; only a subscribe could bring more.

  NetworkHandler& networkHandler;                                   // Reference to the network handler.
#ifdef ESP8266
  SmallBufferTlsClient<WiFiClientSecure, ConnectionLimits::sendMs / 2U> tcpClient;  // Secure TCP client for MQTT connections.
#else
  DateCheckingTlsClient<WiFiClientSecure> tcpClient;                // Secure TCP client for MQTT connections.
#endif
  PubSubClient mqttClient;                                          // MQTT client instance.
  RecursiveMutex mqttMutex;                                         // Serializes all PubSubClient access across tasks (no-op off-ESP32).
  MqttCredentials mqttCredentials;                                  // MQTT connection credentials.
  MqttNames names;                                                  // The client name and the topics.
  bool networkState = true;                                         // Indicates the network connection state.
  PubSubClient::State mqttState = PubSubClient::State::CONNECTED;   // MQTT connection state.
  bool infoPublished = false;                                       // Whether the device info has gone out since the start.
  bool onlineState = true;                                          // Indicates whether the device is online.
  uint32_t deviceResetTimer = 0U;                                   // Timer for detecting prolonged offline states.
  void (*debugLed)(bool state);                                     // Function pointer for controlling the debug LED.
  void (*armWdt)(uint32_t timeMs);                                  // Function pointer for giving the watchdog timer a timeout.
  uint32_t onlineSinceTimer = 0U;                                   // When the current connection came up, for the settle check.
  ReconnectBackoff backoff;                                         // Wait before the next reconnect attempt; climbs on failure.
  DisconnectDiag disconnectDiag;                                    // Outage cause, duration and reconnect count for the [DIAG] message.
#ifdef ESP8266
  std::optional<X509List> serverCert;                               // Optional server certificate for SSL on ESP8266.
#endif
  IntrusiveList<MqttBase> handlerList;                              // Registered MQTT message handlers, keyed by subtopic.
  const char* replySubtopic = nullptr;                              // Where the delivery in progress should be answered; null between deliveries.
  HeldMessage heldMessages[maxHeldMessages];                        // Messages waiting for the next run().
  uint8_t heldCount = 0U;                                           // How many of them there are.
  bool deliveringNow = false;                                       // Whether what the client reads is delivered at once.
  HADiscovery haDiscovery;                                          // HA auto-discovery handler; holds device name and all HA infrastructure.
};

/// @brief Base class for handling MQTT communication tasks.
class MqttBase : public virtual Task {
private:
  static constexpr uint8_t subtopicSize = MqttTopics::getSubtopicSize();  // The native-test shim reads the same constant.
  static constexpr uint8_t responseBufferSize = 42U;                // Size of the buffer used for generating response messages.

public:
  /// @brief Enumeration for MQTT response types.
  enum class Response : uint8_t {
    NACK = 0U,        // Negative acknowledgment.
    ACK = 1U,         // Positive acknowledgment.
  };

  /// @brief Initializes the MQTT base instance.
  /// @return `true` if the initialization was successful; otherwise, `false`.
  [[nodiscard]] bool init() override = 0;

  /// @brief Executes the MQTT task logic.
  /// @return `true` if the task ran successfully; otherwise, `false`.
  [[nodiscard]] bool run() override = 0;

  /// @brief How many handlers were built with a subtopic the connectivity would not take.
  /// @details Such a handler receives nothing: no message is ever routed to it.
  [[nodiscard]] static uint8_t getUnregisteredCount() { return unregisteredHandlers; }

  /// @brief Checks whether a given subtopic is valid.
  /// A subtopic is considered valid if it is non-null and its length is within the allowed range.
  /// @param subTopic Pointer to the subtopic string.
  /// @return `true` if the subtopic is valid; otherwise, `false`.
  [[nodiscard]] static bool isSubtopicValid(const char* subTopic) {
    if(subTopic == nullptr) { return false; }
    const uint32_t subtopicLength = strnlen(subTopic, subtopicSize);
    return ((subtopicLength > 0U) && (subtopicLength < subtopicSize));
  }

  /// @brief Gets the current subtopic associated with the MQTT base instance.
  /// @return Pointer to the subtopic string.
  [[nodiscard]] const char* getSubtopic() const { return subtopic; }

  /// @brief Gets the maximum allowed size for MQTT subtopics.
  /// @return The maximum subtopic size.
  [[nodiscard]] static constexpr uint8_t getSubtopicSize() { return subtopicSize; }

  /// @brief Callback invoked when an MQTT message arrives, with the payload already parsed into a JSON document.
  /// Derived classes must implement this to handle incoming messages.
  /// @param payloadJson Reference to a `JsonDocument` containing the parsed payload of the incoming message.
  virtual void messageArrivedCallback(JsonVariant payloadJson) = 0;

  /// @brief Sends an MQTT message with the specified payload.
  /// @param payload Pointer to the message payload.
  /// @return `true` if the message was sent successfully; otherwise, `false`.
  [[nodiscard]] bool sendMessage(const char* payload) {
    if(payload == nullptr) { return false; }
    return connectivity.sendMqttMessage(subtopic, payload);
  }

  /// @brief Size a buffer handed to formatResponse() has to have.
  [[nodiscard]] static constexpr uint8_t getResponseBufferSize() { return responseBufferSize; }

  /// @brief Writes the payload every answer carries.
  /// @details Shared with the router, which answers on a handler's behalf when it cannot find one.
  /// @param buffer Destination; its size is fixed by getResponseBufferSize().
  /// @param response Response type (ACK or NACK).
  /// @param command Command identifier associated with the response.
  /// @param errCode Error code included in the response; 0 means no error.
  /// @return `true` when the whole payload fit.
  [[nodiscard]] static bool formatResponse(char (&buffer)[responseBufferSize], Response response, uint16_t command, uint32_t errCode) {
    const int32_t written = snprintf_P(buffer, responseBufferSize, PSTR(R"({"type":%hu,"cmd":%hu,"err":%)" PRIu32 R"(})"), static_cast<uint16_t>(response), command, errCode);
    return (written >= 0) && (written < static_cast<int32_t>(responseBufferSize));
  }

  /// @brief Answers the command being handled with a payload of the handler's own choosing.
  /// @details Goes where the command came from, unlike sendMessage(), which publishes what the
  /// module has to say of its own accord and so stays on the module's own subtopic.
  /// @param payload Pointer to the message payload.
  /// @return `true` if the message was sent successfully; otherwise, `false`.
  [[nodiscard]] bool sendReply(const char* payload) {
    if(payload == nullptr) { return false; }
    const LockGuard guard = lockShared();
    const char* replyTo = connectivity.getReplySubtopic();
    return connectivity.sendMqttMessage((replyTo != nullptr) ? replyTo : subtopic, payload);
  }

  /// @brief Sends a response message with the specified response type and command.
  /// @details Answered where the command arrived, which is this handler's own subtopic unless
  /// the message was routed here from another one.
  /// @param response Response type to be sent (ACK or NACK).
  /// @param command Command identifier associated with the response (default: 0).
  /// @param errCode Error code included in the response; 0 means no error (default: 0).
  /// @return `true` if the response was sent successfully; otherwise, `false`.
  [[nodiscard]] virtual bool sendResponse(Response response, uint16_t command = 0U, uint32_t errCode = 0U) {
    char responseBuffer[responseBufferSize] = { '\0' };
    if(!formatResponse(responseBuffer, response, command, errCode)) { return false; }
    // Under the lock the delivery holds: another task would otherwise read the subtopic of a
    // delivery in progress here.
    const LockGuard guard = lockShared();
    const char* replyTo = connectivity.getReplySubtopic();
    return connectivity.sendMqttMessage((replyTo != nullptr) ? replyTo : subtopic, responseBuffer);
  }

  /// @brief Called on every MQTT connect, for a handler to publish its retained state again: what it
  /// published while there was no session is lost. The first call comes before the handler's init().
  virtual void sessionStarted() {}

  /// @brief Called on every MQTT connect to publish the HA discovery config for this entity.
  /// Override in derived classes that expose HA entities; the default no-op is safe for handlers
  /// that do not need HA discovery (e.g. file-transfer handlers).
  /// @return `true` if publishing succeeded or no discovery is needed; `false` on publish failure.
  virtual bool publishDiscovery() { return true; }

  /// @brief Publishes the HA MQTT discovery config for this entity via `HADiscovery::publishEntity`.
  /// Call from a `publishDiscovery()` override using one of the `EntityConfig` factory methods.
  /// @param config Typed entity discovery configuration built via `EntityConfig::sensor()` etc.
  /// @return `true` if the message was sent successfully; otherwise, `false`.
  [[nodiscard]] bool doPublishEntityDiscovery(const HADiscovery::EntityConfig& config) {
    return connectivity.publishEntityDiscovery(subtopic, config);
  }

  /// @brief Publishes a retained MQTT message to senderTopic + subSubTopic.
  /// Use for a sub-device's availability and info topics (e.g. "alert1/availability", "alert1/info").
  /// @param subSubTopic Extended subtopic (e.g. "alert1/availability") appended to the sender topic.
  /// @param payload     Message payload.
  /// @return `true` if published successfully; otherwise, `false`.
  [[nodiscard]] bool sendRetainedSubtopic(const char* subSubTopic, const char* payload) {
    return connectivity.publishRetained(subSubTopic, payload);
  }

  /// @brief Publishes a non-retained MQTT message to senderTopic + subSubTopic.
  /// Use for a sub-device's event sub-topics (e.g. "alert1/ota", "alert1/button").
  /// @param subSubTopic Extended subtopic (e.g. "alert1/ota") appended to the sender topic.
  /// @param payload     Message payload.
  /// @return `true` if published successfully; otherwise, `false`.
  [[nodiscard]] bool sendSubtopicMessage(const char* subSubTopic, const char* payload) {
    return connectivity.sendMqttMessage(subSubTopic, payload);
  }

  /// @brief Publishes a HA discovery config for an entity of a device this one speaks for.
  /// @param entitySubtopic Entity subtopic (e.g. "temperature").
  /// @param config         Entity discovery configuration.
  /// @param subDevConfig   Sub-device identification and availability data.
  /// @return `true` if published successfully; otherwise, `false`.
  [[nodiscard]] bool doPublishSubDeviceEntityDiscovery(const char* entitySubtopic,
                                                       const HADiscovery::EntityConfig& config,
                                                       const HADiscovery::SubDeviceConfig& subDevConfig) {
    return connectivity.publishSubDeviceEntityDiscovery(entitySubtopic, config, subDevConfig);
  }

  /// @brief Publishes the offline availability status and disconnects from the MQTT broker.
  /// Call before a planned restart to avoid leaving a zombie TCP connection in the broker.
  void shutdownMqtt() { connectivity.shutdownMqtt(); }

  /// @brief Takes the connectivity lock, for a handler that reads or writes state a discovery
  /// payload is built from while another task may be publishing one.
  /// @return A guard holding the lock for its lifetime.
  [[nodiscard]] LockGuard lockShared() { return connectivity.lockShared(); }

  /// @brief Returns the MQTT sender topic base. Valid after Connectivity::init().
  [[nodiscard]] const char* getSenderTopicStr() const { return connectivity.getSenderTopic(); }

  /// @brief Returns the MQTT client name. Valid after Connectivity::init().
  [[nodiscard]] const char* getClientNameStr() const { return connectivity.getClientName(); }

  /// @brief Returns the next handler in the intrusive linked list managed by Connectivity.
  [[nodiscard]] MqttBase* getNext() const { return nextHandler; }

  /// @brief Sets the next handler pointer. Used internally by Connectivity to build the handler list.
  void setNext(MqttBase* next) { nextHandler = next; }

  MqttBase(const MqttBase&) = delete;                       // Delete copy constructor.
  MqttBase& operator=(const MqttBase&) = delete;            // Delete copy assignment operator.
  MqttBase(MqttBase&&) = delete;                            // Delete move constructor.
  MqttBase& operator=(MqttBase&&) = delete;                 // Delete move assignment operator.

protected:
  /// @brief Constructs the MQTT base instance.
  /// @param connectivity Reference to the connectivity object managing MQTT operations.
  /// @param subTopic Pointer to the subtopic string to be associated with the instance.
  MqttBase(Connectivity& connectivity, const char* subTopic) :
    connectivity(connectivity) {
    // Counted rather than logged: handlers are globals, built before the serial port is open.
    // Connectivity prints the count with the handler list once there is somewhere to print to.
    if(!isSubtopicValid(subTopic) || !this->connectivity.registerCallback(this)) {
      unregisteredHandlers++;
      return;
    }
    strlcpy(subtopic, subTopic, subtopicSize);
  }

  /// @brief Virtual destructor of the object.
  ~MqttBase() override = default;

private:
  static uint8_t unregisteredHandlers;  // Handlers whose construction did not reach the list.

  Connectivity& connectivity;       // Reference to the connectivity object used for MQTT communication.
  char subtopic[subtopicSize]{};    // Buffer storing the subtopic associated with the MQTT base instance.
  MqttBase* nextHandler = nullptr;  // Intrusive linked list pointer, managed by Connectivity.
};
