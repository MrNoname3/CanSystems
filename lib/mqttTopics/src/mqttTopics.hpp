#pragma once

#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <inttypes.h>                                               /// PRIu32/PRIx32: uint32_t is not unsigned int on every core.
#include <string.h>                                                 /// strnlen for the subtopic split.
#include <pgmspace.h>                                               /// PROGMEM storage for the format strings.

/// @brief MQTT topic format strings and derived buffer sizes, shared between Connectivity and HADiscovery.
class MqttTopics {
private:
  static constexpr uint8_t macHexLen = 12U;                                                               // MAC address formatted as 6 hex byte pairs.
  // clang-format off
  static constexpr const char PROGMEM mqttClientName[]  = "%s_%s";                                        // MQTT client name: <deviceId>_<MAC>.
  static constexpr const char PROGMEM mqttOutTopic[]    = "iot/dtos/%s/";                                 // MQTT sender topic base: iot/dtos/<MAC>/.
  static constexpr const char PROGMEM mqttInTopic[]     = "iot/stod/%s/#";                                // MQTT receiver topic: iot/stod/<MAC>/#.
  static constexpr const char PROGMEM mqttAvailTopic[]  = "%savailability";                               // MQTT availability topic; %s receives the topic base ending with '/'.
  static constexpr const char PROGMEM mqttInfoTopic[]   = "%sinfo";                                       // MQTT retained device info topic; %s receives the topic base ending with '/'.
  static constexpr const char PROGMEM mqttInfoPayload[] = R"({"fw":%hu,"git":"%08)" PRIx32 R"(","dirty":%hu,"rr":%hu,"boot":%hhu})"; // Device info JSON payload; args: fwVersion, gitHash, gitDirty, resetReason, startup stage the previous run reached.
  static constexpr const char PROGMEM mqttDiagPayload[] = R"({"cause":"%s","at":"%s","downSec":%)" PRIu32 R"(,"upSec":%)" PRIu32 R"(,"n":%)" PRIu32 R"(,"pingRetry":%hu,"pingLate":%hu,"pingMaxMs":%hu})"; // Disconnect diagnostics JSON (published to the "diag" subtopic via publishRetained); args: cause string, drop ISO UTC time, offline seconds, seconds since boot, reconnect counter, refused keep-alive pings, keep-alive answers that came late, slowest keep-alive round trip in ms.
  // clang-format on
  // Sizes derived from the format strings: sizeof includes null; %s (2 chars) is replaced by the base length.
  static constexpr uint8_t senderTopicBufSize = sizeof(mqttOutTopic) - 2U + macHexLen;                    // "iot/dtos/<MAC>/" + null.
  static constexpr uint8_t receiverTopicBufSize = sizeof(mqttInTopic) - 2U + macHexLen;                   // "iot/stod/<MAC>/#" + null.
  static constexpr uint8_t subtopicOffset = sizeof(mqttInTopic) - 4U + macHexLen;                         // sizeof - null - '#' - "%s"(2) + macHexLen.
  static constexpr uint8_t availTopicBufSize = sizeof(mqttAvailTopic) - 2U + senderTopicBufSize - 1U;     // "iot/dtos/<MAC>/availability" + null.
  static constexpr uint8_t infoTopicBufSize = sizeof(mqttInfoTopic) - 2U + senderTopicBufSize - 1U;       // "iot/dtos/<MAC>/info" + null.
  static constexpr uint8_t subtopicSize = 16U;                                                             // Maximum size of an MQTT subtopic, including the null.
  static constexpr uint8_t subSubtopicLen = 17U;                                                           // Longest sub-subtopic a handler appends: '/' + the thermometer's 16-hex ROM code.
  // The longest topic a handler can publish to: sender base + a full-length subtopic + one under it.
  static constexpr uint8_t publishTopicBufSize = senderTopicBufSize + (subtopicSize - 1U) + subSubtopicLen;
  static constexpr uint8_t infoPayloadBufSize = 64U;                                                      // {"fw":65535,"git":"ffffffff","dirty":255,"rr":255,"boot":255} = 62 chars + null.
  static constexpr uint8_t diagPayloadBufSize = 180U;                                                     // 83 fixed chars + cause (28: "MQTT_CONNECT_BAD_CREDENTIALS") + ISO time (20) + 3x uint32 (10 each) + 3x uint16 (5 each) + null.
  // Disconnect diagnostics subtopic (RAM; publishRetained's strlcat requires a non-PROGMEM pointer).
  static constexpr const char diagSubtopic[] = "diag";
  // The device-wide handler's subtopic, and the only one a message may be routed onward from.
  static constexpr const char commonSubtopic[] = "common";
  // Availability state payloads (RAM; PubSubClient::publish and connect require non-PROGMEM pointers).
  static constexpr const char availOnlinePayload[] = R"({"state":"online"})";
  static constexpr const char availOfflinePayload[] = R"({"state":"offline"})";

public:
  /// @brief Read-only access to the topic strings, payload templates and buffer sizes above.
  /// Each accessor returns the constant its name carries; the constants themselves say what
  /// they are for.
  static constexpr uint8_t getMacHexLen() { return macHexLen; }
  static constexpr const char* getMqttClientName() { return mqttClientName; }
  static constexpr const char* getMqttOutTopic() { return mqttOutTopic; }
  static constexpr const char* getMqttInTopic() { return mqttInTopic; }
  static constexpr const char* getMqttAvailTopic() { return mqttAvailTopic; }
  static constexpr const char* getMqttInfoTopic() { return mqttInfoTopic; }
  static constexpr const char* getMqttInfoPayload() { return mqttInfoPayload; }
  static constexpr const char* getMqttDiagPayload() { return mqttDiagPayload; }
  static constexpr uint8_t getSenderTopicBufSize() { return senderTopicBufSize; }
  static constexpr uint8_t getReceiverTopicBufSize() { return receiverTopicBufSize; }
  static constexpr uint8_t getSubtopicOffset() { return subtopicOffset; }
  static constexpr uint8_t getSubtopicSize() { return subtopicSize; }
  static constexpr uint8_t getSubSubtopicLen() { return subSubtopicLen; }
  static constexpr uint8_t getPublishTopicBufSize() { return publishTopicBufSize; }
  static constexpr uint8_t getAvailTopicBufSize() { return availTopicBufSize; }
  static constexpr uint8_t getInfoTopicBufSize() { return infoTopicBufSize; }
  static constexpr uint8_t getInfoPayloadBufSize() { return infoPayloadBufSize; }
  static constexpr uint8_t getDiagPayloadBufSize() { return diagPayloadBufSize; }
  static constexpr const char* getDiagSubtopic() { return diagSubtopic; }
  static constexpr const char* getCommonSubtopic() { return commonSubtopic; }
  static constexpr const char* getAvailOnlinePayload() { return availOnlinePayload; }
  static constexpr const char* getAvailOfflinePayload() { return availOfflinePayload; }

  /// @brief Whether a formatted text is whole.
  /// @param length What snprintf() returned for it.
  /// @param size Size of the buffer it was written to.
  /// @return `false` when it was cut short or could not be formatted; otherwise, `true`.
  [[nodiscard]] static constexpr bool isWhole(int32_t length, size_t size) {
    return (length >= 0) && (static_cast<size_t>(length) < size);
  }

  /// @brief Splits the subtopic off a received topic.
  /// @details The subscription is `iot/stod/<mac>/#`, and MQTT's `#` matches the parent level as
  /// well, so `iot/stod/<mac>` - one character shorter than the offset - is delivered here too.
  /// Stepping over it blindly would read past the topic's terminator and into the payload that
  /// follows it in the client's buffer.
  /// @param topic Topic as received.
  /// @return Pointer to the subtopic within `topic`, or `nullptr` when the topic is too short.
  [[nodiscard]] static const char* getSubtopicOf(const char* topic) {
    if(topic == nullptr) { return nullptr; }
    if(strnlen(topic, subtopicOffset) < subtopicOffset) { return nullptr; }
    return topic + subtopicOffset;
  }

  MqttTopics() = delete;                                              // Delete constructor.
  ~MqttTopics() = delete;                                             // Delete destructor.
  MqttTopics(const MqttTopics&) = delete;                             // Define copy constructor.
  MqttTopics& operator=(const MqttTopics&) = delete;                  // Define copy assignment operator.
  MqttTopics(MqttTopics&&) = delete;                                  // Define move constructor.
  MqttTopics& operator=(MqttTopics&&) = delete;                       // Define move assignment operator.
};
