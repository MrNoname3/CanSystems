#pragma once

#include "connectivity.hpp"                                         /// Handles the MQTT connection.
#include <Arduino.h>                                                /// Arduino libraries header.
#include "RCSwitch.h"                                               /// RF driver library.
#include "CircularBuffer.hpp"                                       /// Fixed-size queue for pending transmissions.
#include <inttypes.h>                                               /// PRIu32: uint32_t is not unsigned int on every core.

/// @brief Class for handling RF communication and integrating with MQTT.
/// This class supports receiving and transmitting RF signals, filtering duplicate data, and sending the processed data via MQTT.
class RfHandler final : public MqttBase {
private:
  static constexpr uint8_t dataOutBufSize = 116U;                   // Size of the buffer used for outgoing MQTT data messages.
  static constexpr uint8_t dataCheckTime = 100U;                    // Minimum time interval (in milliseconds) for considering redundant RF data as new one.
  static constexpr uint8_t recentCodes = 4U;                        // Codes whose repeats are told apart when they come mixed.
  // Reports that may go out in a row, and the time (in milliseconds) that earns one more: anybody
  // in radio range can send any number of different codes, and each report is an MQTT message.
  static constexpr uint32_t reportBurst = 20U;
  static constexpr uint32_t reportInterval = 200U;
  static constexpr uint16_t pendingTxQueueSize = 4U;                // Commands that may wait for their turn to be transmitted.
  // Range a 433 MHz remote's pulse can plausibly take. A transmission is a bit-banged blocking
  // delay, so an unchecked value from an MQTT payload would decide how long the node stops
  // serving anything else. 0 keeps whatever is currently set.
  static constexpr uint32_t minPulseLength = 50U;
  static constexpr uint32_t maxPulseLength = 1000U;
  // The other half of that blocking time is the bit count, and it also bounds the shift
  // RCSwitch::send() performs per bit: `code & (1ULL << i)` is undefined once i reaches 64.
  // 0 is allowed and means "no transmission", which is how a protocol- or pulse-only command
  // is expressed.
  static constexpr uint32_t maxBitLength = 64U;

  // Format string for the MQTT message containing RF data.
  static constexpr const char PROGMEM rfMessageFrame[] = R"({"RfReceived":{"Data":%)" PRIu64 R"(,"Bits":%)" PRIu32 R"(,"Protocol":%)" PRIu32 R"(,"Pulse":%)" PRIu32 R"(}})";

public:
  /// @brief Constructs the RF handler object.
  /// @param connectivity Reference to the MQTT connectivity object.
  /// @param subtopic Subtopic for MQTT messages related to RF data.
  /// @param rfRxPin GPIO pin connected to the RF receiver.
  /// @param rfTxPin GPIO pin connected to the RF transmitter.
  RfHandler(Connectivity& connectivity, const char* subtopic, uint8_t rfRxPin, uint8_t rfTxPin);

  /// @brief Destructor of the object.
  ~RfHandler() override = default;

  /// @brief Initializes the RF handler. No additional setup is required in this implementation.
  /// @return Always returns `true`.
  bool init() override { return true; }

  /// @brief Executes the RF handling logic, including receiving and sending RF data.
  /// @return `true` if the operation was successful; otherwise, `false`.
  bool run() override;

  /// @brief Publishes the HA MQTT discovery config for the RF received sensor entity.
  /// @return `true` if publishing succeeded; otherwise, `false`.
  bool publishDiscovery() override;

  /// @brief Callback invoked when an MQTT message arrives, with the payload already parsed into a JSON document.
  /// Derived classes must implement this to handle incoming messages.
  /// @param payloadJson Reference to a `JsonDocument` containing the parsed payload of the incoming message.
  void messageArrivedCallback(JsonVariant payloadJson) override;

  RfHandler(const RfHandler&) = delete;                       // Define copy constructor.
  RfHandler& operator=(const RfHandler&) = delete;            // Define copy assignment operator.
  RfHandler(RfHandler&&) = delete;                            // Define move constructor.
  RfHandler& operator=(RfHandler&&) = delete;                 // Define move assignment operator.

private:
  /// @brief Struct for storing RF data and its associated metadata.
  struct __attribute__((packed))
  RfData {
    uint64_t data;                                  // RF signal data.
    uint32_t bitLength;                             // Number of bits in the RF signal.
    uint32_t protocol;                              // Protocol used for the RF signal.
    uint32_t pulseLength;                           // Pulse length for the RF signal.

    /// @brief Default constructor initializing the RF data to zero.
    RfData() :
      data(0U),
      bitLength(0U),
      protocol(0U),
      pulseLength(0U) {}

    /// @brief Constructor initializing RF data with specified values.
    /// @param data RF signal data.
    /// @param bitLength Number of bits in the RF signal.
    /// @param protocol Protocol used for the RF signal.
    /// @param pulseLength Pulse length for the RF signal.
    RfData(uint64_t data, uint32_t bitLength, uint32_t protocol, uint32_t pulseLength) :
      data(data),
      bitLength(bitLength),
      protocol(protocol),
      pulseLength(pulseLength) {}
  };

  /// @brief A reported code, and when it was last heard.
  struct Heard {
    RfData code;
    uint32_t time = 0U;
  };

  /// @brief Finds a code heard so recently that this is the same press of a button.
  /// @param code The code received.
  /// @param actualTime The current time in milliseconds.
  /// @return Its place among the recent ones, or `nullptr` when it is a new one.
  Heard* findRecent(const RfData& code, uint32_t actualTime);

  /// @brief Remembers a reported code in place of the one heard the longest time ago.
  /// @param code The code reported.
  /// @param actualTime The current time in milliseconds.
  void remember(const RfData& code, uint32_t actualTime);

  /// @brief Takes one of the reports that may go out now.
  /// @param actualTime The current time in milliseconds.
  /// @return `true` if there was one; `false` when a received frame is to be dropped.
  bool takeReport(uint32_t actualTime);

  /// @brief Applies one queued command to the transceiver, transmitting when it carries data.
  /// @param command Command taken from the pending queue.
  void transmitCommand(const RfData& command);

  RCSwitch rfTransceiver;                                     // RF driver object for sending and receiving RF signals.
  const uint8_t rfRxPin;                                      // GPIO pin connected to the RF receiver.
  const uint8_t rfTxPin;                                      // GPIO pin connected to the RF transmitter.
  Heard recent[recentCodes];                                  // Reported codes, for filtering out their repeats.
  uint32_t reportsLeft = reportBurst;                         // Reports that may go out without waiting.
  uint32_t reportTimer = 0U;                                  // When the last of them was earned.
  CircularBuffer<RfData, pendingTxQueueSize> pendingTx;       // Commands waiting to be transmitted from run().
};
