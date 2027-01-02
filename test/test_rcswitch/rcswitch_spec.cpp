// The real RCSwitch driver against the shim's pulse recorder. Every other suite replaces the
// driver with test/_shims/src/RCSwitch.h, so the library is lib_ignored for native_test and the
// source is pulled in here by path: this is the only suite that sees what actually goes on the
// transmitter pin.
#include "../../lib/RCSwitch/src/RCSwitch.cpp"   // NOLINT(bugprone-suspicious-include)
#include "Arduino.h"
#include "BDDTest.h"
#include "interruptAt.hpp"

namespace {
  constexpr uint8_t kTxPin = 5U;                   // What the rad node wires the transmitter to.

  constexpr uint8_t kRxPin = 4U;

  /// @brief Lets the receiver pin change its level, `microseconds` after it last did.
  void edgeAfter(uint32_t& now, uint32_t microseconds) {
    now += microseconds;
    setFakeMicros(now);
    triggerInterrupt(kRxPin);
  }

  /// @brief Puts the driver on the transmitter pin and starts recording what it drives there.
  void prepare(RCSwitch& driver, int32_t protocolNumber) {
    resetGpioState();
    driver.enableTransmit(kTxPin);
    driver.setProtocol(protocolNumber);
    driver.setRepeatTransmit(1);
    recordPulsesOn(kTxPin);
  }

  /// @brief Duration of pulse `index`, or 0 when there is none.
  uint32_t pulseAt(uint32_t index) {
    return (index < recordedPulseCount()) ? recordedPulses()[index].microseconds : 0U;
  }

  /// @brief Level of pulse `index`, or 0xFF when there is none.
  uint8_t levelAt(uint32_t index) {
    return (index < recordedPulseCount()) ? recordedPulses()[index].level : 0xFFU;
  }
} // namespace

bool test_a_bit_goes_out_as_the_protocol_says() {
  IT("protocol 1 sends a one as 3:1 and a zero as 1:3 of its pulse length");
  RCSwitch driver;
  prepare(driver, 1);
  // Protocol 1: pulseLength 350, sync 1:31, zero 1:3, one 3:1, no preamble and no guard.
  driver.send(0b10U, 2U);
  stopRecordingPulses();
  // Header, then the two bits, then the line is left low: 4 edges per pulse pair plus the final
  // low. Each pulse is one high edge and one low edge.
  IS_EQUAL(recordedPulseCount(), 7U);
  IS_EQUAL(levelAt(0U), HIGH);
  IS_EQUAL(pulseAt(0U), 350U);                     // Header high: 1 x 350.
  IS_EQUAL(levelAt(1U), LOW);
  IS_EQUAL(pulseAt(1U), 31U * 350U);               // Header low: 31 x 350.
  IS_EQUAL(pulseAt(2U), 3U * 350U);                // One: high for 3.
  IS_EQUAL(pulseAt(3U), 350U);                     //      low for 1.
  IS_EQUAL(pulseAt(4U), 350U);                     // Zero: high for 1.
  IS_EQUAL(pulseAt(5U), 3U * 350U);                //       low for 3.
  IS_EQUAL(levelAt(6U), LOW);                      // The line is left low.
  END_IT
}

bool test_bits_go_out_most_significant_first() {
  IT("the code word goes out most significant bit first");
  RCSwitch driver;
  prepare(driver, 1);
  driver.send(0b1000U, 4U);
  stopRecordingPulses();
  // Header (2 edges), four bits (8 edges), the closing low.
  IS_EQUAL(recordedPulseCount(), 11U);
  IS_EQUAL(pulseAt(2U), 3U * 350U);                // First bit out is the 1.
  IS_EQUAL(pulseAt(4U), 350U);                     // The three zeros follow.
  IS_EQUAL(pulseAt(6U), 350U);
  IS_EQUAL(pulseAt(8U), 350U);
  END_IT
}

bool test_only_the_named_bits_are_sent() {
  IT("only as many bits as the length names are sent, whatever else the code word holds");
  RCSwitch driver;
  prepare(driver, 1);
  driver.send(0xFFFFFFFFU, 3U);
  stopRecordingPulses();
  IS_EQUAL(recordedPulseCount(), 2U + (3U * 2U) + 1U);
  END_IT
}

bool test_a_full_width_code_word_is_sent_whole() {
  IT("a 64-bit code word is sent whole, the top bit included");
  RCSwitch driver;
  prepare(driver, 1);
  // 64 is the width rfHandler caps a command at, because the bit test RCSwitch::send() does
  // (`code & (1ULL << i)`) is undefined past it. The top bit has to come out as a one.
  driver.send(1ULL << 63U, 64U);
  stopRecordingPulses();
  IS_EQUAL(recordedPulseCount(), 2U + (64U * 2U) + 1U);
  IS_EQUAL(pulseAt(2U), 3U * 350U);                // Bit 63 is the one.
  IS_EQUAL(pulseAt(4U), 350U);                     // Bit 62 is a zero.
  IS_EQUAL(pulseAt(2U + (63U * 2U)), 350U);        // So is bit 0.
  END_IT
}

bool test_a_repeat_sends_the_same_frame_again() {
  IT("a repeat count sends the whole frame that many times");
  resetGpioState();
  RCSwitch driver;
  driver.enableTransmit(kTxPin);
  driver.setProtocol(1);
  driver.setRepeatTransmit(3);
  recordPulsesOn(kTxPin);
  driver.send(0b1U, 1U);
  stopRecordingPulses();
  // Header plus one bit is 4 edges; three of those, then the single closing low.
  IS_EQUAL(recordedPulseCount(), (3U * 4U) + 1U);
  IS_EQUAL(pulseAt(0U), 350U);                     // Each repeat opens with the header again.
  IS_EQUAL(pulseAt(4U), 350U);
  IS_EQUAL(pulseAt(8U), 350U);
  END_IT
}

bool test_an_inverted_protocol_starts_low() {
  IT("an inverted protocol drives every pulse the other way round");
  RCSwitch driver;
  prepare(driver, 1);
  // The table this fork carries holds one protocol, and it is not inverted; a caller wanting
  // inversion brings its own description, which is what setProtocol(Protocol) is for.
  driver.setProtocol(RCSwitch::Protocol{ 350U, 0U, { 0U, 0U }, 1U, { 1U, 31U }, { 1U, 3U }, { 3U, 1U }, true, 0U });
  driver.send(0b1U, 1U);
  stopRecordingPulses();
  IS_EQUAL(levelAt(0U), LOW);                      // The header's first part is low now,
  IS_EQUAL(pulseAt(0U), 350U);                     // for the length its `high` field names.
  IS_EQUAL(levelAt(1U), HIGH);
  IS_EQUAL(pulseAt(1U), 31U * 350U);
  IS_EQUAL(levelAt(2U), LOW);                      // And so is the bit that follows.
  IS_EQUAL(pulseAt(2U), 3U * 350U);
  END_IT
}

bool test_a_preamble_is_sent_once_per_two_of_its_factor() {
  IT("the preamble goes out as half its factor, rounded up");
  RCSwitch driver;
  prepare(driver, 1);
  // A preamble pulse carries two of the factor's parts, so an odd factor still costs a whole
  // pulse: 3 means two pulses, the second of which is only half used.
  driver.setProtocol(RCSwitch::Protocol{ 350U, 3U, { 2U, 4U }, 1U, { 1U, 31U }, { 1U, 3U }, { 3U, 1U }, false, 0U });
  driver.send(0b1U, 1U);
  stopRecordingPulses();
  // Two preamble pulses (4 edges), the header (2), the bit (2), the closing low.
  IS_EQUAL(recordedPulseCount(), 9U);
  IS_EQUAL(pulseAt(0U), 2U * 350U);
  IS_EQUAL(pulseAt(1U), 4U * 350U);
  IS_EQUAL(pulseAt(2U), 2U * 350U);
  IS_EQUAL(pulseAt(3U), 4U * 350U);
  IS_EQUAL(pulseAt(4U), 350U);                     // Then the header.
  END_IT
}

bool test_the_pulse_length_can_be_overridden() {
  IT("setPulseLength() replaces the length the protocol brought with it");
  RCSwitch driver;
  prepare(driver, 1);
  driver.setPulseLength(100);
  driver.send(0b1U, 1U);
  stopRecordingPulses();
  IS_EQUAL(pulseAt(0U), 100U);                     // Header high: 1 x 100.
  IS_EQUAL(pulseAt(1U), 31U * 100U);               // Header low: 31 x 100.
  IS_EQUAL(pulseAt(2U), 3U * 100U);                // One: high for 3.
  END_IT
}

bool test_a_guard_time_holds_the_line_low_after_the_frame() {
  IT("a guard time holds the line low for its own length after the frame");
  RCSwitch driver;
  prepare(driver, 1);
  driver.setProtocol(RCSwitch::Protocol{ 350U, 0U, { 0U, 0U }, 1U, { 1U, 31U }, { 1U, 3U }, { 3U, 1U }, false, 5U });
  driver.send(0b1U, 1U);
  stopRecordingPulses();
  // Header (2 edges), the bit (2), the guard, then the closing low.
  IS_EQUAL(recordedPulseCount(), 6U);
  IS_EQUAL(levelAt(4U), LOW);
  IS_EQUAL(pulseAt(4U), 5U * 350U);
  END_IT
}

bool test_nothing_is_sent_without_a_transmitter_pin() {
  IT("send() does nothing until a transmitter pin is named");
  resetGpioState();
  RCSwitch driver;
  recordPulsesOn(kTxPin);
  driver.send(0xFFU, 8U);
  stopRecordingPulses();
  IS_EQUAL(recordedPulseCount(), 0U);
  END_IT
}

bool test_an_unknown_protocol_number_falls_back_to_the_first() {
  IT("a protocol number outside the table falls back to the first one");
  RCSwitch driver;
  prepare(driver, 1);
  // This fork carries one protocol; anything past it is out of the table.
  driver.setProtocol(static_cast<int32_t>(driver.getNumProtos()) + 1);
  driver.send(0b1U, 1U);
  stopRecordingPulses();
  IS_EQUAL(pulseAt(0U), 350U);                     // Protocol 1's header again.
  IS_EQUAL(pulseAt(1U), 31U * 350U);
  END_IT
}

bool test_a_pulse_without_its_pair_adds_no_bit() {
  IT("an odd pulse at the end of a frame adds no bit to the code");
  resetGpioState();
  RCSwitch driver;
  driver.enableReceive(kRxPin);
  uint32_t now = 1000U;
  for(uint8_t frame = 0U; frame < 3U; frame++) {
    edgeAfter(now, 31U * 350U);
    for(uint8_t i = 0U; i < 24U; i++) {             // All ones.
      edgeAfter(now, 3U * 350U);
      edgeAfter(now, 350U);
    }
    edgeAfter(now, 3U * 350U);                      // One pulse more, and the closing one.
    edgeAfter(now, 350U);
  }
  edgeAfter(now, 31U * 350U);
  IS_TRUE(driver.available());
  IS_EQUAL(driver.getReceivedBitlength(), 24U);
  IS_EQUAL(driver.getReceivedValue(), 0xFFFFFFU);
  driver.disableReceive();
  clearFakeMicros();
  END_IT
}

bool test_a_received_frame_is_decoded_once() {
  IT("a received frame is decoded, and pulses too few for a frame do not bring it back");
  resetGpioState();
  RCSwitch driver;
  driver.enableReceive(kRxPin);
  const uint64_t code = 0xA5C3E10F96B4D287ULL;     // As wide as the decoder reads.
  uint32_t now = 0U;
  for(const uint32_t noise : { 500U, 900U, 1500U }) { edgeAfter(now, noise); }
  edgeAfter(now, 31U * 350U);
  for(uint32_t i = 64U; i-- > 0U;) {
    const bool one = ((code >> i) & 1U) != 0U;
    edgeAfter(now, one ? 3U * 350U : 350U);
    edgeAfter(now, one ? 350U : 3U * 350U);
  }
  edgeAfter(now, 350U);                            // The next header,
  edgeAfter(now, 31U * 350U);                      // whose gap says that the frame is repeated.
  IS_TRUE(driver.available());
  IS_EQUAL(driver.getReceivedValue(), code);
  IS_EQUAL(driver.getReceivedBitlength(), 64U);
  driver.resetAvailable();
  IS_FALSE(driver.available());

  edgeAfter(now, 31U * 350U);                      // Another gap right behind it: no data between them.
  IS_FALSE(driver.available());
  driver.disableReceive();
  clearFakeMicros();
  END_IT
}

namespace {
  constexpr uint32_t firstCode = 0xA5C3E1U;
  constexpr uint32_t secondCode = 0x3C5A7EU;
  uint32_t edgeTime = 0U;

  /// @brief Has the receiver record a 24-bit frame; the gap behind it is also the next one's opening.
  void receiveFrame(uint32_t code) {
    for(uint32_t i = 24U; i-- > 0U;) {
      const bool one = ((code >> i) & 1U) != 0U;
      edgeAfter(edgeTime, one ? 3U * 350U : 350U);
      edgeAfter(edgeTime, one ? 350U : 3U * 350U);
    }
    edgeAfter(edgeTime, 350U);
    edgeAfter(edgeTime, 31U * 350U);
  }

  void receiveSecondFrame() { receiveFrame(secondCode); }

  /// @brief Collects one frame while the next one's last edges arrive at the given instruction.
  /// @return Whether what came out was the two frames, or the first alone, and nothing else.
  bool collectsWholeFrames(RCSwitch& driver, uint64_t position, uint64_t& length) {
    driver.enableReceive(kRxPin);
    receiveFrame(firstCode);
    bool found = false;
    length = InterruptAt::run(position, receiveSecondFrame, areInterruptsOff, [&driver, &found]() -> void { found = driver.available(); });
    if(!found || (driver.getReceivedValue() != firstCode) || (driver.getReceivedBitlength() != 24U)) { return false; }
    driver.resetAvailable();
    // Behind the first frame's buffer being given back there is room for the second, before it there is not.
    return !driver.available() || ((driver.getReceivedValue() == secondCode) && (driver.getReceivedBitlength() == 24U));
  }
}  // namespace

bool test_a_frame_arriving_while_one_is_decoded_mixes_with_nothing() {
  IT("a frame that arrives at any instruction of available() leaves both frames whole");
  resetGpioState();
  RCSwitch driver;
  driver.enableReceive(kRxPin);
  edgeTime = 0U;
  edgeAfter(edgeTime, 500U);                       // From here on the receiver's clock and this one agree.
  edgeAfter(edgeTime, 31U * 350U);
  uint64_t length = 0U;
  IS_TRUE(collectsWholeFrames(driver, UINT64_MAX, length));
  if(InterruptAt::isSupported) {
    IS_TRUE(length > 500U);
    const uint64_t stride = 1U + (length / 700U);   // The decoding in steps, the handing over in full.
    uint64_t ignored = 0U;
    bool whole = true;
    for(uint64_t at = 1U; whole && (at < length); at += ((at < 150U) || (at + 300U > length)) ? 1U : stride) { whole = collectsWholeFrames(driver, at, ignored); }
    IS_TRUE(whole);
  }
  driver.disableReceive();
  clearFakeMicros();
  END_IT
}

int main() {
  SUITE("RCSwitch");

  test_a_bit_goes_out_as_the_protocol_says();
  test_bits_go_out_most_significant_first();
  test_only_the_named_bits_are_sent();
  test_a_full_width_code_word_is_sent_whole();
  test_a_repeat_sends_the_same_frame_again();
  test_an_inverted_protocol_starts_low();
  test_a_preamble_is_sent_once_per_two_of_its_factor();
  test_the_pulse_length_can_be_overridden();
  test_a_guard_time_holds_the_line_low_after_the_frame();
  test_nothing_is_sent_without_a_transmitter_pin();
  test_an_unknown_protocol_number_falls_back_to_the_first();
  test_a_received_frame_is_decoded_once();
  test_a_pulse_without_its_pair_adds_no_bit();
  test_a_frame_arriving_while_one_is_decoded_mixes_with_nothing();
  FINISH
}
