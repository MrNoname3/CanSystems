#include "CANController.h"

CANController::CANController() = default;

void CANController::resetPacketState() {
  packetBegun = false;
  txId = noId;
  txExtended = false;
  txRtr = false;
  txDlc = 0U;
  txLength = 0U;

  clearRxState();
}

void CANController::clearRxState() {
  rxId = noId;
  rxExtended = false;
  rxRtr = false;
  rxDlc = 0U;
  rxLength = 0U;
  rxIndex = 0U;
}

uint8_t CANController::beginPacket(uint16_t id, uint8_t dlc, bool rtr) {
  if(id > 0x7FFU) { return 0U; }
  if(dlc > 8) { return 0U; }

  packetBegun = true;
  txId = id;
  txExtended = false;
  txRtr = rtr;
  txDlc = dlc;
  txLength = 0U;

  memset(txData, 0x00U, sizeof(txData));

  return 1U;
}

uint8_t CANController::beginExtendedPacket(uint32_t id, uint8_t dlc, bool rtr) {
  if(id > 0x1FFFFFFFU) { return 0U; }
  if(dlc > 8) { return 0U; }

  packetBegun = true;
  txId = id;
  txExtended = true;
  txRtr = rtr;
  txDlc = dlc;
  txLength = 0U;

  memset(txData, 0x00U, sizeof(txData));

  return 1U;
}

bool CANController::closePacket() {
  if(!packetBegun) { return false; }
  packetBegun = false;

  txLength = txDlc;

  return true;
}

uint32_t CANController::packetId() const { return rxId; }
bool CANController::packetExtended() const { return rxExtended; }
bool CANController::packetRtr() const { return rxRtr; }
uint8_t CANController::packetDlc() const { return rxDlc; }

size_t CANController::write(uint8_t b) {
  return write(&b, sizeof(b));
}

size_t CANController::write(const uint8_t* buffer, size_t size) {
  if(!packetBegun) { return 0U; }

  const size_t spaceAvailable = sizeof(txData) - txLength;
  if(size > spaceAvailable) {
    size = spaceAvailable;
  }

  memcpy(&txData[txLength], buffer, size);
  txLength += static_cast<uint8_t>(size);

  return size;
}

uint8_t CANController::available() const { return static_cast<uint8_t>(rxLength - rxIndex); }

int16_t CANController::read() { // NOLINT(readability-make-member-function-const) rxIndex advances with every byte taken
  if(available() == 0U) { return -1; }
  return rxData[rxIndex++];
}

int16_t CANController::peek() const {
  if(available() == 0U) { return -1; }
  return rxData[rxIndex];
}

size_t CANController::readBytes(uint8_t* buffer, size_t length) {
  size_t count = 0U;
  while((count < length) && (available() > 0U)) {
    buffer[count] = rxData[rxIndex++];
    count++;
  }
  return count;
}

void CANController::setReceiveCallback(void (*callback)(uint8_t)) {
  onReceiveCb = callback;
}
