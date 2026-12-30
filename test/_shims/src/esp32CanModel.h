#pragma once
// Host stand-in for the ESP32's CAN (SJA1000-compatible) peripheral.
//
// The driver reaches every register through `volatile uint32_t*` derived from a fixed base
// address, so pointing that base at a plain array is enough to run the real driver natively.
// ESP32SJA1000.cpp picks this array up under NATIVE_TEST; the ESP32 build keeps 0x3FF6B000.

#include <stdint.h>
#include <string.h>
#include <vector>
#include "Arduino.h"

/// @brief Register-level SJA1000 stand-in: the register file plus the behaviour tests drive.
class Esp32CanModel final {
public:
  static constexpr uint8_t registerCount = 32U;

  // Register addresses the model reacts to (SJA1000 PeliCAN layout).
  static constexpr uint8_t regMod = 0x00U;    // Mode: bit 0 = reset mode.
  static constexpr uint8_t regCmr = 0x01U;    // Command: bit 0 = transmission request, bit 1 = abort.
  static constexpr uint8_t regSr = 0x02U;     // Status: bit 2 = TX buffer free, bit 3 = TX complete.
  static constexpr uint8_t regIr = 0x03U;     // Interrupt.
  static constexpr uint8_t regIer = 0x04U;    // Interrupt enable.
  static constexpr uint8_t regEcc = 0x0CU;    // Error code capture.
  static constexpr uint8_t regTxErr = 0x0FU;  // Transmit error counter.
  static constexpr uint8_t regRmc = 0x1DU;    // How many received frames wait.
  static constexpr uint8_t regSff = 0x10U;    // Standard-frame receive window: header, then payload.
  // 0x10-0x17 mean two different things depending on the mode: the transmit/receive window while
  // the controller is operating, the acceptance code and mask registers while it is in reset mode.
  // The chip decodes them by mode and so does this model - sharing one array would let a queued
  // frame overwrite the filter the driver programmed.
  static constexpr uint8_t regAcr0 = 0x10U;   // Acceptance code, four bytes (reset mode only).
  static constexpr uint8_t regAmr0 = 0x14U;   // Acceptance mask, four bytes (reset mode only).

  static constexpr uint8_t modResetMode = 0x01U;
  static constexpr uint8_t irReceive = 0x01U;
  static constexpr uint8_t srReceiveBuffer = 0x01U;
  static constexpr uint8_t srOverrun = 0x02U;
  static constexpr uint8_t srTxBufferFree = 0x04U;
  static constexpr uint8_t srTxComplete = 0x08U;
  static constexpr uint8_t srBusOff = 0x80U;

  /// @brief A frame the driver handed to the controller, decoded from the transmit window.
  struct SentFrame {
    uint32_t id = 0U;                 // Identifier as written; an extended frame carries all 29 bits.
    uint8_t dlc = 0U;                 // Payload length.
    uint8_t data[8] = {};             // Payload.
    bool extended = false;            // Which of the two register layouts the driver used.
  };

  /// @brief Every frame the driver has requested since the last reset, in order.
  [[nodiscard]] const std::vector<SentFrame>& transmitted() const { return sentFrames; }

  /// @brief Forgets the frames recorded so far, leaving the peripheral's own state alone.
  void clearTransmitted() { sentFrames.clear(); }

  /// @brief How the peripheral answers a transmission request.
  enum class TxBehaviour : uint8_t {
    Completes,   // The frame goes out: TX complete is reported straight away.
    NeverEnds,   // Nothing on the bus acknowledges: TX complete never appears.
    BusOff,      // The error counter runs over: the controller drops into bus-off.
  };

  /// @brief Clears the register file and puts the peripheral in its powered-up state.
  void reset() {
    memset(registers, 0, sizeof(registers));
    registers[regSr] = static_cast<uint32_t>(srTxBufferFree) | srTxComplete;
    // The part powers up in reset mode, which is what makes the acceptance registers reachable:
    // begin() programs them before it puts the controller into operating mode.
    registers[regMod] = modResetMode;
    memset(acceptanceCode, 0, sizeof(acceptanceCode));
    memset(acceptanceMask, 0xFF, sizeof(acceptanceMask));      // undefined on the part; open here
    filteredFrames = 0U;
    outOfStep = false;
    txBehaviour = TxBehaviour::Completes;
    pollDurationMs = 0U;
    statusReads = 0U;
    transmitRequests = 0U;
    transmitAborts = 0U;
    sentFrames.clear();
  }

  /// @brief What a reset of the peripheral through the DPORT register does: the settings are gone
  /// and the receive buffer is in step again. The test's own records stay.
  void resetPeripheral() {
    memset(registers, 0, sizeof(registers));
    registers[regSr] = static_cast<uint32_t>(srTxBufferFree) | srTxComplete;
    registers[regMod] = modResetMode;
    memset(acceptanceCode, 0, sizeof(acceptanceCode));
    memset(acceptanceMask, 0, sizeof(acceptanceMask));
    outOfStep = false;
  }

  /// @brief Leaves this many frames waiting that the receive buffer had no room for.
  /// @details The window shows an earlier frame's leftovers in their place, and until the peripheral
  /// is reset every frame that comes is spoilt as well.
  /// @param frames How many; the counter stops at 64, and the overrun status is not shown there.
  void overrun(uint8_t frames) {
    registers[regSff] = 0x88U;
    registers[regRmc] = frames;
    registers[regSr] |= srReceiveBuffer;
    if(frames < 64U) { registers[regSr] |= srOverrun; }
    registers[regIr] |= irReceive;
    outOfStep = true;
  }

  void setTxBehaviour(TxBehaviour behaviour) { txBehaviour = behaviour; }

  /// @brief Places a standard 11-bit frame in the receive window and raises receive buffer
  /// status, the way the controller does when a frame arrives.
  /// @note The model holds one frame: the release command clears the status again.
  void queueStandardFrame(uint16_t id, const uint8_t* data, uint8_t dlc) {
    // Standard single filter: identifier, RTR, then the first two data bytes.
    const uint8_t candidate[4] = {
      static_cast<uint8_t>(id >> 3U),
      static_cast<uint8_t>(id << 5U),
      ((dlc > 0U) && (data != nullptr)) ? data[0] : static_cast<uint8_t>(0U),
      ((dlc > 1U) && (data != nullptr)) ? data[1] : static_cast<uint8_t>(0U),
    };
    if(!accepts(candidate)) { return; }
    registers[regSff] = dlc & 0x0FU;
    registers[regSff + 1U] = static_cast<uint8_t>(id >> 3U);
    registers[regSff + 2U] = static_cast<uint8_t>(id << 5U);
    for(uint8_t i = 0U; i < dlc; i++) { registers[regSff + 3U + i] = data[i]; }
    registers[regRmc] = 1U;
    registers[regSr] |= srReceiveBuffer;
  }

  /// @brief Rewrites the frame-information byte of the frame at the head of the receive buffer.
  void setHeadFrameInfo(uint8_t info) { registers[regSff] = info; }

  /// @brief Places an extended 29-bit frame in the receive window and raises receive buffer
  /// status, the way the controller does when one arrives.
  /// @note The model holds one frame: the release command clears the status again.
  void queueExtendedFrame(uint32_t id, const uint8_t* data, uint8_t dlc) {
    // Extended single filter: the 29 identifier bits, the RTR bit, then two unused bits.
    const uint8_t candidate[4] = {
      static_cast<uint8_t>(id >> 21U),
      static_cast<uint8_t>(id >> 13U),
      static_cast<uint8_t>(id >> 5U),
      static_cast<uint8_t>(id << 3U),
    };
    if(!accepts(candidate)) { return; }
    registers[regSff] = static_cast<uint32_t>(0x80U | (dlc & 0x0FU));
    registers[regSff + 1U] = static_cast<uint8_t>(id >> 21U);
    registers[regSff + 2U] = static_cast<uint8_t>(id >> 13U);
    registers[regSff + 3U] = static_cast<uint8_t>(id >> 5U);
    registers[regSff + 4U] = static_cast<uint8_t>(id << 3U);
    for(uint8_t i = 0U; i < dlc; i++) { registers[regSff + 5U + i] = outOfStep ? static_cast<uint8_t>(~data[i]) : data[i]; }
    registers[regRmc] = 1U;
    registers[regSr] |= srReceiveBuffer;
    registers[regIr] |= irReceive;                             // an arriving frame also raises the interrupt
  }

  /// @brief Advances the fake clock by this many milliseconds on every status poll, standing in
  /// for the time a real poll costs. 0 leaves the clock alone.
  void setPollDurationMs(uint32_t milliseconds) { pollDurationMs = milliseconds; }

  /// @brief How many times the status register was polled since the last reset.
  [[nodiscard]] uint32_t getStatusReads() const { return statusReads; }
  /// @brief How many transmission requests the driver issued since the last reset.
  [[nodiscard]] uint32_t getTransmitRequests() const { return transmitRequests; }
  /// @brief How many transmissions the driver aborted since the last reset.
  [[nodiscard]] uint32_t getTransmitAborts() const { return transmitAborts; }
  /// @brief How many arriving frames the acceptance filter turned away since the last reset.
  [[nodiscard]] uint32_t getFilteredFrames() const { return filteredFrames; }
  [[nodiscard]] bool isInResetMode() const { return (registers[regMod] & modResetMode) != 0U; }

  [[nodiscard]] uint32_t* file() { return registers; }
  [[nodiscard]] uint8_t reg(uint8_t address) const { return static_cast<uint8_t>(registers[address & 0x1FU]); }
  void setReg(uint8_t address, uint8_t value) { registers[address & 0x1FU] = value; }

  /// @brief Applies the modelled peripheral behaviour; called on every register access.
  /// @param address Register being touched.
  /// @param isWrite `true` for a write, `false` for a read.
  void onAccess(uint8_t address, bool isWrite) {
    if(isInResetMode() && (address >= regAcr0) && (address < regAmr0 + 4U)) {
      // The hook runs after a write and before a read, so moving the byte in each direction here
      // is enough to keep the acceptance registers out of the receive window's storage.
      const uint8_t index = static_cast<uint8_t>(address - regAcr0);
      uint8_t* const acceptance = (index < 4U) ? &acceptanceCode[index] : &acceptanceMask[index - 4U];
      if(isWrite) {
        *acceptance = static_cast<uint8_t>(registers[address]);
      } else {
        registers[address] = *acceptance;
      }
      return;
    }
    if(isWrite && (address == regCmr)) { onCommand(); }
    if(!isWrite && (address == regSr)) { onStatusRead(); }
  }

private:
  /// @brief Whether the acceptance filter lets a frame through.
  /// @details Single filter mode, which is the only one the driver programs (begin() sets MOD.AFM).
  /// A mask bit set means "do not care"; every bit left clear has to match the code.
  /// @param candidate The four bytes the filter compares, laid out per the frame format.
  /// @return `true` when the controller would take the frame.
  [[nodiscard]] bool accepts(const uint8_t (&candidate)[4]) {
    for(uint8_t i = 0U; i < 4U; i++) {
      if(((static_cast<uint32_t>(candidate[i]) ^ acceptanceCode[i]) & ~static_cast<uint32_t>(acceptanceMask[i])) != 0U) {
        ++filteredFrames;
        return false;
      }
    }
    return true;
  }

  void onCommand() {
    const uint8_t command = static_cast<uint8_t>(registers[regCmr]);
    if((command & 0x01U) != 0U) {                                // transmission request
      ++transmitRequests;
      recordTransmit();
      // The controller holds the frame until it is on the bus or aborted.
      registers[regSr] &= ~(static_cast<uint32_t>(srTxComplete) | srTxBufferFree);
    }
    if((command & 0x02U) != 0U) {                                // abort transmission
      ++transmitAborts;
      registers[regSr] |= static_cast<uint32_t>(srTxComplete) | srTxBufferFree;
    }
    if((command & 0x04U) != 0U) {                                // release receive buffer
      if(registers[regRmc] != 0U) { registers[regRmc]--; }
      if(registers[regRmc] == 0U) { registers[regSr] &= ~static_cast<uint32_t>(srReceiveBuffer); }
    }
  }

  /// @brief Decodes the transmit window the driver has just filled in.
  /// @details Mirrors the layout ESP32SJA1000::endPacket() writes, which is the only writer.
  // NOLINTNEXTLINE(readability-make-member-function-const) appends to sentFrames
  void recordTransmit() {
    const uint8_t frameInfo = reg(regSff);
    SentFrame frame;
    frame.extended = (frameInfo & 0x80U) != 0U;
    frame.dlc = frameInfo & 0x0FU;
    if(frame.dlc > 8U) { frame.dlc = 8U; }
    const uint8_t dataReg = frame.extended ? static_cast<uint8_t>(regSff + 5U) : static_cast<uint8_t>(regSff + 3U);
    if(frame.extended) {
      frame.id = (static_cast<uint32_t>(reg(regSff + 1U)) << 21U) |
                 (static_cast<uint32_t>(reg(regSff + 2U)) << 13U) |
                 (static_cast<uint32_t>(reg(regSff + 3U)) << 5U) |
                 (static_cast<uint32_t>(reg(regSff + 4U)) >> 3U);
    } else {
      frame.id = (static_cast<uint32_t>(reg(regSff + 1U)) << 3U) |
                 (static_cast<uint32_t>(reg(regSff + 2U)) >> 5U);
    }
    for(uint8_t i = 0U; i < frame.dlc; i++) { frame.data[i] = reg(static_cast<uint8_t>(dataReg + i)); }
    sentFrames.push_back(frame);
  }

  void onStatusRead() {
    ++statusReads;
    if(pollDurationMs != 0U) { setFakeMillis(millis() + pollDurationMs); }
    // Nothing has been sent yet, so the transmit buffer is simply free.
    if(transmitRequests == 0U) { return; }
    switch(txBehaviour) {
      case TxBehaviour::Completes: {
        registers[regSr] |= static_cast<uint32_t>(srTxComplete) | srTxBufferFree;
      } break;
      case TxBehaviour::NeverEnds: {
        // Nothing acknowledges, so the controller keeps retransmitting and the buffer stays busy.
        registers[regSr] &= ~(static_cast<uint32_t>(srTxComplete) | srTxBufferFree);
      } break;
      case TxBehaviour::BusOff: {
        // The transmit error counter runs over and the controller drops into bus-off, which on
        // this part means it sets reset mode and stays there until software clears it.
        registers[regSr] &= ~(static_cast<uint32_t>(srTxComplete) | srTxBufferFree);
        registers[regSr] |= srBusOff;
        registers[regTxErr] = 255U;
        registers[regMod] |= modResetMode;
      } break;
    }
  }

  uint32_t registers[registerCount] = {};
  TxBehaviour txBehaviour = TxBehaviour::Completes;
  uint32_t pollDurationMs = 0U;
  uint32_t statusReads = 0U;
  uint32_t transmitRequests = 0U;
  uint32_t transmitAborts = 0U;
  uint32_t filteredFrames = 0U;
  bool outOfStep = false;
  uint8_t acceptanceCode[4] = {};
  uint8_t acceptanceMask[4] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };
  std::vector<SentFrame> sentFrames;
};

extern Esp32CanModel esp32Can;

/// @brief Base address the driver builds its register pointers from on the host.
uint32_t* esp32CanRegisterFile();

/// @brief Hook the driver calls around every register access so the model can react.
void esp32CanOnAccess(uint8_t address, bool isWrite);
