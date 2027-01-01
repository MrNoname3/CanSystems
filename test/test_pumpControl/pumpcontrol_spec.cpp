#include "pumpControl.hpp"
#include "Arduino.h"
#include "Wire.h"
#include "BDDTest.h"

static constexpr uint8_t kPwmPin = 5U;
static constexpr uint8_t kIntPin = 3U;
static constexpr uint8_t kCurrentPin = 7U;

// PumpControl error codes (mirror of the private PumpControlError enum bit positions).
// clang-format off
static constexpr uint8_t kErrChSelect     = 1U << 0U;
static constexpr uint8_t kErrFlowStuck    = 1U << 1U;
static constexpr uint8_t kErrFlowOverrun  = 1U << 2U;
static constexpr uint8_t kErrPumpOverrun  = 1U << 3U;
static constexpr uint8_t kErrPumpOc       = 1U << 4U;
static constexpr uint8_t kErrPumpUc       = 1U << 5U;
static constexpr uint8_t kErrQueueFull    = 1U << 6U;
// clang-format on

// ---- reportError capture ----
static uint32_t g_lastErr;
static uint32_t g_errCount;
static void onError(uint8_t code) {
  g_lastErr = code;
  ++g_errCount;
}
static void resetErr() {
  g_lastErr = 0U;
  g_errCount = 0U;
}

// Brings a fresh PumpControl from CALIBRATION to IDLE. The convergence loop runs at millis()==0
// so handleCalibration() never fires (the 5 s window is not elapsed) and analogValue settles near
// 'adc'; the final run() at 6 s completes calibration and transitions to IDLE.
static void driveToIdle(PumpControl& pc, uint16_t adc) {
  setAnalogReadValue(adc);
  setFakeMillis(0U);
  (void)pc.init();
  for(uint8_t i = 0U; i < 120U; ++i) { (void)pc.run(); }
  setFakeMillis(6000U);
  (void)pc.run();
}

// Applies exactly one current-sense filter step from a zeroed analogValue, so the resulting
// analogValue is the deterministic floor(25*adc/255). Stays in CALIBRATION (millis()==0), so no
// other state-machine side effects run.
static void oneFilterStep(PumpControl& pc, uint16_t adc) {
  setAnalogReadValue(adc);
  setFakeMillis(0U);
  (void)pc.init();
  (void)pc.run();
}

// ---- calculateCurrent / getPositiveCurrent (ACS712-5A math) ----
// After oneFilterStep the analogValue is floor(25*adc/255):
//   sensorVoltageMV = analogValue * 5000 / 1024
//   currentMA       = (sensorVoltageMV - 2500) * 1000 / 185

bool test_current_positive() {
  IT("calculateCurrent converts a high reading to a positive mA value");
  resetErr();
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  oneFilterStep(pc, 6120U);              // analogValue = 600
  IS_EQUAL(pc.calculateCurrent(), 2318); // (2929 - 2500) * 1000 / 185
  IS_EQUAL(pc.getPositiveCurrent(), 2318U);
  clearFakeMillis();
  END_IT
}

bool test_current_zero_reading_is_negative() {
  IT("calculateCurrent is negative for a zero reading and getPositiveCurrent clamps it to 0");
  resetErr();
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  oneFilterStep(pc, 0U);                  // analogValue = 0
  IS_EQUAL(pc.calculateCurrent(), -13513);
  IS_EQUAL(pc.getPositiveCurrent(), 0U);  // negatives clamp to 0
  clearFakeMillis();
  END_IT
}

bool test_current_just_below_zero_clamps() {
  IT("getPositiveCurrent clamps a small negative current to 0");
  resetErr();
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  oneFilterStep(pc, 5222U);               // analogValue = 511 -> -27 mA
  IS_EQUAL(pc.calculateCurrent(), -27);
  IS_EQUAL(pc.getPositiveCurrent(), 0U);
  clearFakeMillis();
  END_IT
}

bool test_run_returns_true() {
  IT("run() returns true");
  resetErr();
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  setFakeMillis(0U);
  (void)pc.init();
  IS_TRUE(pc.run());
  clearFakeMillis();
  END_IT
}

// ---- safety checks in IDLE ----

bool test_idle_reports_pump_overrun_on_standby_current() {
  IT("an idle pump drawing current above the standby limit reports PUMP_OVERRUN");
  resetErr();
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 800U);                  // analogValue settles high -> current >> 100 mA standby limit
  resetErr();
  setFakeMillis(6000U);
  (void)pc.run();                         // IDLE, empty queue -> overrun detected
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrPumpOverrun));
  clearFakeMillis();
  END_IT
}

bool test_a_silent_current_sensor_reads_as_no_current() {
  IT("a current sensor that stops answering reads as no current, not as a large one");
  resetErr();
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  // Settles above the 511 zero point, so calibration comes out with a negative offset - which is
  // what a reading of 0 has to be added to below.
  driveToIdle(pc, 540U);
  resetErr();
  setAnalogReadValue(0U);                 // sensor output collapses: unpowered, or a broken wire
  setFakeMillis(6000U);
  bool everReadCurrent = false;
  for(uint8_t i = 0U; i < 20U; ++i) {
    (void)pc.run();                       // IDLE with an empty queue: the standby-current check
    if(pc.getPositiveCurrent() > 0U) { everReadCurrent = true; }
  }
  IS_FALSE(everReadCurrent);
  IS_EQUAL(g_errCount, 0U);               // no PUMP_OVERRUN: nothing is drawing anything
  clearFakeMillis();
  END_IT
}

// ---- queue overflow ----

bool test_queue_full_is_reported() {
  IT("queuing more irrigations than the buffer holds reports QUEUE_FULL");
  resetErr();
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();                       // channel select writes must succeed
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);                  // ~0 mA current -> no spurious overrun

  // Queue capacity is the channel count (4); the 5th enqueue overflows.
  for(uint8_t i = 0U; i < 5U; ++i) {
    pc.createIrrigation(0U, 1U, false, false, 100U, 0U);
  }
  resetErr();
  setFakeMillis(6000U);
  (void)pc.run();                         // IDLE dispatches queue; QUEUE_FULL error is flushed
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrQueueFull));
  clearFakeMillis();
  END_IT
}

// ---- irrigation state machine ----
// Boilerplate note: each test inits the PCF (so selectChannel writes succeed) and uses
// driveToIdle(pc, 512U) to reach IDLE with ~0 mA sensed current, then resets the error capture.

bool test_full_irrigation_cycle() {
  IT("an irrigation runs at its PWM then stops and powers the pump off after its duration");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 1U, false, false, 200U, 0U);  // channel 0, 1 min, PWM 200
  setFakeMillis(6000U);
  (void)pc.run();         // IDLE -> RUN
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  setFakeMillis(6000U + 60001U);
  (void)pc.run();         // RUN -> STOP (duration elapsed)
  (void)pc.run();                                        // STOP -> IDLE (queue empty -> pump off)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  IS_EQUAL(g_errCount, 0U);
  clearFakeMillis();
  END_IT
}

bool test_encoded_irrigation_selects_channel() {
  IT("createIrrigation(encoded) selects the requested PCF channel");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(2U, 200U, 0U);     // encoded info: channel 2 (bits 0-1)
  setFakeMillis(6000U);
  (void)pc.run();  // IDLE -> RUN: selectChannel(2)
  IS_EQUAL(pcf.getRegisterValue(), 0xF4U);  // high nibble kept, bit 2 set
  clearFakeMillis();
  END_IT
}

bool test_channel_select_failure_reports_error() {
  IT("a failing channel select (PCF not present) reports CH_SELECT");
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);     // NOT initialised -> write() fails
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 1U, false, false, 200U, 0U);
  setFakeMillis(6000U);
  (void)pc.run();   // IDLE: selectChannel fails -> CH_SELECT (reported same call)
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrChSelect));
  clearFakeMillis();
  END_IT
}

bool test_flow_stuck_reports_error() {
  IT("a flow-checked irrigation with no pulses reports FLOW_STUCK");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 10U, true, false, 200U, 0U);  // checkFlow = true, long duration
  setFakeMillis(6000U);
  (void)pc.run();         // IDLE -> RUN
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // RUN: error check -> no flow -> FLOW_STUCK, ERROR
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // ERROR -> IDLE
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // IDLE -> error flushed
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrFlowStuck));
  clearFakeMillis();
  END_IT
}

bool test_undercurrent_reports_error() {
  IT("a current-checked irrigation drawing too little current reports PUMP_UC");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);          // ~0 mA, below the 100 mA standby threshold
  resetErr();
  pc.createIrrigation(0U, 10U, false, true, 200U, 0U);  // checkCurrent = true
  setFakeMillis(6000U);
  (void)pc.run();         // RUN
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // RUN: current < standby -> PUMP_UC, ERROR
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // ERROR -> IDLE
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // IDLE -> error flushed
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrPumpUc));
  clearFakeMillis();
  END_IT
}

bool test_overcurrent_reports_error() {
  IT("a current-checked irrigation drawing too much current reports PUMP_OC");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 10U, false, true, 200U, 0U);  // checkCurrent = true
  setAnalogReadValue(1023U);                             // drive sensed current well over 1000 mA
  setFakeMillis(6000U);
  (void)pc.run();         // RUN (filter raises analogValue)
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // RUN: current > max -> PUMP_OC, ERROR
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // ERROR -> IDLE
  setFakeMillis(6000U + 1001U);
  (void)pc.run();         // IDLE -> error flushed
  IS_TRUE((g_lastErr & static_cast<uint32_t>(kErrPumpOc)) != 0U);
  clearFakeMillis();
  END_IT
}

bool test_skip_actual_irrigation_stops_run() {
  IT("skipActualIrrigation() ends the running irrigation early");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 10U, false, false, 200U, 0U);
  setFakeMillis(6000U);
  (void)pc.run();    // RUN
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  pc.skipActualIrrigation();               // backdates the timer; fires once time advances
  setFakeMillis(6001U);
  (void)pc.run();    // RUN -> STOP
  (void)pc.run();                          // STOP -> IDLE (pump off)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  clearFakeMillis();
  END_IT
}

bool test_skip_all_irrigations_clears_queue() {
  IT("skipAllIrrigations() aborts the run and powers the pump off");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 10U, false, false, 200U, 0U);
  setFakeMillis(6000U);
  (void)pc.run();    // RUN
  pc.skipAllIrrigations();                 // clears queue, forces ERROR
  setFakeMillis(6000U);
  (void)pc.run();    // ERROR -> IDLE (pump off)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  IS_EQUAL(g_errCount, 0U);                // abort is not an error report
  clearFakeMillis();
  END_IT
}

bool test_skip_all_irrigations_defers_an_overdue_safety_irrigation() {
  IT("skipAllIrrigations() restarts the safety clocks instead of firing an overdue one at once");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);                                       // millis() == 6000
  resetErr();
  pc.addSafetyIrrigation(1U, 0U, 1U, false, false, 200U, 0U);  // every 1 min, channel 0
  // A manual irrigation on another channel keeps the queue busy: handleIdle() only looks at the
  // safety list while the queue is empty, so channel 0's timer keeps ageing untouched.
  pc.createIrrigation(1U, 10U, false, false, 120U, 0U);
  setFakeMillis(6000U + 60001U);
  (void)pc.run();                                              // IDLE -> RUN (the manual one)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 120U);
  // The operator stops everything while channel 0's safety window is elapsed but never started.
  pc.skipAllIrrigations();
  (void)pc.run();                                              // ERROR -> IDLE, pump off
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  (void)pc.run();                                              // IDLE: must not re-enqueue
  (void)pc.run();                                              // IDLE: nothing left to start
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  IS_EQUAL(g_errCount, 0U);
  clearFakeMillis();
  END_IT
}

bool test_limit_switch_stops_run() {
  IT("a triggered limit switch stops the irrigation");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.addLimitSwitch(0U, []() -> bool { return true; });  // always "reached"
  pc.createIrrigation(0U, 10U, false, false, 200U, 0U);
  setFakeMillis(6000U);
  (void)pc.run();    // IDLE -> RUN
  setFakeMillis(6000U);
  (void)pc.run();    // RUN: limit reached -> STOP
  (void)pc.run();                          // STOP -> IDLE (pump off)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  IS_EQUAL(g_errCount, 0U);
  clearFakeMillis();
  END_IT
}

bool test_repeat_irrigation_runs_again() {
  IT("an irrigation with repeatNum re-runs after its first cycle");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 1U, false, false, 200U, 1U);  // repeat once
  setFakeMillis(6000U);
  (void)pc.run();        // RUN
  setFakeMillis(66001U);
  (void)pc.run();        // RUN -> STOP (1 min)
  setFakeMillis(66001U);
  (void)pc.run();        // STOP: repeat -> re-queue (same channel, still on)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  setFakeMillis(66001U);
  (void)pc.run();        // IDLE -> RUN (repeat starts)
  setFakeMillis(66001U + 60001U);
  (void)pc.run();        // RUN -> STOP (2nd min)
  (void)pc.run();                                        // STOP -> IDLE (repeat exhausted -> off)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);
  clearFakeMillis();
  END_IT
}

bool test_a_repeat_outranks_a_safety_irrigation_for_the_last_slot() {
  IT("a repeat keeps the slot its own cycle freed, even with a safety irrigation due");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);                                 // millis() == 6000
  resetErr();
  pc.addSafetyIrrigation(1U, 0U, 1U, false, false, 100U, 0U);  // channel 0, due a minute from now
  // A full queue, so the pop in handleStop leaves room for exactly one of the two.
  pc.createIrrigation(0U, 1U, false, false, 200U, 1U);   // repeats once
  pc.createIrrigation(1U, 1U, false, false, 210U, 0U);
  pc.createIrrigation(2U, 1U, false, false, 220U, 0U);
  pc.createIrrigation(3U, 1U, false, false, 230U, 0U);

  // Walks one irrigation from IDLE through its minute and off the queue again.
  uint32_t now = 6000U;
  for(uint8_t cycle = 0U; cycle < 4U; ++cycle) {
    setFakeMillis(now);
    (void)pc.run();                                      // IDLE -> RUN
    now += 60001U;
    setFakeMillis(now);
    (void)pc.run();                                      // RUN -> STOP
    (void)pc.run();                                      // STOP -> IDLE
  }
  setFakeMillis(now);
  (void)pc.run();                                        // IDLE -> RUN on whatever kept the slot
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);         // the repeat, not the safety's 100
  clearFakeMillis();
  END_IT
}

bool test_safety_irrigation_triggers() {
  IT("a safety irrigation starts automatically once its time has elapsed");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);                                 // millis() == 6000
  resetErr();
  pc.addSafetyIrrigation(1U, 0U, 1U, false, false, 200U, 0U);  // every 1 min, channel 0
  setFakeMillis(6000U + 60001U);
  (void)pc.run();         // IDLE: safety window elapsed -> enqueues
  (void)pc.run();                                        // IDLE -> RUN (safety irrigation starts)
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  clearFakeMillis();
  END_IT
}

// Counts how often the pump is started at a given PWM while the clock runs in quarter-minute steps.
static uint8_t countStarts(PumpControl& pc, uint32_t& now, uint32_t minutes, int32_t pwm) {
  uint8_t starts = 0U;
  for(uint32_t step = 0U; step < minutes * 4U; ++step) {
    now += 15000U;
    setFakeMillis(now);
    for(uint8_t pass = 0U; pass < 4U; ++pass) {
      digitalWrite(kPwmPin, 0);                            // Only a start writes the PWM value again.
      (void)pc.run();
      if(getDigitalWriteValue(kPwmPin) == pwm) { ++starts; }
    }
  }
  return starts;
}

bool test_an_overdue_safety_irrigation_is_queued_once() {
  IT("a safety irrigation that waits behind a repeating one runs once, not once per repeat");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.addSafetyIrrigation(5U, 1U, 1U, false, false, 100U, 0U);  // channel 1, due in 5 minutes
  pc.createIrrigation(0U, 6U, false, false, 200U, 1U);         // channel 0, still running by then, repeats once
  pc.createIrrigation(2U, 1U, false, false, 210U, 1U);         // keeps the overdue one waiting over a second stop
  uint32_t now = 6000U;
  IS_EQUAL(countStarts(pc, now, 17U, 100), 1U);
  clearFakeMillis();
  END_IT
}

bool test_an_idle_pulse_is_reported_once() {
  IT("a flow pulse while idle is reported once, and loses no irrigation that arrives right after");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  triggerInterrupt(kIntPin);
  setFakeMillis(8000U);
  (void)pc.run();
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrFlowOverrun));
  pc.createIrrigation(0U, 1U, false, false, 200U, 0U);
  (void)pc.run();
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  pc.skipAllIrrigations();
  for(uint32_t now = 8000U; now < 18000U; now += 100U) {
    setFakeMillis(now);
    (void)pc.run();
  }
  IS_EQUAL(g_errCount, 1U);
  clearFakeMillis();
  END_IT
}

bool test_a_lasting_idle_error_is_reported_at_a_bounded_rate() {
  IT("a standby current that stays is reported once a second, not on every pass");
  Wire.reset();
  PCF8574 pcf(5000U, 0x27U);
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 800U);
  resetErr();
  for(uint32_t now = 6000U; now < 16000U; now += 10U) {
    setFakeMillis(now);
    (void)pc.run();
  }
  IS_TRUE(g_errCount >= 5U);
  IS_TRUE(g_errCount <= 11U);
  clearFakeMillis();
  END_IT
}

bool test_a_wrapping_flow_counter_is_flow() {
  IT("a flow counter that passes 65535 between two checks does not read as a stuck meter");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 7U, true, false, 200U, 0U);
  (void)pc.run();                                        // RUN
  for(uint32_t i = 0U; i < 65530U; ++i) { triggerInterrupt(kIntPin); }
  setFakeMillis(7100U);
  (void)pc.run();
  for(uint32_t i = 0U; i < 10U; ++i) { triggerInterrupt(kIntPin); }
  setFakeMillis(8200U);
  (void)pc.run();
  (void)pc.run();
  (void)pc.run();
  IS_EQUAL(g_errCount, 0U);
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  clearFakeMillis();
  END_IT
}

bool test_a_normal_current_is_no_error() {
  IT("a current-checked irrigation drawing a normal current runs its time without an error");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 1U, false, true, 200U, 0U);
  setFakeMillis(6000U);
  (void)pc.run();         // RUN
  setAnalogReadValue(532U);                              // a few hundred mA over the idle reading
  for(uint8_t i = 0U; i < 120U; i++) { (void)pc.run(); }
  for(uint8_t i = 1U; i < 50U; i++) {
    setFakeMillis(6000U + (i * 1001U));
    (void)pc.run();
  }
  IS_TRUE(pc.getPositiveCurrent() > 100U);
  IS_TRUE(pc.getPositiveCurrent() < 1000U);
  IS_EQUAL(g_errCount, 0U);
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 200U);
  clearFakeMillis();
  END_IT
}

bool test_the_pump_stops_between_two_channels() {
  IT("the pump stops before another channel is opened, and runs on for the same one");
  for(uint8_t next = 0U; next < 2U; next++) {
    Wire.reset();
    Wire.setEndTransmissionResult(0U);
    PCF8574 pcf(5000U, 0x27U);
    (void)pcf.init();
    RgbLedWrapper led(1U, 6U);
    PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
    driveToIdle(pc, 512U);
    pc.createIrrigation(0U, 1U, false, false, 200U, 0U);
    pc.createIrrigation(next, 1U, false, false, 200U, 0U);
    setFakeMillis(6000U);
    (void)pc.run();         // RUN
    setFakeMillis(6000U + 60001U);
    (void)pc.run();         // STOP
    (void)pc.run();         // IDLE, with the next one waiting
    IS_EQUAL(getDigitalWriteValue(kPwmPin), (next == 0U) ? 200U : 0U);
    clearFakeMillis();
  }
  END_IT
}

bool test_a_small_offset_is_calibrated_away_and_a_large_one_is_not() {
  IT("a small idle offset of the current sensor is taken out, a large one stays a finding");
  static constexpr uint16_t readings[] = { 525U, 505U, 560U };
  static constexpr bool isSmall[] = { true, true, false };
  for(uint8_t i = 0U; i < 3U; i++) {
    resetErr();
    Wire.reset();
    PCF8574 pcf(5000U, 0x27U);
    RgbLedWrapper led(1U, 6U);
    PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
    driveToIdle(pc, readings[i]);
    resetErr();
    for(uint8_t k = 0U; k < 120U; k++) { (void)pc.run(); }    // the filter settles on the corrected reading
    setFakeMillis(9000U);
    resetErr();
    (void)pc.run();
    IS_EQUAL(pc.getPositiveCurrent() < 100U, isSmall[i]);
    IS_EQUAL(g_errCount, isSmall[i] ? 0U : 1U);
    clearFakeMillis();
  }
  END_IT
}

bool test_an_irrigation_after_a_stop_in_the_same_pass_runs() {
  IT("an irrigation asked for right after skipAllIrrigations() is not dropped with the old ones");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 1U, false, false, 200U, 0U);
  (void)pc.run();                                        // IDLE -> RUN
  pc.skipAllIrrigations();
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 0U);           // off at once
  pc.createIrrigation(1U, 1U, false, false, 150U, 0U);
  (void)pc.run();
  (void)pc.run();
  IS_EQUAL(getDigitalWriteValue(kPwmPin), 150U);
  clearFakeMillis();
  END_IT
}

bool test_what_flowed_before_a_stop_is_no_finding() {
  IT("the flow counted while the pump ran is not reported as flow past a stopped pump");
  Wire.reset();
  Wire.setEndTransmissionResult(0U);
  PCF8574 pcf(5000U, 0x27U);
  (void)pcf.init();
  RgbLedWrapper led(1U, 6U);
  PumpControl pc(pcf, led, kPwmPin, kIntPin, kCurrentPin, onError);
  driveToIdle(pc, 512U);
  resetErr();
  pc.createIrrigation(0U, 1U, true, false, 200U, 0U);
  (void)pc.run();                                        // IDLE -> RUN
  triggerInterrupt(kIntPin);
  pc.skipAllIrrigations();
  setFakeMillis(7002U);
  (void)pc.run();
  (void)pc.run();
  IS_EQUAL(g_errCount, 0U);
  triggerInterrupt(kIntPin);                             // now nothing is to flow
  setFakeMillis(8100U);
  (void)pc.run();
  IS_EQUAL(g_lastErr, static_cast<uint32_t>(kErrFlowOverrun));
  clearFakeMillis();
  END_IT
}

int main() {
  SUITE("PumpControl");
  test_current_positive();
  test_current_zero_reading_is_negative();
  test_current_just_below_zero_clamps();
  test_run_returns_true();
  test_idle_reports_pump_overrun_on_standby_current();
  test_a_silent_current_sensor_reads_as_no_current();
  test_queue_full_is_reported();
  test_full_irrigation_cycle();
  test_encoded_irrigation_selects_channel();
  test_channel_select_failure_reports_error();
  test_flow_stuck_reports_error();
  test_undercurrent_reports_error();
  test_overcurrent_reports_error();
  test_skip_actual_irrigation_stops_run();
  test_skip_all_irrigations_clears_queue();
  test_skip_all_irrigations_defers_an_overdue_safety_irrigation();
  test_an_irrigation_after_a_stop_in_the_same_pass_runs();
  test_what_flowed_before_a_stop_is_no_finding();
  test_limit_switch_stops_run();
  test_repeat_irrigation_runs_again();
  test_a_repeat_outranks_a_safety_irrigation_for_the_last_slot();
  test_safety_irrigation_triggers();
  test_an_overdue_safety_irrigation_is_queued_once();
  test_an_idle_pulse_is_reported_once();
  test_a_lasting_idle_error_is_reported_at_a_bounded_rate();
  test_a_wrapping_flow_counter_is_flow();
  test_a_normal_current_is_no_error();
  test_the_pump_stops_between_two_channels();
  test_a_small_offset_is_calibrated_away_and_a_large_one_is_not();
  FINISH
}
