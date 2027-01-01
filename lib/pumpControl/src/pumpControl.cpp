#include "pumpControl.hpp"
#include <Arduino.h>
#ifdef ARDUINO_ARCH_AVR
#include <util/atomic.h>                                            /// ATOMIC_BLOCK for ISR-shared variable access.
#endif

volatile uint16_t PumpControl::flowCounter = 0U;

uint16_t PumpControl::readFlowCounter() {
#ifdef ARDUINO_ARCH_AVR
  // 16-bit access is two 8-bit operations on AVR; guard against tearing by the flow ISR.
  uint16_t value = 0U;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { value = flowCounter; }
  return value;
#else
  return flowCounter;
#endif
}

void PumpControl::clearFlowCounter() {
#ifdef ARDUINO_ARCH_AVR
  // 16-bit store is two 8-bit operations on AVR; guard against a flow ISR between the two bytes.
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { flowCounter = 0U; }
#else
  flowCounter = 0U;
#endif
}

PumpControl::PumpControl(PCF8574& pcf8574, RgbLedWrapper& rgbLed, uint8_t pwmPin, uint8_t intPin, uint8_t currentSensePin, void (*reportError)(uint8_t errCode)) :
  pcf(pcf8574),
  rgbLed(rgbLed),
  pwmPin(pwmPin),
  intPin(intPin),
  currentSensePin(currentSensePin),

  reportError(reportError) {
  pinMode(pwmPin, OUTPUT);
  pinMode(intPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(intPin), irqHandler, FALLING);
}

bool PumpControl::init() {
  eventTimer = millis();
  return true;
}

bool PumpControl::run() {
  const uint32_t actualTime = millis();
  // The offset is signed, so a reading below it makes the sum negative. Without the floor
  // below, the cast would turn that into a value near 65535, which the filter converges up to
  // and holds: a sensor reading nothing would report a large current for ever.
  const int16_t offsetReading = static_cast<int16_t>(analogRead(currentSensePin) + calibrationValue);
  const uint16_t correctedReading = (offsetReading < 0) ? 0U : static_cast<uint16_t>(offsetReading);
  analogValue = Analog::complementaryFilter10(correctedReading, analogValue);
  switch(irrigationState) {
    case IrrigationState::IDLE: handleIdle(actualTime); break;
    case IrrigationState::RUN: handleRun(actualTime); break;
    case IrrigationState::STOP: handleStop(); break;
    case IrrigationState::ERROR: handleError(); break;
    case IrrigationState::CALIBRATION: handleCalibration(actualTime); break;
  }
  return true;
}

void PumpControl::handleIdle(uint32_t actualTime) {
  if(!irrigationQueue.isEmpty()) {
    const bool chSelectionSuccess = selectChannel(irrigationQueue.peek().channel);
    if(chSelectionSuccess) {
      analogWrite(pwmPin, irrigationQueue.peek().pwmValue);
      eventTimer = actualTime;
      errorCheckTimer = actualTime;
      clearFlowCounter();
      prevFlowCounter = 0U;
      resetSafetyIrrigationTimer(irrigationQueue.peek().channel);
      rgbLed.setColor(irrStartColors[0], irrStartColors[1], irrStartColors[2], false);
      irrigationState = IrrigationState::RUN;
    } else {
      pumpControlErrState.setError(PumpControlError::CH_SELECT);
      irrigationState = IrrigationState::ERROR;
    }
  } else if(Time::hasElapsed(actualTime, errorCheckTimer, errorCheckTime)) {
    // Once per interval: each finding is a CAN frame, and one per pass would fill the bus.
    errorCheckTimer = actualTime;
    checkSafetyIrrigations();
    if(readFlowCounter() > 0U) {
      clearFlowCounter();                     // Reported once; only new pulses are a new finding.
      pumpControlErrState.setError(PumpControlError::FLOW_OVERRUN);
      stopPump();
    }
    if(getPositiveCurrent() > maxAllowedStandbyCurrent) {
      pumpControlErrState.setError(PumpControlError::PUMP_OVERRUN);
      stopPump();
    }
  } else {
    // Nothing is queued, and the next look at the idle pump is not due yet.
  }
  if((pumpControlErrState.getRawErrorState() > 0U) && (reportError != nullptr)) {
    reportError(pumpControlErrState.getRawErrorState());
    pumpControlErrState.clearAllErrors();
  }
}

void PumpControl::handleRun(uint32_t actualTime) {
  const uint8_t actualCh = irrigationQueue.peek().channel;
  const bool limitSwitchReached = (limitSwitches[actualCh] != nullptr) ? limitSwitches[actualCh]() : false;
  if(Time::hasElapsed(actualTime, eventTimer, Time::minToMs(irrigationQueue.peek().duration)) || limitSwitchReached) {
    clearFlowCounter();
    prevFlowCounter = 0U;
    irrigationState = IrrigationState::STOP;
  } else {
    if(Time::hasElapsed(actualTime, errorCheckTimer, errorCheckTime)) {
      errorCheckTimer = actualTime;
      if(static_cast<bool>(irrigationQueue.peek().checkFlow)) {
        const uint16_t actualFlowCounter = readFlowCounter();
        const bool flowCheckSuccess = actualFlowCounter != prevFlowCounter;   // Not '>': the counter wraps.
        if(flowCheckSuccess) {
          prevFlowCounter = actualFlowCounter;
        } else {
          pumpControlErrState.setError(PumpControlError::FLOW_STUCK);
          irrigationState = IrrigationState::ERROR;
        }
      }
      if(static_cast<bool>(irrigationQueue.peek().checkCurrent)) {
        const uint16_t actualCurrent = getPositiveCurrent();
        if(actualCurrent < maxAllowedStandbyCurrent) {
          pumpControlErrState.setError(PumpControlError::PUMP_UC);
          irrigationState = IrrigationState::ERROR;
        }
        if(actualCurrent > maxAllowedCurrent) {
          pumpControlErrState.setError(PumpControlError::PUMP_OC);
          irrigationState = IrrigationState::ERROR;
        }
      }
    }
  }
}

void PumpControl::handleStop() {
  IrrigationQueueElement actualElement = irrigationQueue.pop();
  if(actualElement.repeatNum > 0U) {
    actualElement.repeatNum--;
    // The repeat takes the slot the pop above just freed, before anything else is offered one:
    // a safety irrigation that loses its place here is still overdue and comes back on the next
    // idle pass, while a repeat that loses its place is gone.
    createIrrigation(actualElement);
    checkSafetyIrrigations();
  }
  if(irrigationQueue.isEmpty() || (actualElement.channel != irrigationQueue.peek().channel)) { stopPump(); }
  irrigationState = IrrigationState::IDLE;
}

void PumpControl::stopPump() {
  digitalWrite(pwmPin, LOW);
  rgbLed.clear();
  // What flowed so far did so while the pump ran; the idle check counts from here.
  clearFlowCounter();
  errorCheckTimer = millis();
}

void PumpControl::handleError() {
  stopPump();
  if(!irrigationQueue.isEmpty()) {
    (void)irrigationQueue.pop();
  }
  irrigationState = IrrigationState::IDLE;
}

void PumpControl::handleCalibration(uint32_t actualTime) {
  if(Time::hasElapsed(actualTime, eventTimer, Time::secToMs(5U))) {
    const int16_t calValue = static_cast<int16_t>(511 - static_cast<int16_t>(analogValue));
    if(static_cast<uint16_t>(abs(calValue)) < 20U) {
      calibrationValue = calValue;
    }
    irrigationState = IrrigationState::IDLE;
  }
}

void PumpControl::createIrrigation(uint8_t irrigationInfo, uint8_t pwmValue, uint8_t repeatNum) {
  if(!irrigationQueue.isFull()) {
    irrigationQueue.put(IrrigationQueueElement(irrigationInfo, pwmValue, repeatNum));
  } else {
    pumpControlErrState.setError(PumpControlError::QUEUE_FULL);
  }
}

void PumpControl::createIrrigation(uint8_t channel, uint8_t duration, bool checkFlow, bool checkCurrent, uint8_t pwmValue, uint8_t repeatNum) {
  if(!irrigationQueue.isFull()) {
    irrigationQueue.put(IrrigationQueueElement(channel, duration, checkFlow, checkCurrent, pwmValue, repeatNum));
  } else {
    pumpControlErrState.setError(PumpControlError::QUEUE_FULL);
  }
}

void PumpControl::createIrrigation(IrrigationQueueElement irrigationElement) {
  if(!irrigationQueue.isFull()) {
    irrigationQueue.put(irrigationElement);
  } else {
    pumpControlErrState.setError(PumpControlError::QUEUE_FULL);
  }
}

int16_t PumpControl::calculateCurrent() const {
  static constexpr uint16_t voltageReference = 5000U;     // 5V reference in millivolts.
  static constexpr uint16_t adcResolution = 1024U;        // 10-bit ADC resolution.
  static constexpr int16_t zeroCurrentOffset = 2500;      // 2.5V offset at 0A.
  static constexpr uint16_t sensorSensitivity = 185U;     // 185mV / 1A for ACS712-5A.

  // Calculate the sensor output voltage in millivolts from the analog value.
  const int32_t sensorVoltageMV = (static_cast<int32_t>(analogValue) * voltageReference) / adcResolution;
  // Calculate the current in milliamps (mA). (sensorVoltageMV - zeroCurrentOffset) gives the voltage deviation from 0A.
  const int32_t currentMA = ((sensorVoltageMV - zeroCurrentOffset) * 1000) / sensorSensitivity;
  return static_cast<int16_t>(currentMA);
}

uint16_t PumpControl::getPositiveCurrent() const {
  const int16_t current = calculateCurrent();
  return static_cast<uint16_t>(current < 0 ? 0 : current);
}

void PumpControl::irqHandler() {
  flowCounter++;
}

bool PumpControl::selectChannel(uint8_t channel) const {
  const uint8_t actualRegValue = pcf.getRegisterValue();
  uint8_t newRegValue = actualRegValue & 0xF0;            // Keep high 4 bits, clear low 4 bits.
  newRegValue |= (1U << channel);                         // Apply the new channel selection.
  return pcf.write(newRegValue);
}

void PumpControl::addLimitSwitch(uint8_t channel, bool (*limitSwitch)()) {
  channel &= channelSafetyMask;
  limitSwitches[channel] = limitSwitch;
}

void PumpControl::skipActualIrrigation() {
  if(irrigationState == IrrigationState::RUN) {
    eventTimer = millis() - Time::minToMs(irrigationQueue.peek().duration);
  }
}

void PumpControl::skipAllIrrigations() {
  irrigationQueue.clear();
  // Restart every safety clock from now. A safety element only has its timer reset when its
  // irrigation actually starts, so one that fell due while the queue was busy is still overdue
  // here — and handleIdle() re-queues overdue elements as soon as the queue empties. Without
  // this, stopping everything would start a pump again two passes later.
  const uint32_t actualTime = millis();
  for(SafetyIrrigationElement& element : safetyIrrigation) {
    element.timer = actualTime;
  }
  stopPump();
  // Not by way of ERROR, which drops the head of the queue: by the time it is handled, that may be
  // an irrigation asked for after this.
  if(irrigationState != IrrigationState::CALIBRATION) { irrigationState = IrrigationState::IDLE; }
}

bool PumpControl::isChannelQueued(uint8_t channel) const {
  for(uint16_t i = 0U; i < irrigationQueue.getSize(); i++) {
    if(irrigationQueue.peek(i).channel == channel) { return true; }
  }
  return false;
}

void PumpControl::checkSafetyIrrigations() {
  for(const SafetyIrrigationElement& element : safetyIrrigation) {
    // The clock restarts only when the channel's irrigation starts, so one that waits in the queue
    // is still overdue here.
    if((element.time > 0U) && (millis() - element.timer > Time::minToMs(element.time)) && !isChannelQueued(element.irrigation.channel)) {
      createIrrigation(element.irrigation);
    }
  }
}

void PumpControl::addSafetyIrrigation(uint16_t time, uint8_t channel, uint8_t duration, bool checkFlow, bool checkCurrent, uint8_t pwmValue, uint8_t repeatNum) {
  channel &= channelSafetyMask;
  safetyIrrigation[channel] = SafetyIrrigationElement(
      time,
      millis(),
      IrrigationQueueElement(channel, duration, checkFlow, checkCurrent, pwmValue, repeatNum));
}

void PumpControl::resetSafetyIrrigationTimer(uint8_t channel) {
  safetyIrrigation[channel].timer = millis();
}
