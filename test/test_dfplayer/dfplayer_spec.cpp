#include "dfPlayer.hpp"
#include "Arduino.h"
#include "Stream.h"
#include "BDDTest.h"

// The Stream shim captures every byte DFPlayerMiniFast writes; packets are 10 bytes:
// [0]=0x7E [1]=0xFF [2]=len [3]=command [4]=feedback [5]=paramMSB [6]=paramLSB [7..8]=crc [9]=0xEF.
static constexpr uint8_t CMD_PLAY = 0x03U;
static constexpr uint8_t CMD_VOLUME = 0x06U;
static constexpr uint8_t CMD_STOP = 0x16U;

static constexpr uint8_t RX_PIN = 5U;
static constexpr uint8_t TX_PIN = 6U;
static constexpr uint8_t EN_PIN = 9U;
static constexpr uint8_t BUSY_PIN = 3U;

using LedStrip = NeoPixelBus<NeoGrbFeature, NeoWs2812xMethod>;

// Records what the player reports as unplayable.
static uint16_t reportedTrack = 0U;
static uint8_t reportCount = 0U;
static void recordPlayFailure(uint16_t track) {
  reportedTrack = track;
  ++reportCount;
}

static void resetEnv() {
  resetGpioState();
  LedStrip::resetState();
  Stream::clearCaptured();
  setFakeMillis(0U);
  reportedTrack = 0U;
  reportCount = 0U;
}

static size_t packetCount() { return Stream::captured.size() / 10U; }
static uint8_t packetCmd(size_t index) { return Stream::captured[index * 10U + 3U]; }
static uint8_t packetMsb(size_t index) { return Stream::captured[index * 10U + 5U]; }
static uint8_t packetLsb(size_t index) { return Stream::captured[index * 10U + 6U]; }

// Checksum the module expects: two's complement of bytes 1..6 (version..paramLSB).
static uint16_t expectedChecksum(size_t index) {
  uint16_t sum = 0U;
  for(size_t byteIndex = 1U; byteIndex <= 6U; ++byteIndex) {
    sum = static_cast<uint16_t>(sum + Stream::captured[index * 10U + byteIndex]);
  }
  return static_cast<uint16_t>(~sum + 1U);
}

static uint16_t packetChecksum(size_t index) {
  return static_cast<uint16_t>((static_cast<uint16_t>(Stream::captured[index * 10U + 7U]) << 8U) | Stream::captured[index * 10U + 8U]);
}

// The module holds BUSY low only while a track is sounding; it idles high.
static void setBusy(bool playing) { digitalWrite(BUSY_PIN, playing ? LOW : HIGH); }

// Advances the fake clock and runs the task once.
static void step(Task& task, uint32_t& now, uint32_t advanceMs) {
  now += advanceMs;
  setFakeMillis(now);
  (void)task.run();
}

// Walks a freshly queued track up to the point where the PLAY command was just sent
// (state: WAIT_FOR_PLAY). Returns the current fake time.
static uint32_t walkToPlay(Task& task) {
  uint32_t now = 0U;
  setFakeMillis(now);
  setBusy(false);             // module idle, as it is before a track starts
  step(task, now, 0U);        // IDLE -> TURN_ON
  step(task, now, 0U);        // TURN_ON: power pins HIGH
  step(task, now, 1001U);     // WAIT_FOR_BOOT elapsed -> SET_VOLUME
  step(task, now, 0U);        // SET_VOLUME: volume packet (+ LED color)
  step(task, now, 121U);      // WAIT_FOR_CMD elapsed -> PLAY
  step(task, now, 0U);        // PLAY: play packet, busy interrupt armed
  return now;
}

// As above, and then the module takes the command: BUSY falls and the track is running.
static uint32_t walkToPlaying(Task& task) {
  uint32_t now = walkToPlay(task);
  setBusy(true);
  step(task, now, 30U);       // WAIT_FOR_START sees BUSY low -> WAIT_FOR_PLAY
  return now;
}

// Finishes the track: busy interrupt fires, queue empties, module powers off.
static void finishTrack(Task& task, uint32_t now) {
  setBusy(false);
  triggerInterrupt(BUSY_PIN);
  step(task, now, 0U);        // WAIT_FOR_PLAY -> CHECK_QUEUE
  step(task, now, 0U);        // CHECK_QUEUE (empty) -> TURN_OFF
  step(task, now, 0U);        // TURN_OFF -> IDLE
}

// ---- tests ----

bool test_arming_the_busy_interrupt_leaves_the_other_flags_alone() {
  IT("arming the busy interrupt clears its own pending flag and no other");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;

  static constexpr uint8_t busyFlag = static_cast<uint8_t>(1U << BUSY_PIN);
  static constexpr uint8_t otherFlag = 0x80U;      // whatever else on the part left a flag standing
  EIFR.raise(busyFlag);
  EIFR.raise(otherFlag);

  player.play(1U, 20U, 0U, 0U, 0U);
  (void)walkToPlaying(task);                       // reaches PLAY, which arms the interrupt

  // The stale busy flag has to go, or the very first pass would read the previous track's end
  // as this one's. Clearing anything else would take an event nobody handled with it.
  IS_EQUAL(static_cast<uint8_t>(EIFR) & busyFlag, 0U);
  IS_EQUAL(static_cast<uint8_t>(EIFR) & otherFlag, otherFlag);
  END_IT
}

bool test_idle_without_queue_does_nothing() {
  IT("an empty queue keeps the module powered off and sends nothing");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  uint32_t now = 0U;
  step(task, now, 0U);
  step(task, now, 5000U);
  IS_EQUAL(packetCount(), 0U);
  IS_EQUAL(getDigitalWriteValue(EN_PIN), LOW);
  END_IT
}

bool test_happy_path_plays_one_track() {
  IT("a queued track powers the module, sets volume and color, plays, then powers off");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(7U, 20U, 1U, 2U, 3U);
  const uint32_t now = walkToPlaying(task);
  IS_EQUAL(getDigitalWriteValue(EN_PIN), HIGH);     // module powered during playback
  IS_EQUAL(packetCount(), 2U);
  IS_EQUAL(packetCmd(0U), CMD_VOLUME);
  IS_EQUAL(packetLsb(0U), 20U);
  IS_EQUAL(packetCmd(1U), CMD_PLAY);
  IS_EQUAL(packetMsb(1U), 0U);
  IS_EQUAL(packetLsb(1U), 7U);
  IS_EQUAL(LedStrip::lastColor.R, 1U);              // playback color shown
  IS_EQUAL(LedStrip::lastColor.G, 2U);
  IS_EQUAL(LedStrip::lastColor.B, 3U);
  finishTrack(task, now);
  IS_EQUAL(getDigitalWriteValue(EN_PIN), LOW);      // powered off after the queue drains
  IS_EQUAL(packetCount(), 2U);                      // no extra commands
  END_IT
}

bool test_sound_only_leaves_leds_untouched() {
  IT("an all-zero color request plays the track without overriding the LEDs");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  rgbLed.setColor(9U, 8U, 7U, true);                // ambient color set before playback
  IS_EQUAL(LedStrip::clearToCount, 1);
  player.play(5U, 15U, 0U, 0U, 0U);
  const uint32_t now = walkToPlaying(task);
  IS_EQUAL(LedStrip::clearToCount, 1);              // SET_VOLUME skipped the LED override
  IS_EQUAL(LedStrip::lastColor.R, 9U);
  finishTrack(task, now);
  IS_EQUAL(LedStrip::clearToCount, 2);              // TURN_OFF re-applies the saved color
  IS_EQUAL(LedStrip::lastColor.R, 9U);
  IS_EQUAL(LedStrip::lastColor.G, 8U);
  IS_EQUAL(LedStrip::lastColor.B, 7U);
  END_IT
}

bool test_busy_timeout_sends_stop() {
  IT("a track that never signals completion is stopped after the play timeout");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(7U, 20U, 1U, 2U, 3U);
  uint32_t now = walkToPlaying(task);
  step(task, now, 10001U);                          // WAIT_FOR_PLAY timeout -> stop()
  IS_EQUAL(packetCount(), 3U);
  IS_EQUAL(packetCmd(2U), CMD_STOP);
  step(task, now, 0U);                              // CHECK_QUEUE (empty) -> TURN_OFF
  step(task, now, 0U);                              // TURN_OFF -> IDLE
  IS_EQUAL(getDigitalWriteValue(EN_PIN), LOW);
  END_IT
}

bool test_queue_capacity_drops_sixth_track() {
  IT("the 5-deep play queue drops the sixth request and plays exactly five tracks");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  for(uint16_t track = 1U; track <= 6U; ++track) {
    player.play(track, 10U, 1U, 1U, 1U);
  }
  uint32_t now = 0U;
  for(int32_t i = 0; i < 60; ++i) {                 // generous pump: every wait state elapses
    triggerInterrupt(BUSY_PIN);
    step(task, now, 1100U);
  }
  size_t playCount = 0U;
  for(size_t i = 0U; i < packetCount(); ++i) {
    if(packetCmd(i) == CMD_PLAY) { ++playCount; }
  }
  IS_EQUAL(playCount, 5U);
  IS_EQUAL(getDigitalWriteValue(EN_PIN), LOW);      // drained and powered off
  END_IT
}

// The value one step past the limit is the only one a mask and a clamp agree on, so on its own
// it says nothing about which of the two play() performs; the cases around it are what pin that
// down. It stays for the boundary itself.
bool test_the_first_volume_past_the_limit_is_clamped() {
  IT("play() clamps the first volume past the limit down to the limit");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(1U, 31U, 0U, 0U, 0U);
  const uint32_t now = walkToPlaying(task);
  IS_EQUAL(packetCmd(0U), CMD_VOLUME);
  IS_EQUAL(packetLsb(0U), 30U);
  finishTrack(task, now);
  END_IT
}

bool test_an_in_range_volume_reaches_the_module_unchanged() {
  IT("play() passes an in-range volume through instead of clearing its low bit");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(1U, 1U, 0U, 0U, 0U);                  // the quietest audible level, not silence
  const uint32_t now = walkToPlaying(task);
  IS_EQUAL(packetCmd(0U), CMD_VOLUME);
  IS_EQUAL(packetLsb(0U), 1U);
  finishTrack(task, now);
  END_IT
}

bool test_an_out_of_range_volume_is_clamped_to_the_limit() {
  IT("play() clamps a volume above the limit down to it, rather than wrapping it");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(1U, 32U, 0U, 0U, 0U);                 // one past the limit
  const uint32_t now = walkToPlaying(task);
  IS_EQUAL(packetCmd(0U), CMD_VOLUME);
  IS_EQUAL(packetLsb(0U), 30U);
  finishTrack(task, now);
  END_IT
}

bool test_an_in_range_track_reaches_the_module_unchanged() {
  IT("play() passes an in-range track number through untouched");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(16U, 10U, 0U, 0U, 0U);                // first track number a 9999 mask would zero
  const uint32_t now = walkToPlaying(task);
  IS_EQUAL(packetCmd(1U), CMD_PLAY);
  IS_EQUAL(packetMsb(1U), 0U);
  IS_EQUAL(packetLsb(1U), 16U);
  finishTrack(task, now);
  END_IT
}

bool test_every_packet_carries_its_own_checksum() {
  IT("every packet sent carries the checksum of its own fields");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(7U, 20U, 1U, 2U, 3U);
  (void)walkToPlaying(task);

  IS_TRUE(packetCount() > 1U);
  bool allMatch = true;
  for(size_t index = 0U; index < packetCount(); ++index) {
    if(packetChecksum(index) != expectedChecksum(index)) { allMatch = false; }
  }
  IS_TRUE(allMatch);
  END_IT
}

bool test_a_lost_play_command_is_sent_again() {
  IT("a play command the module never acts on is sent again rather than waited out");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(7U, 20U, 0U, 0U, 0U);
  uint32_t now = walkToPlay(task);                  // BUSY stays high: nothing started
  IS_EQUAL(packetCount(), 2U);
  step(task, now, 501U);                            // start window elapses -> back to PLAY
  step(task, now, 0U);                              // PLAY sends the command again
  IS_EQUAL(packetCount(), 3U);
  IS_EQUAL(packetCmd(2U), CMD_PLAY);
  IS_EQUAL(packetLsb(2U), 7U);                      // the same track, not the next one
  IS_EQUAL(getDigitalWriteValue(EN_PIN), HIGH);     // still powered, no restart yet
  END_IT
}

bool test_a_deaf_module_is_power_cycled() {
  IT("a module that ignores every re-send is powered down and brought back up");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(7U, 20U, 0U, 0U, 0U);
  uint32_t now = walkToPlay(task);
  for(int32_t attempt = 0; attempt < 2; ++attempt) {  // both re-sends go unanswered
    step(task, now, 501U);
    step(task, now, 0U);
  }
  IS_EQUAL(packetCount(), 4U);
  step(task, now, 501U);                            // retries spent -> power cycle
  IS_EQUAL(getDigitalWriteValue(EN_PIN), LOW);
  step(task, now, 1001U);                           // off time elapses -> TURN_ON
  step(task, now, 0U);
  IS_EQUAL(getDigitalWriteValue(EN_PIN), HIGH);     // module brought back for another try
  END_IT
}

bool test_a_module_that_never_answers_gives_the_track_up() {
  IT("a module still deaf after the power cycle is left off instead of hanging on the track");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(7U, 20U, 0U, 0U, 0U);
  uint32_t now = 0U;
  setFakeMillis(now);
  setBusy(false);
  for(int32_t i = 0; i < 40; ++i) { step(task, now, 1001U); }   // every wait state elapses, nothing plays

  // Three attempts on each side of the one power cycle: waiting the track out instead would
  // have sent the command once.
  size_t playCount = 0U;
  for(size_t i = 0U; i < packetCount(); ++i) {
    if(packetCmd(i) == CMD_PLAY) { ++playCount; }
  }
  IS_EQUAL(playCount, 6U);
  IS_EQUAL(getDigitalWriteValue(EN_PIN), LOW);              // powered off, not stuck
  const size_t settled = packetCount();
  for(int32_t i = 0; i < 10; ++i) { step(task, now, 1001U); }
  IS_EQUAL(packetCount(), settled);                         // and it stopped trying
  END_IT
}

bool test_a_queued_track_plays_its_own_number() {
  IT("the second track in the queue is played by its own number, not the first one's");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.play(4U, 10U, 0U, 0U, 0U);
  player.play(9U, 10U, 0U, 0U, 0U);
  uint32_t now = walkToPlaying(task);
  IS_EQUAL(packetLsb(1U), 4U);                      // first track
  setBusy(false);
  triggerInterrupt(BUSY_PIN);
  step(task, now, 0U);                              // WAIT_FOR_PLAY -> CHECK_QUEUE
  step(task, now, 0U);                              // CHECK_QUEUE (not empty) -> PLAYING_DELAY
  step(task, now, 401U);                            // delay elapsed -> SET_VOLUME
  step(task, now, 0U);                              // volume for the second track
  step(task, now, 121U);                            // WAIT_FOR_CMD -> PLAY
  step(task, now, 0U);                              // play packet for the second track
  IS_EQUAL(packetCount(), 4U);
  IS_EQUAL(packetCmd(3U), CMD_PLAY);
  IS_EQUAL(packetLsb(3U), 9U);
  END_IT
}

bool test_a_color_ends_with_the_track_it_came_with() {
  IT("a sound-only track after a colored one plays with the color the LEDs had before");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  rgbLed.setColor(9U, 8U, 7U, true);
  player.play(4U, 10U, 200U, 0U, 0U);
  player.play(9U, 10U, 0U, 0U, 0U);
  uint32_t now = walkToPlaying(task);
  IS_EQUAL(LedStrip::lastColor.R, 200U);
  setBusy(false);
  triggerInterrupt(BUSY_PIN);
  step(task, now, 0U);                              // WAIT_FOR_PLAY -> CHECK_QUEUE
  step(task, now, 0U);                              // CHECK_QUEUE (not empty) -> PLAYING_DELAY
  step(task, now, 401U);                            // delay elapsed -> SET_VOLUME
  step(task, now, 0U);                              // volume for the second track
  IS_EQUAL(LedStrip::lastColor.R, 9U);
  IS_EQUAL(LedStrip::lastColor.G, 8U);
  IS_EQUAL(LedStrip::lastColor.B, 7U);
  END_IT
}

bool test_an_abandoned_track_is_reported_once() {
  IT("a track the module never plays is reported once, by its number");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.addPlayFailedCallback(recordPlayFailure);
  player.play(7U, 20U, 0U, 0U, 0U);
  uint32_t now = 0U;
  setFakeMillis(now);
  setBusy(false);
  for(int32_t i = 0; i < 40; ++i) { step(task, now, 1001U); }
  IS_EQUAL(reportCount, 1U);                        // once the whole ladder is spent, not per attempt
  IS_EQUAL(reportedTrack, 7U);
  for(int32_t i = 0; i < 10; ++i) { step(task, now, 1001U); }
  IS_EQUAL(reportCount, 1U);                        // and not again afterwards
  END_IT
}

bool test_a_track_that_plays_is_not_reported() {
  IT("a track that plays normally is not reported as a failure");
  resetEnv();
  RgbLedWrapper rgbLed(19U, 7U);
  DFPlayer player(rgbLed, RX_PIN, TX_PIN, EN_PIN, BUSY_PIN);
  Task& task = player;
  player.addPlayFailedCallback(recordPlayFailure);
  player.play(7U, 20U, 0U, 0U, 0U);
  const uint32_t now = walkToPlaying(task);
  finishTrack(task, now);
  IS_EQUAL(reportCount, 0U);
  END_IT
}

int main() {
  SUITE("DFPlayer");
  test_arming_the_busy_interrupt_leaves_the_other_flags_alone();
  test_idle_without_queue_does_nothing();
  test_happy_path_plays_one_track();
  test_sound_only_leaves_leds_untouched();
  test_busy_timeout_sends_stop();
  test_queue_capacity_drops_sixth_track();
  test_the_first_volume_past_the_limit_is_clamped();
  test_an_in_range_volume_reaches_the_module_unchanged();
  test_an_out_of_range_volume_is_clamped_to_the_limit();
  test_an_in_range_track_reaches_the_module_unchanged();
  test_every_packet_carries_its_own_checksum();
  test_a_lost_play_command_is_sent_again();
  test_a_deaf_module_is_power_cycled();
  test_a_module_that_never_answers_gives_the_track_up();
  test_a_queued_track_plays_its_own_number();
  test_a_color_ends_with_the_track_it_came_with();
  test_an_abandoned_track_is_reported_once();
  test_a_track_that_plays_is_not_reported();
  FINISH
}
