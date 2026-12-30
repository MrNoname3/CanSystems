#if defined(ARDUINO_ARCH_ESP32) || defined(NATIVE_TEST)

#include "esp_intr_alloc.h"
#include "soc/dport_reg.h"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"

#include "ESP32SJA1000.h"
#ifdef NATIVE_TEST
#include "esp32CanModel.h"
#define CAN_REG_ACCESS(address, isWrite) esp32CanOnAccess((address), (isWrite))
#else
#define CAN_REG_ACCESS(address, isWrite) ((void)(address), (void)(isWrite))
#endif

namespace {
#ifdef NATIVE_TEST
  const uintptr_t regBase = reinterpret_cast<uintptr_t>(esp32CanRegisterFile());
#else
  constexpr uintptr_t regBase = 0x3FF6B000U;
#endif
  // clang-format off
  constexpr uint8_t regMod   = 0x00U;
  constexpr uint8_t regCmr   = 0x01U;
  constexpr uint8_t regSr    = 0x02U;
  constexpr uint8_t regIr    = 0x03U;
  constexpr uint8_t regIer   = 0x04U;
  constexpr uint8_t regBtr0  = 0x06U;
  constexpr uint8_t regBtr1  = 0x07U;
  constexpr uint8_t regOcr   = 0x08U;
  constexpr uint8_t regEcc   = 0x0CU;
  constexpr uint8_t regRxErr = 0x0EU;
  constexpr uint8_t regTxErr = 0x0FU;
  constexpr uint8_t regSff   = 0x10U;
  constexpr uint8_t regEff   = 0x10U;
  constexpr uint8_t regRmc   = 0x1DU;
  constexpr uint8_t regCdr   = 0x1FU;

  constexpr uint8_t srReceived     = 0x01U;   // Status: a frame is in the receive window.
  constexpr uint8_t srOverrun      = 0x02U;   // Status: the one there was lost to an overrun.
  constexpr uint8_t srTxBufferFree = 0x04U;   // Status: transmit buffer released.
  constexpr uint8_t srTxComplete   = 0x08U;   // Status: last transmission finished.
  constexpr uint8_t srBusOff       = 0x80U;   // Status: controller is bus-off.
  constexpr uint8_t ierReceive     = 0x01U;   // Interrupt enable: a frame has arrived.
  constexpr uint8_t modResetMode   = 0x01U;   // Mode: reset request.
  constexpr uint8_t cmrTransmit    = 0x01U;   // Command: transmit.
  constexpr uint8_t cmrSelfReception = 0x10U; // Command: transmit, and receive it too.
  constexpr uint8_t cmrAbortTx     = 0x02U;   // Command: abort transmission.
  constexpr uint8_t rxCounterEnd   = 64U;     // Where the count of received frames stops.
  constexpr uint8_t cmrReleaseRx   = 0x04U;   // Command: next received frame.
  // A frame is a few hundred microseconds at 500 kbit/s; bus-off arrives after ~32 failed
  // attempts. 50 ms covers both and stays far below the gateway's 10 s task watchdog.
  constexpr uint32_t txWaitTimeoutMs = 50U;
  // clang-format on
  constexpr uint8_t regAcrN(uint8_t n) { return static_cast<uint8_t>(0x10U + n); }
  constexpr uint8_t regAmrN(uint8_t n) { return static_cast<uint8_t>(0x14U + n); }
} // namespace

uint8_t ESP32SJA1000::begin(uint32_t baudRate) {
  resetPacketState();
  rxOverrun = false;

  loopbackEnabled = false;

  // ESP-IDF's register masks are BIT(n), which shifts by a parenthesised, signed bit number.
  // NOLINTBEGIN(bugprone-signed-bitwise)
  DPORT_CLEAR_PERI_REG_MASK(DPORT_PERIP_RST_EN_REG, DPORT_CAN_RST);
  DPORT_SET_PERI_REG_MASK(DPORT_PERIP_CLK_EN_REG, DPORT_CAN_CLK_EN);
  // NOLINTEND(bugprone-signed-bitwise)

  // RX pin
  gpio_set_direction(rxPin, GPIO_MODE_INPUT);
  esp_rom_gpio_connect_in_signal(rxPin, CAN_RX_IDX, false);
  esp_rom_gpio_pad_select_gpio(rxPin);

  // TX pin
  gpio_set_direction(txPin, GPIO_MODE_OUTPUT);
  esp_rom_gpio_connect_out_signal(txPin, CAN_TX_IDX, false, false);
  esp_rom_gpio_pad_select_gpio(txPin);

  modifyRegister(regCdr, 0x80U, 0x80U); // pelican mode
  modifyRegister(regBtr0, 0xC0U, 0x40U); // SJW = 1
  modifyRegister(regBtr1, 0x70U, 0x10U); // TSEG2 = 1

  switch(baudRate) {
    case 1'000'000U:
      modifyRegister(regBtr1, 0x0FU, 0x04U);
      modifyRegister(regBtr0, 0x3FU, 4U);
      break;

    case 500'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 4U);
      break;

    case 250'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 9U);
      break;

    case 200'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 12U);
      break;

    case 125'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 19U);
      break;

    case 100'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 24U);
      break;

    case 80'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 30U);
      break;

    case 50'000U:
      modifyRegister(regBtr1, 0x0FU, 0x0CU);
      modifyRegister(regBtr0, 0x3FU, 49U);
      break;

    /*
     * Due to limitations in ESP32 hardware and/or RTOS software, baudrate
     * can't be lower than 50kbps.
     * See https://esp32.com/viewtopic.php?t=2142
     */
    default:
      return 0U;
  }

  modifyRegister(regBtr1, 0x80U, 0x80U); // SAM = 1
  writeRegister(regIer, ierReceive);     // receive interrupt only; handleInterrupt() reads no other bit

  // set filter to allow anything
  writeRegister(regAcrN(0U), 0x00U);
  writeRegister(regAcrN(1U), 0x00U);
  writeRegister(regAcrN(2U), 0x00U);
  writeRegister(regAcrN(3U), 0x00U);
  writeRegister(regAmrN(0U), 0xFFU);
  writeRegister(regAmrN(1U), 0xFFU);
  writeRegister(regAmrN(2U), 0xFFU);
  writeRegister(regAmrN(3U), 0xFFU);

  modifyRegister(regOcr, 0x03U, 0x02U); // normal output mode
  // reset error counters
  writeRegister(regTxErr, 0x00U);
  writeRegister(regRxErr, 0x00U);

  // clear errors and interrupts
  readRegister(regEcc);
  readRegister(regIr);

  // normal mode
  modifyRegister(regMod, 0x08U, 0x08U);
  modifyRegister(regMod, 0x17U, 0x00U);

  return 1U;
}

void ESP32SJA1000::end() {
  if(intrHandle != nullptr) {
    esp_intr_free(intrHandle);
    intrHandle = nullptr;
  }

  // The masks are ESP-IDF's BIT(n), as in begin().
  // NOLINTBEGIN(bugprone-signed-bitwise)
  DPORT_SET_PERI_REG_MASK(DPORT_PERIP_RST_EN_REG, DPORT_CAN_RST);
  DPORT_CLEAR_PERI_REG_MASK(DPORT_PERIP_CLK_EN_REG, DPORT_CAN_CLK_EN);
  // NOLINTEND(bugprone-signed-bitwise)
}

bool ESP32SJA1000::txReady() {
  if((readRegister(regSr) & srTxBufferFree) == srTxBufferFree) {
    txPending = false;
    return true;
  }
  if(txPending && ((millis() - txStartedAt) > txWaitTimeoutMs)) {
    // Nothing on the bus took the frame, and the controller retransmits until told otherwise.
    // Giving it up is what frees the buffer; leaving it stalls every later frame behind a node
    // that is switched off.
    modifyRegister(regCmr, 0x1FU, cmrAbortTx);
    txPending = false;
    ++abandonedTxFrames;
  }
  return false;
}

uint8_t ESP32SJA1000::endPacket() {
  if(!closePacket()) { return 0U; }
  transmit();
  txPending = true;
  txStartedAt = millis();
  return 1U;
}

void ESP32SJA1000::transmit() const {
  uint8_t dataReg;

  const uint32_t id = txId;
  if(txExtended) {
    writeRegister(regEff, static_cast<uint8_t>(0x80U | (txRtr ? 0x40U : 0x00U) | (0x0FU & txLength)));
    writeRegister(static_cast<uint8_t>(regEff + 1U), static_cast<uint8_t>(id >> 21));
    writeRegister(static_cast<uint8_t>(regEff + 2U), static_cast<uint8_t>(id >> 13));
    writeRegister(static_cast<uint8_t>(regEff + 3U), static_cast<uint8_t>(id >> 5));
    writeRegister(static_cast<uint8_t>(regEff + 4U), static_cast<uint8_t>(id << 3));

    dataReg = static_cast<uint8_t>(regEff + 5U);
  } else {
    writeRegister(regSff, static_cast<uint8_t>((txRtr ? 0x40U : 0x00U) | (0x0FU & txLength)));
    writeRegister(static_cast<uint8_t>(regSff + 1U), static_cast<uint8_t>(id >> 3));
    writeRegister(static_cast<uint8_t>(regSff + 2U), static_cast<uint8_t>(id << 5));

    dataReg = static_cast<uint8_t>(regSff + 3U);
  }

  for(uint8_t i = 0U; i < txLength; i++) {
    writeRegister(static_cast<uint8_t>(dataReg + i), txData[i]);
  }

  writeRegister(regCmr, loopbackEnabled ? cmrSelfReception : cmrTransmit);
}

uint8_t ESP32SJA1000::parsePacket() {
  const uint8_t status = readRegister(regSr);
  // The buffer holds about four frames. What came after them is counted but not stored, and the
  // window shows leftovers in their place: with the overrun status, or without it once the counter
  // has reached its end. Nothing read after that can be trusted, so receiving stops here. The
  // interrupt line stays up for as long as a frame waits, enabled or not.
  if(((status & srOverrun) != 0U) || (readRegister(regRmc) >= rxCounterEnd)) {
    writeRegister(regIer, 0x00U);
    for(uint8_t i = 0U; (i < rxCounterEnd) && (readRegister(regRmc) != 0U); i++) {
      writeRegister(regCmr, cmrReleaseRx);
      overrunRxFrames = overrunRxFrames + 1U;
    }
    rxOverrun = true;
  }
  if(rxOverrun || ((status & srReceived) == 0U)) {
    clearRxState();
    return 0U;
  }

  const uint8_t sff = readRegister(regSff);
  // clang-format off
  rxExtended = (sff & 0x80U) != 0U;
  rxRtr      = (sff & 0x40U) != 0U;
  rxDlc      = sff & 0x0FU;
  // clang-format on
  if(rxDlc > 8U) { rxDlc = 8U; } // Classic CAN: DLC 9..15 still means 8 data bytes; never overrun rxData[8].
  rxIndex = 0U;

  uint8_t dataReg;

  if(rxExtended) {
    rxId =
        (static_cast<uint32_t>(readRegister(static_cast<uint8_t>(regEff + 1U))) << 21U) |
        (static_cast<uint32_t>(readRegister(static_cast<uint8_t>(regEff + 2U))) << 13U) |
        (static_cast<uint32_t>(readRegister(static_cast<uint8_t>(regEff + 3U))) << 5U) |
        (static_cast<uint32_t>(readRegister(static_cast<uint8_t>(regEff + 4U))) >> 3U);

    dataReg = static_cast<uint8_t>(regEff + 5U);
  } else {
    rxId =
        (static_cast<uint32_t>(readRegister(static_cast<uint8_t>(regSff + 1U))) << 3U) |
        ((static_cast<uint32_t>(readRegister(static_cast<uint8_t>(regSff + 2U))) >> 5U) & 0x07U);

    dataReg = static_cast<uint8_t>(regSff + 3U);
  }

  if(rxRtr) {
    rxLength = 0U;
  } else {
    rxLength = rxDlc;

    for(uint8_t i = 0U; i < rxLength; i++) {
      rxData[i] = readRegister(static_cast<uint8_t>(dataReg + i));
    }
  }

  writeRegister(regCmr, cmrReleaseRx);

  return rxDlc;
}

void ESP32SJA1000::onReceive(void (*callback)(uint8_t)) {
  setReceiveCallback(callback);

  if(intrHandle != nullptr) {
    esp_intr_free(intrHandle);
    intrHandle = nullptr;
  }

  if(callback != nullptr) {
    esp_intr_alloc(ETS_CAN_INTR_SOURCE, 0, ESP32SJA1000::onInterrupt, this, &intrHandle);
  }
}

uint8_t ESP32SJA1000::filter(uint16_t id, uint16_t mask) {
  id &= 0x7FFU;
  const uint16_t amr = static_cast<uint16_t>(~(mask & 0x7FFU));

  modifyRegister(regMod, 0x17U, 0x01U); // reset

  writeRegister(regAcrN(0U), static_cast<uint8_t>(id >> 3));
  writeRegister(regAcrN(1U), static_cast<uint8_t>(id << 5));
  writeRegister(regAcrN(2U), 0x00U);
  writeRegister(regAcrN(3U), 0x00U);

  writeRegister(regAmrN(0U), static_cast<uint8_t>(amr >> 3U));
  writeRegister(regAmrN(1U), static_cast<uint8_t>((static_cast<uint32_t>(amr) << 5U) | 0x1FU));
  writeRegister(regAmrN(2U), 0xFFU);
  writeRegister(regAmrN(3U), 0xFFU);

  modifyRegister(regMod, 0x17U, 0x00U); // normal

  return 1U;
}

uint8_t ESP32SJA1000::filterExtended(uint32_t id, uint32_t mask) {
  id &= 0x1FFFFFFFU;
  const uint32_t amr = ~(mask & 0x1FFFFFFFU);

  modifyRegister(regMod, 0x17U, 0x01U); // reset

  writeRegister(regAcrN(0U), static_cast<uint8_t>(id >> 21));
  writeRegister(regAcrN(1U), static_cast<uint8_t>(id >> 13));
  writeRegister(regAcrN(2U), static_cast<uint8_t>(id >> 5));
  writeRegister(regAcrN(3U), static_cast<uint8_t>(id << 3));

  writeRegister(regAmrN(0U), static_cast<uint8_t>(amr >> 21));
  writeRegister(regAmrN(1U), static_cast<uint8_t>(amr >> 13));
  writeRegister(regAmrN(2U), static_cast<uint8_t>(amr >> 5));
  // The last acceptance byte holds ID.4-ID.0 in its top five bits, then RTR, then two bits the
  // format does not use. Only those three low bits may be forced to "don't care"; the mask above
  // owns everything over them.
  writeRegister(regAmrN(3U), static_cast<uint8_t>((amr << 3) | 0x07U));

  modifyRegister(regMod, 0x17U, 0x00U); // normal

  return 1U;
}

uint8_t ESP32SJA1000::observe() {
  modifyRegister(regMod, 0x17U, 0x01U); // reset
  modifyRegister(regMod, 0x17U, 0x02U); // observe
  return 1U;
}

uint8_t ESP32SJA1000::loopback() {
  loopbackEnabled = true;

  modifyRegister(regMod, 0x17U, 0x01U); // reset
  modifyRegister(regMod, 0x17U, 0x04U); // self test mode

  return 1U;
}

uint8_t ESP32SJA1000::sleep() {
  modifyRegister(regMod, 0x1FU, 0x10U);
  return 1U;
}

uint8_t ESP32SJA1000::wakeup() {
  modifyRegister(regMod, 0x1FU, 0x00U);
  return 1U;
}

bool ESP32SJA1000::isBusOff() const {
  return (readRegister(regSr) & srBusOff) != 0U;
}

void ESP32SJA1000::recoverFromBusOff() {
  modifyRegister(regMod, modResetMode, 0x00U);
}

void ESP32SJA1000::recoverFromOverrun() {
  // Neither releasing the frames nor reset mode puts the receive buffer back in step; a reset of the
  // peripheral does, and takes the settings with it. The error counters start again too.
  static constexpr uint8_t kept[] = {
    regCdr,
    regBtr0,
    regBtr1,
    regOcr,
    regAcrN(0U),
    regAcrN(1U),
    regAcrN(2U),
    regAcrN(3U),
    regAmrN(0U),
    regAmrN(1U),
    regAmrN(2U),
    regAmrN(3U),
  };
  static constexpr uint8_t keptCount = sizeof(kept);
  uint8_t values[keptCount];
  const bool sending = txPending && ((readRegister(regSr) & srTxBufferFree) == 0U);
  const uint8_t mode = readRegister(regMod);
  writeRegister(regMod, static_cast<uint8_t>(mode | modResetMode));  // where the filter can be read
  for(uint8_t i = 0U; i < keptCount; i++) { values[i] = readRegister(kept[i]); }
  // The masks are ESP-IDF's BIT(n), as in begin().
  // NOLINTBEGIN(bugprone-signed-bitwise)
  DPORT_SET_PERI_REG_MASK(DPORT_PERIP_RST_EN_REG, DPORT_CAN_RST);
  DPORT_CLEAR_PERI_REG_MASK(DPORT_PERIP_RST_EN_REG, DPORT_CAN_RST);
  // NOLINTEND(bugprone-signed-bitwise)
  writeRegister(regMod, static_cast<uint8_t>(mode | modResetMode));
  for(uint8_t i = 0U; i < keptCount; i++) { writeRegister(kept[i], values[i]); }
  writeRegister(regTxErr, 0x00U);
  writeRegister(regRxErr, 0x00U);
  readRegister(regIr);
  rxOverrun = false;
  writeRegister(regIer, ierReceive);
  writeRegister(regMod, static_cast<uint8_t>(mode & static_cast<uint8_t>(~modResetMode)));
  if(sending) { transmit(); }                                        // the frame the reset cut off
}

void ESP32SJA1000::setPins(uint8_t rx, uint8_t tx) {
  rxPin = static_cast<gpio_num_t>(rx);
  txPin = static_cast<gpio_num_t>(tx);
}

// The suppression is load-bearing: this is declared static in the header, and an out-of-line
// definition may not repeat the keyword, which the check does not account for.
void ESP32SJA1000::dumpRegisters(Stream& out) {
  for(uint8_t i = 0U; i < 32U; i++) {
    const uint8_t b = readRegister(i);

    out.print("0x");
    if(i < 16U) { out.print('0'); }
    out.print(i, HEX);
    out.print(": 0x");
    if(b < 16U) { out.print('0'); }
    out.println(b, HEX);
  }
}

void ESP32SJA1000::handleInterrupt() {
  const uint8_t ir = readRegister(regIr);

  if((ir & 0x01U) != 0U) {
    if(parsePacket() == 0U) { return; }
    if(onReceiveCb == nullptr) { return; }
    onReceiveCb(available());
  }
}

uint8_t ESP32SJA1000::readRegister(uint8_t address) {
  const volatile uint32_t* reg = reinterpret_cast<const volatile uint32_t*>(regBase + static_cast<uintptr_t>(address) * 4U);
  CAN_REG_ACCESS(address, false);
  return static_cast<uint8_t>(*reg);
}

void ESP32SJA1000::modifyRegister(uint8_t address, uint8_t mask, uint8_t value) {
  volatile uint32_t* reg = reinterpret_cast<volatile uint32_t*>(regBase + static_cast<uintptr_t>(address) * 4U);
  *reg = (*reg & ~static_cast<uint32_t>(mask)) | value;
  CAN_REG_ACCESS(address, true);
}

void ESP32SJA1000::writeRegister(uint8_t address, uint8_t value) {
  volatile uint32_t* reg = reinterpret_cast<volatile uint32_t*>(regBase + static_cast<uintptr_t>(address) * 4U);
  *reg = value;
  CAN_REG_ACCESS(address, true);
}

void ESP32SJA1000::onInterrupt(void* arg) {
  static_cast<ESP32SJA1000*>(arg)->handleInterrupt();
}

#ifndef NATIVE_TEST
ESP32SJA1000 CAN;
#endif

#endif // ARDUINO_ARCH_ESP32 || NATIVE_TEST
