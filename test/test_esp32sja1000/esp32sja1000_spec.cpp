#include "ESP32SJA1000.h"
#include "esp32CanModel.h"
#include "esp_intr_alloc.h"
#include "Arduino.h"
#include "BDDTest.h"

// The ESP32 CAN driver against the register-level model in test/_shims/src/esp32CanModel.h.
// These cover the gateway's transmit path - what endPacket() does when nothing on the bus
// answers, and what the driver does once the controller has dropped into bus-off - plus the
// receive contract the two drivers have to share.

static ESP32SJA1000& controller() {
  static ESP32SJA1000 can;
  return can;
}

static bool startController(Esp32CanModel::TxBehaviour behaviour) {
  esp32Can.reset();
  const bool started = controller().begin(500000U) == 1U;
  esp32Can.setTxBehaviour(behaviour);
  return started;
}

static bool sendOneFrame() {
  const uint8_t payload[2] = { 0xA1U, 0xB2U };
  if(controller().beginExtendedPacket(0x0000001AU, 2U) == 0U) { return false; }
  if(controller().write(payload, sizeof(payload)) != sizeof(payload)) { return false; }
  return controller().endPacket() != 0U;
}

// Hands the model one standard frame and takes it back out through the driver.
static bool receiveOneFrame(uint16_t id, uint8_t dlc) {
  const uint8_t payload[8] = { 0x5AU, 0xC3U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U };
  esp32Can.queueStandardFrame(id, payload, dlc);
  return controller().parsePacket() == dlc;
}

// Hands the model one extended frame and takes it back out through the driver.
static bool receiveOneExtendedFrame(uint32_t extId, uint8_t dlc) {
  const uint8_t payload[8] = { 0x5AU, 0xC3U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U };
  esp32Can.queueExtendedFrame(extId, payload, dlc);
  return controller().parsePacket() == dlc;
}

// The 29-bit identifier this protocol packs: receiver, command, sender.
static uint32_t extIdOf(uint16_t to, uint16_t cmd, uint16_t from) {
  return (static_cast<uint32_t>(to) & 0x3FFU) |
         ((static_cast<uint32_t>(cmd) & 0x1FFU) << 10U) |
         ((static_cast<uint32_t>(from) & 0x3FFU) << 19U);
}

bool test_begin_leaves_the_controller_out_of_reset() {
  IT("begin() brings the controller out of reset mode");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_FALSE(esp32Can.isInResetMode());
  END_IT
}

bool test_a_frame_is_transmitted_when_the_bus_answers() {
  IT("endPacket() reports success once the controller signals transmission complete");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_TRUE(sendOneFrame());
  IS_EQUAL(esp32Can.getTransmitRequests(), 1U);
  END_IT
}

bool test_transmit_does_not_wait_for_the_bus() {
  IT("endPacket() hands the frame to the controller instead of waiting for the bus to take it");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::NeverEnds));
  setFakeMillis(0U);
  esp32Can.setPollDurationMs(1U);                 // one modelled millisecond per status poll
  IS_TRUE(controller().txReady());                // free before the first frame
  IS_TRUE(sendOneFrame());
  IS_EQUAL(esp32Can.getTransmitRequests(), 1U);
  // A pass of the cooperative loop cannot afford to wait out a 50 ms transmit timeout, so what
  // this asserts is that the clock barely moved.
  IS_TRUE(millis() < 10U);
  IS_FALSE(controller().txReady());               // the controller is still holding the frame
  clearFakeMillis();
  END_IT
}

bool test_a_frame_nobody_takes_is_abandoned() {
  IT("a transmit buffer still busy past the timeout is aborted, so later frames can go out");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::NeverEnds));
  setFakeMillis(0U);
  IS_TRUE(controller().txReady());
  IS_TRUE(sendOneFrame());
  IS_FALSE(controller().txReady());               // first refusal starts the clock on the frame
  setFakeMillis(1000U);
  IS_FALSE(controller().txReady());               // past the timeout the frame is given up on
  IS_EQUAL(esp32Can.getTransmitAborts(), 1U);

  esp32Can.setTxBehaviour(Esp32CanModel::TxBehaviour::Completes);
  IS_TRUE(controller().txReady());                // and the slot is usable again
  IS_TRUE(sendOneFrame());
  clearFakeMillis();
  END_IT
}

bool test_bus_off_is_recovered() {
  IT("a controller left in bus-off is brought back instead of staying mute");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::BusOff));
  IS_TRUE(controller().txReady());
  IS_TRUE(sendOneFrame());                        // the frame is lost, that is expected
  IS_TRUE(controller().isBusOff());
  IS_TRUE(esp32Can.isInResetMode());              // bus-off latched the controller in reset mode

  // Recovery is the driver's job on this part: the CAN spec's 128x11 recessive-bit wait only
  // starts once software clears the reset bit, so nothing happens until someone does.
  controller().recoverFromBusOff();
  IS_FALSE(esp32Can.isInResetMode());

  esp32Can.setTxBehaviour(Esp32CanModel::TxBehaviour::Completes);
  IS_TRUE(controller().txReady());
  IS_TRUE(sendOneFrame());                        // the bus works again
  END_IT
}

bool test_nothing_of_an_overrun_is_handed_over() {
  IT("frames the receive buffer had no room for are counted, not handed over, whatever the status says");
  for(const uint8_t frames : { static_cast<uint8_t>(1U), static_cast<uint8_t>(20U), static_cast<uint8_t>(64U) }) {
    IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
    const uint32_t before = controller().getOverrunRxFrames();
    esp32Can.overrun(frames);
    IS_EQUAL(controller().parsePacket(), 0U);
    IS_EQUAL(controller().packetId(), CANController::noId);
    IS_TRUE(controller().isOverrun());
    IS_EQUAL(controller().getOverrunRxFrames() - before, frames);
    IS_EQUAL(esp32Can.reg(Esp32CanModel::regRmc), 0U);         // a waiting frame would keep the interrupt line up
    IS_EQUAL(esp32Can.reg(Esp32CanModel::regIer), 0U);
    IS_FALSE(receiveOneExtendedFrame(extIdOf(10U, 4U, 26U), 8U));  // nor what comes before the recovery
  }
  END_IT
}

bool test_an_overrun_is_recovered_with_the_settings_kept() {
  IT("after an overrun the receive buffer is in step again and the filter as it was");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_EQUAL(controller().filterExtended(10U, 0x3FFU), 1U);
  esp32Can.overrun(5U);
  IS_EQUAL(controller().parsePacket(), 0U);
  uint8_t before[8];
  static constexpr uint8_t kept[] = { 0x06U, 0x07U, 0x08U, 0x1FU };    // bus timing, output control, clock divider
  for(uint8_t i = 0U; i < sizeof(kept); i++) { before[i] = esp32Can.reg(kept[i]); }

  controller().recoverFromOverrun();
  IS_FALSE(controller().isOverrun());
  IS_FALSE(esp32Can.isInResetMode());
  IS_EQUAL(esp32Can.reg(Esp32CanModel::regIer), 1U);
  for(uint8_t i = 0U; i < sizeof(kept); i++) { IS_EQUAL(esp32Can.reg(kept[i]), before[i]); }
  IS_TRUE(receiveOneExtendedFrame(extIdOf(10U, 4U, 26U), 8U));
  uint8_t data[8] = {};
  IS_EQUAL(controller().readBytes(data, sizeof(data)), sizeof(data));
  IS_EQUAL(data[0], 0x5AU);
  IS_FALSE(receiveOneExtendedFrame(extIdOf(11U, 4U, 26U), 8U));
  END_IT
}

bool test_the_recovery_sends_the_frame_it_cut_off_again() {
  IT("a frame on its way out when an overrun is recovered is sent again, one that has left is not");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::NeverEnds));
  IS_TRUE(controller().txReady());
  IS_TRUE(sendOneFrame());
  controller().recoverFromOverrun();
  IS_EQUAL(esp32Can.transmitted().size(), 2U);
  IS_EQUAL(esp32Can.transmitted()[1].id, esp32Can.transmitted()[0].id);
  IS_EQUAL(esp32Can.transmitted()[1].data[1], 0xB2U);

  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_TRUE(controller().txReady());
  IS_TRUE(sendOneFrame());
  controller().recoverFromOverrun();
  IS_EQUAL(esp32Can.transmitted().size(), 1U);
  END_IT
}

bool test_a_standard_frame_is_decoded() {
  IT("parsePacket() decodes a standard frame and hands its payload over");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_TRUE(receiveOneFrame(0x123U, 2U));
  IS_EQUAL(controller().packetId(), 0x123U);
  IS_FALSE(controller().packetExtended());
  IS_FALSE(controller().packetRtr());
  uint8_t received[2] = { 0U };
  IS_EQUAL(controller().readBytes(received, sizeof(received)), sizeof(received));
  IS_EQUAL(received[0], 0x5AU);
  IS_EQUAL(received[1], 0xC3U);
  END_IT
}

bool test_an_empty_controller_leaves_no_frame_behind() {
  IT("parsePacket() clears the previous frame once the controller has nothing waiting");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_TRUE(receiveOneFrame(0x123U, 2U));
  uint8_t received[2] = { 0U };
  IS_EQUAL(controller().readBytes(received, sizeof(received)), sizeof(received));

  // Reading the frame released the buffer, so this pass finds an empty controller. The AVR
  // side tells a zero-length frame from "nothing" by the id alone, which only works while both
  // drivers answer noId here.
  IS_EQUAL(controller().parsePacket(), 0U);
  IS_EQUAL(controller().packetId(), CANController::noId);
  IS_EQUAL(controller().packetDlc(), 0U);
  IS_EQUAL(controller().available(), 0);
  END_IT
}

bool test_an_unfiltered_controller_takes_every_frame() {
  IT("begin() leaves the acceptance filter open, so any identifier arrives");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_TRUE(receiveOneFrame(0x123U, 2U));
  IS_TRUE(receiveOneFrame(0x456U, 2U));
  IS_EQUAL(esp32Can.getFilteredFrames(), 0U);
  END_IT
}

bool test_a_standard_filter_admits_only_its_own_identifier() {
  IT("filter() lets the configured standard identifier through and turns the others away");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_EQUAL(controller().filter(0x123U, 0x7FFU), 1U);

  IS_TRUE(receiveOneFrame(0x123U, 2U));
  IS_EQUAL(controller().packetId(), 0x123U);

  // One bit apart, and the mask covers every identifier bit, so the controller never holds it.
  IS_FALSE(receiveOneFrame(0x122U, 2U));
  IS_EQUAL(controller().packetId(), CANController::noId);
  IS_EQUAL(esp32Can.getFilteredFrames(), 1U);
  END_IT
}

bool test_an_extended_filter_admits_the_address_it_is_set_to() {
  IT("filterExtended() lets a frame addressed to the configured receiver through");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_EQUAL(controller().filterExtended(10U, 0x3FFU), 1U);

  const uint32_t addressed = extIdOf(10U, 4U, 26U);
  IS_TRUE(receiveOneExtendedFrame(addressed, 2U));
  IS_EQUAL(controller().packetId(), addressed);
  IS_EQUAL(esp32Can.getFilteredFrames(), 0U);
  END_IT
}

bool test_an_extended_filter_turns_away_every_other_address() {
  IT("filterExtended() turns away a frame addressed to somebody else");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  IS_EQUAL(controller().filterExtended(10U, 0x3FFU), 1U);

  // The mask names all ten receiver-address bits, so the neighbours of this address are as
  // foreign as any other: the gateway routes an arriving frame by its sender, and would hand a
  // frame addressed elsewhere to whichever driver answers for that sender.
  for(uint16_t to = 0U; to < 16U; to++) {
    if(to == 10U) { continue; }
    IS_FALSE(receiveOneExtendedFrame(extIdOf(to, 4U, 26U), 2U));
    IS_EQUAL(controller().packetId(), CANController::noId);
  }
  IS_EQUAL(esp32Can.getFilteredFrames(), 15U);
  END_IT
}

bool test_what_no_frame_can_carry_is_refused() {
  IT("an identifier or a length no frame can carry is refused, and nothing goes out without a packet begun");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  const uint8_t payload[1] = { 0x11U };
  IS_EQUAL(controller().beginPacket(0x800U, 1U), 0U);
  IS_EQUAL(controller().beginPacket(0x7FFU, 9U), 0U);
  IS_EQUAL(controller().beginExtendedPacket(0x20000000U, 1U), 0U);
  IS_EQUAL(controller().beginExtendedPacket(0x1FFFFFFFU, 9U), 0U);
  IS_EQUAL(controller().write(payload, 1U), 0U);
  IS_EQUAL(controller().endPacket(), 0U);
  IS_EQUAL(controller().beginPacket(0x7FFU, 8U), 1U);
  IS_EQUAL(controller().beginExtendedPacket(0x1FFFFFFFU, 8U), 1U);
  IS_EQUAL(controller().endPacket(), 1U);
  IS_EQUAL(controller().endPacket(), 0U);
  END_IT
}

bool test_a_length_past_eight_is_eight_bytes() {
  IT("a frame whose length field says more than eight hands over eight bytes and no more");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  const uint8_t payload[15] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U };
  esp32Can.queueExtendedFrame(0x0000001AU, payload, 8U);
  esp32Can.setHeadFrameInfo(0x8FU);
  IS_EQUAL(controller().parsePacket(), 8U);
  IS_EQUAL(controller().packetDlc(), 8U);
  IS_EQUAL(controller().available(), 8U);
  IS_EQUAL(controller().peek(), 1);
  IS_EQUAL(controller().read(), 1);
  uint8_t received[12] = { 0U };
  IS_EQUAL(controller().readBytes(received, 3U), 3U);               // no more than was asked for
  IS_EQUAL(received[2], 4U);
  IS_EQUAL(received[3], 0U);
  IS_EQUAL(controller().readBytes(received, sizeof(received)), 4U); // no more than there is
  IS_EQUAL(received[3], 8U);
  IS_EQUAL(received[4], 0U);
  IS_EQUAL(controller().peek(), -1);
  IS_EQUAL(controller().read(), -1);
  END_IT
}

bool test_a_remote_frame_carries_no_bytes() {
  IT("a remote frame reports the length it asks for and hands over no bytes");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::Completes));
  const uint8_t leftovers[4] = { 1U, 2U, 3U, 4U };
  esp32Can.queueExtendedFrame(0x0000001AU, leftovers, 4U);
  esp32Can.setHeadFrameInfo(0xC4U);
  IS_EQUAL(controller().parsePacket(), 4U);
  IS_TRUE(controller().packetRtr());
  IS_EQUAL(controller().available(), 0U);
  IS_EQUAL(controller().read(), -1);
  END_IT
}

bool test_a_frame_still_within_its_time_is_not_abandoned() {
  IT("a frame the bus has not taken yet is left alone until its time is up");
  IS_TRUE(startController(Esp32CanModel::TxBehaviour::NeverEnds));
  setFakeMillis(5000U);
  IS_TRUE(sendOneFrame());
  setFakeMillis(5010U);
  IS_FALSE(controller().txReady());
  IS_EQUAL(esp32Can.getTransmitAborts(), 0U);
  setFakeMillis(6000U);
  IS_FALSE(controller().txReady());
  IS_EQUAL(esp32Can.getTransmitAborts(), 1U);
  IS_FALSE(controller().txReady());               // given up on once, not on every look
  IS_EQUAL(esp32Can.getTransmitAborts(), 1U);
  clearFakeMillis();
  END_IT
}

int main() {
  SUITE("ESP32SJA1000");
  test_begin_leaves_the_controller_out_of_reset();
  test_a_frame_is_transmitted_when_the_bus_answers();
  test_transmit_does_not_wait_for_the_bus();
  test_a_frame_nobody_takes_is_abandoned();
  test_bus_off_is_recovered();
  test_nothing_of_an_overrun_is_handed_over();
  test_an_overrun_is_recovered_with_the_settings_kept();
  test_the_recovery_sends_the_frame_it_cut_off_again();
  test_a_standard_frame_is_decoded();
  test_an_empty_controller_leaves_no_frame_behind();
  test_an_unfiltered_controller_takes_every_frame();
  test_a_standard_filter_admits_only_its_own_identifier();
  test_an_extended_filter_admits_the_address_it_is_set_to();
  test_an_extended_filter_turns_away_every_other_address();
  test_what_no_frame_can_carry_is_refused();
  test_a_length_past_eight_is_eight_bytes();
  test_a_remote_frame_carries_no_bytes();
  test_a_frame_still_within_its_time_is_not_abandoned();
  FINISH
}
