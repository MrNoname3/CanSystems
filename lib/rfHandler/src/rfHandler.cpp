#include "rfHandler.hpp"
#include <ArduinoJson.h>                                            /// Handle JSON files.
#include "common.hpp"                                               /// Common definitions and functions.

bool RfHandler::publishDiscovery() {
  using HA = Connectivity::HADiscovery;
  const HA::EntityConfig config = HA::EntityConfig::sensor(
      PSTR("RF Received"), PSTR("{{ value_json.RfReceived.Data }}"),
      nullptr, HA::StateClass::none, HA::DeviceClass::none,
      PSTR("mdi:remote"), PSTR("{{ value_json.RfReceived | tojson }}"));
  return doPublishEntityDiscovery(config);
}

RfHandler::RfHandler(Connectivity& connectivity, const char* subtopic, uint8_t rfRxPin, uint8_t rfTxPin) :
  MqttBase(connectivity, subtopic),
  rfRxPin(rfRxPin),
  rfTxPin(rfTxPin) {
  pinMode(this->rfRxPin, INPUT_PULLUP);
  rfTransceiver.enableReceive(digitalPinToInterrupt(this->rfRxPin));
  rfTransceiver.enableTransmit(this->rfTxPin);
}

bool RfHandler::run() {
  const uint32_t actualTime = millis();
  bool reported = true;
  if(rfTransceiver.available()) {
    RfData actualRfData(rfTransceiver.getReceivedValue(), rfTransceiver.getReceivedBitlength(),
                        rfTransceiver.getReceivedProtocol(), rfTransceiver.getReceivedDelay());
    rfTransceiver.resetAvailable();

    // Filter repeated data, and what comes faster than it may be reported. A remote repeats its code
    // for as long as its button is held, and another one's or a misread frame may come in between.
    Heard* const repeated = findRecent(actualRfData, actualTime);
    if(repeated != nullptr) {
      repeated->time = actualTime;
    } else if(takeReport(actualTime)) {
      char dataOut[dataOutBufSize] = { '\0' };
      const int32_t dataOutSize = snprintf_P(dataOut, sizeof(dataOut), rfMessageFrame, actualRfData.data, actualRfData.bitLength, actualRfData.protocol, actualRfData.pulseLength);
      const bool dataOutValid = (dataOutSize >= 0 && dataOutSize < static_cast<int32_t>(sizeof(dataOut)));
      reported = dataOutValid && MqttBase::sendMessage(dataOut);
      // Only a frame that was actually reported arms the filter, so one that could not go out is
      // published by the repeat that follows it rather than swallowed as a duplicate.
      if(reported) { remember(actualRfData, actualTime); }
    }
  }
  // One command per pass: transmitting is a blocking, timing-critical bit-bang, so a burst must
  // not hold the cooperative loop for several frames' air time in a row. Done after the receive
  // side, because the transceiver goes deaf for the whole transmission - and done whatever the
  // report did, which is somebody else's trouble and not the queue's.
  if(!pendingTx.isEmpty()) { transmitCommand(pendingTx.pop()); }
  return reported;
}

RfHandler::Heard* RfHandler::findRecent(const RfData& code, uint32_t actualTime) {
  for(Heard& heard : recent) {
    const bool isSame = (heard.code.data == code.data) && (heard.code.bitLength == code.bitLength) && (heard.code.protocol == code.protocol);
    if(isSame && !Time::hasElapsed(actualTime, heard.time, dataCheckTime)) { return &heard; }
  }
  return nullptr;
}

void RfHandler::remember(const RfData& code, uint32_t actualTime) {
  Heard* oldest = &recent[0];
  for(Heard& heard : recent) {
    if(Time::elapsedSince(actualTime, heard.time) > Time::elapsedSince(actualTime, oldest->time)) { oldest = &heard; }
  }
  oldest->code = code;
  oldest->time = actualTime;
}

bool RfHandler::takeReport(uint32_t actualTime) {
  const uint32_t earned = (actualTime - reportTimer) / reportInterval;
  reportTimer += earned * reportInterval;
  reportsLeft = (earned >= reportBurst - reportsLeft) ? reportBurst : (reportsLeft + earned);
  if(reportsLeft == 0U) { return false; }
  reportsLeft--;
  return true;
}

void RfHandler::transmitCommand(const RfData& command) {
  if(command.protocol > 0U) {
    rfTransceiver.setProtocol(static_cast<int32_t>(command.protocol));
  }
  if(command.pulseLength > 0U) {
    rfTransceiver.setPulseLength(static_cast<int32_t>(command.pulseLength));
  }
  if(command.data > 0U && command.bitLength > 0U) {
    rfTransceiver.send(command.data, command.bitLength);
  }
}

void RfHandler::messageArrivedCallback(JsonVariant payloadJson) {
  JsonVariant dataJsonVar = payloadJson[F("Data")];
  JsonVariant bitsJsonVar = payloadJson[F("Bits")];
  JsonVariant protocolJsonVar = payloadJson[F("Protocol")];
  JsonVariant pulseJsonVar = payloadJson[F("Pulse")];
  if(dataJsonVar.is<uint64_t>() && bitsJsonVar.is<uint32_t>() && protocolJsonVar.is<uint32_t>() && pulseJsonVar.is<uint32_t>()) {
    const uint32_t rfOutPulseLength = pulseJsonVar.as<uint32_t>();
    if((rfOutPulseLength != 0U) && ((rfOutPulseLength < minPulseLength) || (rfOutPulseLength > maxPulseLength))) {
      Logger::get()->printf_P(PSTR("[RF] Pulse length %" PRIu32 " out of range, command ignored\r\n"), rfOutPulseLength);
      return;
    }
    const uint32_t rfOutBitLength = bitsJsonVar.as<uint32_t>();
    if(rfOutBitLength > maxBitLength) {
      Logger::get()->printf_P(PSTR("[RF] Bit length %" PRIu32 " out of range, command ignored\r\n"), rfOutBitLength);
      return;
    }
    // Queued rather than transmitted here: this callback runs inside PubSubClient::loop(), and
    // the transmission blocks for the frame's whole air time.
    if(pendingTx.isFull()) {
      Logger::get()->printf_P(PSTR("[RF] Transmit queue full, dropping the oldest command\r\n"));
    }
    pendingTx.put(RfData(dataJsonVar.as<uint64_t>(), rfOutBitLength,
                         protocolJsonVar.as<uint32_t>(), rfOutPulseLength));
  }
}
