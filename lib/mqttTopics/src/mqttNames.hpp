#pragma once

#include <stddef.h>                                                 /// size_t.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <stdio.h>                                                  /// snprintf_P.
#include <string.h>                                                 /// strchr.
#include <pgmspace.h>                                               /// PSTR and snprintf_P.
#include "mqttTopics.hpp"                                           /// The formats and the sizes of the topics.

/// @brief What a device is called on the broker: its client name and the topics it uses.
struct MqttNames final {
  char client[32]{};                                                ///< MQTT client identifier.
  char sender[MqttTopics::getSenderTopicBufSize()]{};               ///< Base topic for outgoing messages.
  char receiver[MqttTopics::getReceiverTopicBufSize()]{};           ///< Topic for incoming messages.
  char availability[MqttTopics::getAvailTopicBufSize()]{};          ///< Topic for online/offline signalling.

  /// @brief The part of the build environment's name that says what the device is.
  /// @param envName Name of the build environment, `<prefix>_<device id>`.
  /// @return The device id within `envName`, or `nullptr` when there is none.
  [[nodiscard]] static const char* getDeviceId(const char* envName) {
    const char* underscore = strchr(envName, '_');
    return ((underscore == nullptr) || (underscore[1] == '\0')) ? nullptr : (underscore + 1);
  }

  /// @brief Builds every name.
  /// @param deviceId What the device is, see getDeviceId().
  /// @param mac The device's MAC address.
  /// @return `false` when any of them does not fit. A client name cut short would lose the end of the
  /// MAC address, and two devices of one name keep throwing each other off the broker.
  [[nodiscard]] bool build(const char* deviceId, const uint8_t (&mac)[6]) {
    char macHex[MqttTopics::getMacHexLen() + 1U]{};
    const int32_t macHexLength = snprintf_P(macHex, sizeof(macHex), PSTR("%02x%02x%02x%02x%02x%02x"), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    const int32_t senderLength = snprintf_P(sender, sizeof(sender), MqttTopics::getMqttOutTopic(), macHex);
    const int32_t receiverLength = snprintf_P(receiver, sizeof(receiver), MqttTopics::getMqttInTopic(), macHex);
    const int32_t availabilityLength = snprintf_P(availability, sizeof(availability), MqttTopics::getMqttAvailTopic(), sender);
    const int32_t clientLength = snprintf_P(client, sizeof(client), MqttTopics::getMqttClientName(), deviceId, macHex);
    return MqttTopics::isWhole(macHexLength, sizeof(macHex)) && MqttTopics::isWhole(senderLength, sizeof(sender)) &&
           MqttTopics::isWhole(receiverLength, sizeof(receiver)) && MqttTopics::isWhole(availabilityLength, sizeof(availability)) &&
           MqttTopics::isWhole(clientLength, sizeof(client));
  }
};
