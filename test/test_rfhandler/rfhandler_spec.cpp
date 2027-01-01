#include "rfHandler.hpp"
#include "Arduino.h"
#include "RCSwitch.h"
#include "BDDTest.h"
#include <string>

static constexpr uint8_t RX_PIN = 1U;
static constexpr uint8_t TX_PIN = 3U;

static void resetEnv() {
  MqttBase::resetState();
  RCSwitch::resetState();
  resetGpioState();
  setFakeMillis(0U);
}

// ---- receive path (run) ----

bool test_received_frame_is_published_as_json() {
  IT("run() publishes a received RF frame as the RfReceived JSON");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  RCSwitch::injectReceived(123456ULL, 24U, 1U, 350U);
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 1);
  IS_TRUE(MqttBase::lastMessage ==
          R"({"RfReceived":{"Data":123456,"Bits":24,"Protocol":1,"Pulse":350}})");
  IS_FALSE(RCSwitch::rxAvailable);                   // resetAvailable() was called
  END_IT
}

bool test_no_frame_publishes_nothing() {
  IT("run() with no frame available publishes nothing");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 0);
  END_IT
}

bool test_duplicate_within_window_is_filtered() {
  IT("an identical frame arriving within the dedup window is suppressed");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  RCSwitch::injectReceived(555ULL, 24U, 1U, 320U);
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 1);
  setFakeMillis(50U);                                // < 100 ms dedup window
  RCSwitch::injectReceived(555ULL, 24U, 1U, 320U);   // same data/bits/protocol
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 1);               // still 1: duplicate filtered
  END_IT
}

bool test_duplicate_after_window_passes() {
  IT("the same frame is published again once the dedup window has elapsed");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  RCSwitch::injectReceived(555ULL, 24U, 1U, 320U);
  IS_TRUE(task.run());
  setFakeMillis(101U);                               // > 100 ms: window expired, last data cleared
  RCSwitch::injectReceived(555ULL, 24U, 1U, 320U);
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 2);
  END_IT
}

bool test_different_frame_within_window_passes() {
  IT("a frame differing in data is published even within the dedup window");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  RCSwitch::injectReceived(555ULL, 24U, 1U, 320U);
  IS_TRUE(task.run());
  setFakeMillis(20U);
  RCSwitch::injectReceived(777ULL, 24U, 1U, 320U);   // different data
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 2);
  END_IT
}

bool test_the_repeats_of_two_remotes_are_told_apart() {
  IT("two remotes whose repeats come mixed are each published once, until one is pressed again");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  uint32_t now = 1000U;
  for(uint8_t i = 0U; i < 10U; i++) {
    RCSwitch::injectReceived(((i % 2U) == 0U) ? 555ULL : 777ULL, 24U, 1U, 320U);
    now += 45U;
    setFakeMillis(now);
    IS_TRUE(task.run());
  }
  IS_EQUAL(MqttBase::messageCount, 2);
  for(uint8_t i = 0U; i < 4U; i++) {                 // one of them stays on the air
    now += 45U;
    setFakeMillis(now);
    RCSwitch::injectReceived(777ULL, 24U, 1U, 320U);
    IS_TRUE(task.run());
  }
  IS_EQUAL(MqttBase::messageCount, 2);
  RCSwitch::injectReceived(555ULL, 24U, 1U, 320U);   // silent since, so this is a new press
  IS_TRUE(task.run());
  IS_EQUAL(MqttBase::messageCount, 3);
  END_IT
}

bool test_a_flood_of_different_frames_is_limited() {
  IT("different frames in a flood are published up to a burst, then a few a second, and freely after a pause");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  Task& task = rf;
  uint32_t now = 0U;
  uint64_t code = 1U;
  for(; now < 10000U; now += 10U) {                  // 100 codes a second for ten seconds
    setFakeMillis(now);
    RCSwitch::injectReceived(code++, 24U, 1U, 320U);
    IS_TRUE(task.run());                             // a dropped frame is no failure
    IS_FALSE(RCSwitch::rxAvailable);
  }
  IS_EQUAL(MqttBase::messageCount, 20 + 49);         // the burst, and one for every 200 ms
  now += 4000U;
  setFakeMillis(now);
  for(uint32_t i = 0U; i < 25U; i++) {
    RCSwitch::injectReceived(code++, 24U, 1U, 320U);
    IS_TRUE(task.run());
  }
  IS_EQUAL(MqttBase::messageCount, 20 + 49 + 20);    // the pause earned no more than a burst
  END_IT
}

// ---- transmit path (messageArrivedCallback) ----

bool test_mqtt_message_transmits_rf() {
  IT("a complete MQTT message sets protocol, pulse length and transmits on the next run()");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":24,"Protocol":2,"Pulse":400})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::lastProtocol, 2);
  IS_EQUAL(RCSwitch::lastPulseLength, 400);
  IS_EQUAL(RCSwitch::sendCount, 1);
  IS_EQUAL(RCSwitch::lastSentCode, 4096ULL);
  IS_EQUAL(RCSwitch::lastSentLength, 24U);
  END_IT
}

bool test_the_callback_itself_does_not_touch_the_transceiver() {
  IT("the MQTT callback only queues: nothing reaches the transceiver until run()");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":24,"Protocol":2,"Pulse":400})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  // The callback runs inside PubSubClient::loop(); a transmit there blocks the MQTT client for
  // the whole air time of the frame, so the work has to belong to the task instead.
  IS_EQUAL(RCSwitch::sendCount, 0);
  IS_EQUAL(RCSwitch::lastProtocol, 0);
  IS_EQUAL(RCSwitch::lastPulseLength, 0);
  END_IT
}

bool test_queued_commands_transmit_in_arrival_order() {
  IT("two commands arriving before a run() are transmitted one per run, in order");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument first;
  JsonDocument second;
  IS_TRUE(deserializeJson(first, R"({"Data":1111,"Bits":24,"Protocol":1,"Pulse":350})") == DeserializationError::Ok);
  IS_TRUE(deserializeJson(second, R"({"Data":2222,"Bits":32,"Protocol":2,"Pulse":400})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(first);
  mqttSide.messageArrivedCallback(second);
  IS_EQUAL(RCSwitch::sendCount, 0);                  // neither went out from the callback

  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 1);                  // one frame per pass, so a burst cannot
  IS_EQUAL(RCSwitch::lastSentCode, 1111ULL);         // hold the loop for several air times
  IS_EQUAL(RCSwitch::lastProtocol, 1);

  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 2);
  IS_EQUAL(RCSwitch::lastSentCode, 2222ULL);
  IS_EQUAL(RCSwitch::lastSentLength, 32U);
  IS_EQUAL(RCSwitch::lastProtocol, 2);
  END_IT
}

bool test_mqtt_message_without_data_does_not_transmit() {
  IT("an MQTT message with zero data sets protocol/pulse but does not transmit");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":0,"Bits":24,"Protocol":2,"Pulse":400})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::lastProtocol, 2);               // a configure-only message still applies
  IS_EQUAL(RCSwitch::lastPulseLength, 400);
  IS_EQUAL(RCSwitch::sendCount, 0);                  // data == 0 -> no send
  END_IT
}

bool test_a_received_frame_survives_a_transmit_in_the_same_pass() {
  IT("a frame waiting to be read is published before the pass transmits anything");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;

  // A command is queued and a frame arrives before the task gets its turn. Transmitting turns
  // the receiver off and back on, so anything not read by then is gone.
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":24,"Protocol":1,"Pulse":350})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  RCSwitch::injectReceived(0x1234U, 24U, 1U, 350U);

  IS_TRUE(rf.run());

  IS_EQUAL(MqttBase::messageCount, 1U);              // the received frame was published
  IS_EQUAL(RCSwitch::sendCount, 1);                  // and the queued command still went out
  END_IT
}

bool test_a_queued_command_goes_out_even_when_the_report_fails() {
  IT("a queued command still goes out when the frame sharing its pass cannot be published");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;

  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":24,"Protocol":1,"Pulse":350})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  RCSwitch::injectReceived(0x1234U, 24U, 1U, 350U);

  // Nothing can be published while the link is down. What the queue is holding has nothing to do
  // with that, and the queue is the only place it is being kept.
  MqttBase::sendResult = false;
  IS_FALSE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 1);
  END_IT
}

bool test_an_implausible_pulse_length_is_rejected() {
  IT("a pulse length no 433 MHz remote could use is rejected instead of transmitted");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  // The transmission is a bit-banged blocking delay, so the payload would decide how long the
  // node stops responding - here 6 seconds per pulse.
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":24,"Protocol":1,"Pulse":6000000})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 0);
  IS_EQUAL(RCSwitch::lastPulseLength, 0);
  END_IT
}

bool test_a_too_short_pulse_length_is_rejected() {
  IT("a pulse length below the usable range is rejected too");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":24,"Protocol":1,"Pulse":3})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 0);
  END_IT
}

bool test_a_zero_pulse_length_keeps_the_current_one() {
  IT("a zero pulse length still means keep the current setting, not reject the command");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument first;
  IS_TRUE(deserializeJson(first, R"({"Data":1111,"Bits":24,"Protocol":1,"Pulse":400})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(first);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::lastPulseLength, 400);

  JsonDocument second;
  IS_TRUE(deserializeJson(second, R"({"Data":2222,"Bits":24,"Protocol":1,"Pulse":0})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(second);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 2);                  // the command went out
  IS_EQUAL(RCSwitch::lastPulseLength, 400);          // with the pulse length left as it was
  END_IT
}

bool test_mqtt_message_missing_fields_is_ignored() {
  IT("an MQTT message missing required fields transmits nothing");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 0);
  IS_EQUAL(RCSwitch::lastProtocol, 0);
  END_IT
}

bool test_an_oversized_bit_length_is_rejected() {
  IT("a bit length past 64 is dropped instead of queued");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  // RCSwitch::send() evaluates `code & (1ULL << i)` for i down from length-1, so anything past
  // 64 is an undefined shift - and the bit count is also half of the blocking air time.
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":100,"Protocol":1,"Pulse":350})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 0);
  IS_EQUAL(RCSwitch::lastProtocol, 0);   // nothing was applied either: the whole command is dropped
  END_IT
}

bool test_the_largest_valid_bit_length_still_transmits() {
  IT("a 64-bit command is still accepted");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":64,"Protocol":1,"Pulse":350})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::sendCount, 1);
  IS_EQUAL(RCSwitch::lastSentLength, 64U);
  END_IT
}

bool test_every_field_has_to_be_there() {
  IT("a message lacking any one field, or carrying it as another type, is ignored");
  static const char* const messages[] = { R"({"Bits":24,"Protocol":2,"Pulse":400})", R"({"Data":4096,"Protocol":2,"Pulse":400})", R"({"Data":4096,"Bits":24,"Pulse":400})",
                                          R"({"Data":4096,"Bits":24,"Protocol":2})", R"({"Data":-1,"Bits":24,"Protocol":2,"Pulse":400})", R"({"Data":4096,"Bits":-24,"Protocol":2,"Pulse":400})",
                                          R"({"Data":4096,"Bits":24,"Protocol":"2","Pulse":400})", R"({"Data":4096,"Bits":24,"Protocol":2,"Pulse":null})" };
  for(const char* const message : messages) {
    resetEnv();
    Connectivity conn;
    RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
    MqttBase& mqttSide = rf;
    JsonDocument doc;
    IS_TRUE(deserializeJson(doc, message) == DeserializationError::Ok);
    mqttSide.messageArrivedCallback(doc);
    IS_TRUE(rf.run());
    IS_EQUAL(RCSwitch::sendCount, 0);
    IS_EQUAL(RCSwitch::lastProtocol, 0);
    IS_EQUAL(RCSwitch::lastPulseLength, 0);
  }
  END_IT
}

bool test_a_command_of_no_bits_is_not_sent() {
  IT("a command of no bits sets the transceiver up but sends nothing");
  resetEnv();
  Connectivity conn;
  RfHandler rf(conn, "rf433", RX_PIN, TX_PIN);
  MqttBase& mqttSide = rf;
  JsonDocument doc;
  IS_TRUE(deserializeJson(doc, R"({"Data":4096,"Bits":0,"Protocol":2,"Pulse":400})") == DeserializationError::Ok);
  mqttSide.messageArrivedCallback(doc);
  IS_TRUE(rf.run());
  IS_EQUAL(RCSwitch::lastProtocol, 2);
  IS_EQUAL(RCSwitch::sendCount, 0);
  END_IT
}

int main() {
  SUITE("RfHandler");
  test_received_frame_is_published_as_json();
  test_no_frame_publishes_nothing();
  test_duplicate_within_window_is_filtered();
  test_duplicate_after_window_passes();
  test_different_frame_within_window_passes();
  test_the_repeats_of_two_remotes_are_told_apart();
  test_a_flood_of_different_frames_is_limited();
  test_mqtt_message_transmits_rf();
  test_the_callback_itself_does_not_touch_the_transceiver();
  test_queued_commands_transmit_in_arrival_order();
  test_a_received_frame_survives_a_transmit_in_the_same_pass();
  test_a_queued_command_goes_out_even_when_the_report_fails();
  test_an_implausible_pulse_length_is_rejected();
  test_a_too_short_pulse_length_is_rejected();
  test_a_zero_pulse_length_keeps_the_current_one();
  test_mqtt_message_without_data_does_not_transmit();
  test_mqtt_message_missing_fields_is_ignored();
  test_an_oversized_bit_length_is_rejected();
  test_the_largest_valid_bit_length_still_transmits();
  test_every_field_has_to_be_there();
  test_a_command_of_no_bits_is_not_sent();
  FINISH
}
