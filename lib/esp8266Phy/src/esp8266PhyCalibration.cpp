#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6_cal.o, in source, the analog stages' calibration: the RC filters, the output
// stage's capacitors, the DC offsets and the IQ mismatch, sending and receiving.
#ifndef NONOSDK22x_190703
#error "esp8266PhyCalibration replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266MainSdk.hpp"
#include "esp8266MainApi.hpp"
#include "esp8266PhyApi.hpp"
#include "esp8266PhyChip.hpp"

#include <c_types.h>

using namespace Esp8266Phy;

extern "C" {
}

namespace {

  constexpr uint32_t filterDone = 1U << 23U;
  constexpr uint32_t dcDone = 1U << 19U;
  constexpr uint32_t transmitIqDone = 1U << 17U;

  constexpr uint32_t filters = 0x6aU;             // analog blocks
  constexpr uint32_t clockPll = 0x77U;
  constexpr uint32_t outputStage = 0x6bU;

  constexpr uint32_t offsetSearch = 0x60000d4cU;
  constexpr uint32_t toneControl = 0x600005b8U;
  constexpr uint32_t frameQuality = 0x60009800U;

  constexpr int32_t gainMost = 15;                // of an IQ mismatch
  constexpr int32_t phaseMost = 31;

  // The baseband gains whose DC offset is measured, and which of them stands for a gain.
  constexpr uint8_t dcGains[] = { 4U, 16U, 18U, 20U };

  uint32_t dcIndex(uint32_t gain) {
    if(gain == 4U) { return 0U; }
    if(gain == 18U) { return 2U; }
    return (gain == 20U) ? 3U : 1U;
  }

  void setOutputCapacitor(uint32_t index, uint32_t value) {
    if(index == 0U) {
      writeAnalogField(outputStage, 2U, 1U, 3U, 0U, value);
    } else if(index == 1U) {
      writeAnalogField(outputStage, 2U, 2U, 3U, 0U, value);
    } else {
      writeAnalogField(outputStage, 2U, 2U, 6U, 4U, value);
    }
  }

  int32_t rounded(int32_t value, uint32_t bits) { return (value + (1 << (bits - 1U))) >> bits; }  // NOLINT(bugprone-signed-bitwise): rounds down
  int32_t squared(int32_t phase) { return rounded(static_cast<int16_t>(phase) * static_cast<int16_t>(phase), 8U); }

  // The tone's power on its two sidebands, which are alike without an IQ mismatch.
  struct Sidebands {
    int32_t first;
    int32_t second;
  };

  Sidebands measureSidebands(bool gain, uint32_t attenuation, uint32_t tone) {
    const uint32_t which = gain ? 1U : 0U;
    setField(toneControl, 0x0fffffffU, (which << 26U) | ((0U - attenuation) & 0xffU) << 10U | tone | 0x002c0000U);
    const int32_t first = static_cast<int16_t>(rom<int32_t>(Rom::getTonePower, 4U, 10U));
    setField(toneControl, 0x0f000000U, gain ? 0x08000000U : 0x01000000U);
    return { first, static_cast<int16_t>(rom<int32_t>(Rom::getTonePower, 4U, 10U)) };
  }

  int32_t orOne(int32_t value) { return (value == 0) ? 1 : value; }

  // Corrects the sender's IQ mismatch three times by what is left of it, then by the mean of four more.
  void coverTransmitIq(uint32_t attenuation, uint32_t tone, int8_t* result, int32_t switched, bool thorough) {
    constexpr uint32_t coarse = 3U;
    const uint32_t tries = thorough ? 7U : coarse;
    int32_t gain = 0;
    int32_t phase = 0;
    int32_t gainSum = 0;
    int32_t phaseSum = 0;
    for(uint32_t i = 0U; i < tries; i++) {
      if(i < coarse) {
        const int32_t square = squared(phase);
        gain = signedByte(rom<int32_t>(Rom::setTransmitIq, signedByte(square + gain), 1U, switched) - square);
        phase = rom<int32_t>(Rom::setTransmitIq, phase, 0U, switched);
      }
      const Sidebands gains = measureSidebands(true, attenuation - 12U, tone);
      int32_t gainLeft = signedByte(rounded((gains.second - gains.first) * 2048 / orOne(std::min(gains.first, gains.second)), 5U));
      if(switched != 0 && gain < 0) { gainLeft = signedByte(-gainLeft); }
      const Sidebands phases = measureSidebands(false, attenuation, tone);
      int32_t phaseLeft = signedByte(rounded((phases.first - phases.second) * 4096 / orOne(static_cast<int16_t>(phases.first + phases.second)), 5U));
      if(switched != 0 && (static_cast<uint32_t>(phase) & 0x80U) != 0U) { phaseLeft = signedByte(-phaseLeft); }
      if(i < coarse) {
        gain = signedByte(gain - gainLeft);
        phase = signedByte(phase - phaseLeft);
        continue;
      }
      gainSum = signedByte(gainSum + gainLeft);
      phaseSum = signedByte(phaseSum + phaseLeft);
      if(abs(gainLeft) < 2 && abs(phaseLeft) < 2) { break; }
      if(i == tries - 1U) {
        gain = signedByte(gain - quarterUp(gainSum));
        phase = signedByte(phase - quarterUp(phaseSum));
      }
    }
    rom(Rom::setTransmitIq, gain, 1U, switched);
    rom(Rom::setTransmitIq, phase, 0U, switched);
    result[0] = static_cast<int8_t>(gain);
    result[1] = static_cast<int8_t>(phase);
  }

  // One coordinate of the offset search: half a step on, away from the side the comparator tells.
  int32_t searchStep(int32_t value, int32_t step, bool down) { return down ? std::max(value - step, 0) : std::min(value + step, 127); }

}  // namespace

extern "C" {
// The error vector of the last frame. Reading it sets the measurement up for the chip's version.
uint32_t IRAM_ATTR phy_get_bb_evm() {
  setBits(0x60000d48U, 1U);
  clearBits(0x60000d48U, 1U);
  reg(0x60009d74U) = ((reg(0x3ff00058U) & 0xa000U) == 0xa000U) ? 0xe690a568U : 0xeab4d027U;
  return (reg(frameQuality) >> 16U) & 0x1fffU;
}

void IRAM_ATTR fix_cache_bug() {
  Cache_Read_Disable();
  (void)phy_get_bb_evm();
  Cache_Read_Enable_New();
}

// The last frame's carrier offset in 1/1024 MHz; 0x7fff without one, and for the rates of 802.11b.
int32_t IRAM_ATTR phy_get_bb_freqoffset() {
  constexpr int32_t unknown = 0x7fff;
  int32_t offset = unknown;
  if(((reg(0x3ff2003cU) >> 16U) & 0xfU) < 8U) {
    const uint32_t quality = reg(frameQuality);
    if((quality & 1U) != 0U) { offset = (signedByte(static_cast<int32_t>(quality >> 8U)) * 107) >> 6; }  // NOLINT(bugprone-signed-bitwise): rounds down
  }
  setBits(0x600098dcU, 0xfU);
  return offset;
}

// Times an RC filter against the crystal and sets the receiver's and the sender's to match.
void rc_cal() {
  PhyCalibration& state = chip6_sleep_params;
  const bool slow = chip6_phy_init_ctrl.crystal == 0U;  // 40 MHz
  if((state.flags & filterDone) == 0U) {
    writeAnalogField(filters, 2U, 0U, 5U, 4U, 0U);
    writeAnalogField(filters, 2U, 4U, 7U, 4U, slow ? 2U : 1U);
    writeAnalogField(0x68U, 3U, 1U, 0U, 0U, 1U);
    writeAnalogField(filters, 2U, 6U, 4U, 0U, 8U);
    writeAnalogField(filters, 2U, 4U, 0U, 0U, 1U);
    writeAnalogField(filters, 2U, 3U, 6U, 6U, 1U);
    writeAnalogField(filters, 2U, 4U, 3U, 3U, 0U);
    writeAnalogField(filters, 2U, 4U, 3U, 3U, 1U);
    ets_delay_us(100U);
    const int32_t measured = static_cast<int32_t>(readAnalogField(filters, 2U, 5U, 5U, 0U));
    writeAnalogField(0x68U, 3U, 1U, 0U, 0U, 0U);
    state.filter = static_cast<uint8_t>(slow ? (measured * 11 - 14) / 20 : (measured * 16 - 39) / 30);
    state.transmitFilter = static_cast<uint8_t>((((static_cast<uint32_t>(measured) * 28U / 9U) & 0xffU) + 2U) >> 2U);
    state.flags |= filterDone;
  }
  writeAnalog(0x61U, 1U, 2U, state.filter | 0xa0U);
  writeAnalog(0x66U, 3U, 1U, state.transmitFilter | 0x40U);
}

// The DC offsets measured for the baseband gain nearest to `gain`'s.
void set_txdc_pbus(uint32_t gain, int8_t* offsets, int32_t apply) {
  const uint32_t pair = chip6_sleep_params.transmitDc[dcIndex(gain & 0x1fU)];
  offsets[0] = static_cast<int8_t>(pair & 0xffU);
  offsets[1] = static_cast<int8_t>(pair >> 8U);
  if(apply == 0) { return; }
  force(0U, 2U, static_cast<uint16_t>(offsets[0]));
  force(1U, 2U, static_cast<uint16_t>(offsets[1]));
}

void init_cal_dcoffset(uint32_t* flags, uint16_t* offsets) {
  constexpr uint32_t settling = 500U;
  constexpr uint32_t tries = 12U;
  if((*flags & dcDone) != 0U) { return; }
  uint8_t measured[2];
  int8_t applied[2];
  rom(Rom::startOffsetCalibration, tx_rf_ana_gain & 0x1fU);
  force(1U, 1U, 0x1fU);
  for(size_t i = 0U; i < sizeof(dcGains); i++) {
    rom(Rom::calibrateToneOffset, 0, static_cast<uint32_t>(dcGains[i]), settling, tries, &measured[0]);
    offsets[i] = static_cast<uint16_t>(measured[0] | (static_cast<uint32_t>(measured[1]) << 8U));
  }
  set_txdc_pbus(tx_rf_ana_gain, &applied[0], 1);
  set_rfanagain_dc_reg(tx_rf_ana_gain, &applied[0]);
  rom(Rom::endOffsetCalibration);
  *flags |= dcDone;
}

// Searches both DC offsets at once in halving steps, and takes the mean of the last four.
void ram_cal_tos_v60(int32_t apply, uint32_t gain, uint32_t /*unused*/, uint32_t tries, uint8_t* offsets) {
  constexpr uint32_t start = 0x01113cf0U;
  constexpr int32_t averaged = 4;
  force(0U, 1U, gain & 0xffffU);
  int32_t first = 64;
  int32_t second = 64;
  int32_t firstSum = 0;
  int32_t secondSum = 0;
  int32_t step = 28;
  for(uint32_t i = 0U; i < tries; i++) {
    force(1U, 2U, static_cast<uint32_t>(second));
    force(0U, 2U, static_cast<uint32_t>(first));
    reg(offsetSearch) = start | 1U;
    reg(offsetSearch) = start | 3U;
    ets_delay_us(2U);
    while((reg(offsetSearch) & 0x01000000U) == 0U) {}
    first = searchStep(first, step, (reg(offsetSearch) & 0x80000000U) != 0U);
    second = searchStep(second, step, (reg(offsetSearch) & 0x40000000U) != 0U);
    step = (step == 2) ? 1 : (step / 2 + 1);
    if(static_cast<int32_t>(i) >= static_cast<int32_t>(tries) - averaged) {
      firstSum += first;
      secondSum += second;
    }
  }
  const uint32_t firstMean = (static_cast<uint32_t>(firstSum) + 2U) / 4U;
  const uint32_t secondMean = (static_cast<uint32_t>(secondSum) + 2U) / 4U;
  force(1U, 2U, secondMean);
  force(0U, 2U, firstMean);
  force(1U, 1U, 0x7fU);
  reg(offsetSearch) = start;
  offsets[0] = static_cast<uint8_t>(firstMean);
  offsets[1] = static_cast<uint8_t>(secondMean);
  if(apply != 0) { setField(0x60009864U, 0xfffc0000U, (secondMean << 25U) | (firstMean << 18U)); }
}

// Finds the output stage's three capacitors, one after the other, by the most power.
void ram_rfcal_txcap(uint32_t tone, uint8_t attenuation, uint32_t readings, uint32_t /*debug*/, uint8_t* capacitor) {
  static constexpr uint8_t most[] = { 7U, 15U, 7U };
  writeAnalogField(clockPll, 0U, 9U, 7U, 0U, 0U);
  rom(Rom::startTone, 1U, tone, static_cast<uint32_t>(attenuation), 0U, 0U, 0U, 0U, 0U, 0U);
  for(uint32_t i = 0U; i < sizeof(most); i++) {
    int32_t best = 0;
    capacitor[i] = 0U;
    for(uint32_t step = 0U; step <= most[i]; step++) {
      const uint32_t value = (i == 0U) ? step * 2U + 1U : step;
      setOutputCapacitor(i, value);
      const int32_t power = rom<int32_t>(Rom::getTonePower, readings, 10U);
      if(power > best) {
        best = power;
        capacitor[i] = static_cast<uint8_t>(value);
      }
    }
    setOutputCapacitor(i, capacitor[i]);
  }
  rom(Rom::stopTone, 1U);
}

// Measures the sender's IQ mismatch, or takes the last result, and has the baseband correct it.
void ram_rfcal_txiq(uint32_t* flags, int8_t* result, uint32_t gain, uint32_t tone, uint32_t attenuation, int32_t switched, uint32_t /*debug*/, uint32_t thorough) {
  if((*flags & transmitIqDone) == 0U) {
    const uint32_t gainSwitch = readAnalogField(clockPll, 0U, 0x10U, 0U, 0U);
    const uint32_t phaseSwitch = readAnalogField(clockPll, 0U, 0xfU, 6U, 6U);
    const uint32_t scale = readAnalogField(clockPll, 0U, 9U, 7U, 0U);
    int8_t offsets[2];
    int8_t mismatch[2];
    rom(Rom::pbusDebugMode);
    rom(Rom::receiveOff, 1U);
    ram_pbus_xpd_tx_on(gain & 0xfffU);
    set_txdc_pbus(gain, &offsets[0], 1);
    rom(Rom::enablePowerDetector, 0U);
    rom(Rom::enableTransmitClock, 1U);
    writeAnalogField(clockPll, 0U, 9U, 7U, 0U, 0U);
    writeAnalogField(clockPll, 0U, 0x10U, 2U, 2U, 1U);
    coverTransmitIq(attenuation, tone, &mismatch[0], switched, (thorough & 0xffU) != 0U);
    rom(Rom::stopTone, 1U);
    writeAnalogField(clockPll, 0U, 0x10U, 0U, 0U, gainSwitch);
    writeAnalogField(clockPll, 0U, 0xfU, 6U, 6U, phaseSwitch);
    writeAnalogField(clockPll, 0U, 9U, 7U, 0U, scale);
    writeAnalogField(clockPll, 0U, 0x10U, 2U, 2U, 0U);
    int32_t gainError = limited(mismatch[0], -gainMost, gainMost);
    const int32_t phaseError = limited(mismatch[1], -phaseMost, phaseMost);
    if(switched != 0 && gainSwitch != 0U) { gainError = -gainError; }
    rom(Rom::endOffsetCalibration);
    result[0] = static_cast<int8_t>(static_cast<uint32_t>(phaseError) & 0x3fU);
    result[1] = static_cast<int8_t>(static_cast<uint32_t>(gainError) & 0x1fU);
    *flags |= transmitIqDone;
  }
  setField(0x60009860U, 0x1fff0000U, (static_cast<uint32_t>(static_cast<uint8_t>(result[1])) << 24U) | (static_cast<uint32_t>(static_cast<int32_t>(result[0])) << 18U) | 0x30000U);
  setBits(0x60009a28U, 0x20U);
  setField(0x6000983cU, 0xfU, 2U);
  setField(0x60009864U, 0x1f1U, 1U);
}

// The receiver's IQ mismatch from the sums the baseband correlated over 2^shift samples. Both
// switches tell which way the mixer's paths are crossed.
void ram_rxiq_get_mis(uint32_t shift, uint32_t phaseSwitch, uint32_t gainSwitch, uint32_t phaseNow, uint32_t gainNow, int8_t* mismatch, uint32_t /*debug*/) {
  const uint32_t bits = (shift - 2U) & 31U;
  const auto sum = [bits](uint32_t address) -> int32_t { return static_cast<int32_t>(reg(address)) >> bits; };  // NOLINT(bugprone-signed-bitwise): rounds down
  const int32_t inPhase = sum(0x60000580U);
  const int32_t inPhase2 = sum(0x6000058cU);
  const int32_t quadrature2 = sum(0x60000588U);
  const int32_t quadrature = sum(0x60000584U);
  int64_t signalI = inPhase + inPhase2;
  int64_t signalQ = quadrature - quadrature2;
  int64_t imageI = inPhase - inPhase2;
  int64_t imageQ = quadrature2 + quadrature;
  if(((phaseSwitch ^ gainSwitch ^ phaseNow ^ gainNow) & 0xffU) != 0U) {
    std::swap(signalI, imageI);
    std::swap(signalQ, imageQ);
  }
  const int64_t power = std::max<int64_t>(signalI * signalI + signalQ * signalQ, 1);
  const int32_t gain = halfUp(static_cast<int8_t>((signalI * imageI - signalQ * imageQ) * 512 / power));
  const int32_t phase = halfUp(static_cast<int8_t>((signalQ * imageI + signalI * imageQ) * 512 / power));
  mismatch[0] = static_cast<int8_t>((gainNow == 0U) ? gain : -gain);
  mismatch[1] = static_cast<int8_t>((phaseNow == 0U) ? phase : -phase);
}

// Measures the receiver's IQ mismatch, corrects it and measures again what is left.
void ram_rxiq_cover_mg_mp(uint32_t shift, uint32_t phaseSwitch, uint32_t gainSwitch, uint32_t gain0, uint32_t phase0, int8_t* gain, int8_t* phase, uint32_t switched, uint32_t debug) {
  int32_t gainNow = 0;
  int32_t phaseNow = 0;
  uint8_t gainState = static_cast<uint8_t>(gain0);
  uint8_t phaseState = static_cast<uint8_t>(phase0);
  for(int32_t i = 0; i < 2; i++) {
    const int32_t square = squared(phaseNow);
    int8_t mismatch[2];
    gainNow = rom<int32_t>(Rom::setReceiveIq, signedByte(gainNow - square), &gainState, 1U, switched & 0xffU);
    phaseNow = rom<int32_t>(Rom::setReceiveIq, phaseNow, &phaseState, 0U, switched & 0xffU);
    rom(Rom::enableIqEstimate, 1U, (1U << (shift & 31U)) & 0xffffU);
    gainState = (gainState != gain0) ? 1U : 0U;
    phaseState = (phaseState != phase0) ? 1U : 0U;
    rom(Rom::getReceiveIqMismatch, shift, phaseSwitch, gainSwitch, static_cast<uint32_t>(phaseState), static_cast<uint32_t>(gainState), &mismatch[0], debug & 0xffU);
    gainNow = signedByte(mismatch[0] + gainNow + square);
    phaseNow = signedByte(phaseNow - mismatch[1]);
    rom(Rom::disableIqEstimate);
  }
  gainNow = limited(gainNow, -gainMost, gainMost);
  phaseNow = limited(phaseNow, -phaseMost, phaseMost);
  rom(Rom::setReceiveIq, gainNow, &gainState, 1U, switched & 0xffU);
  rom(Rom::setReceiveIq, phaseNow, &phaseState, 0U, switched & 0xffU);
  *gain = static_cast<int8_t>(gainNow);
  *phase = static_cast<int8_t>(phaseNow);
}

// Loops a tone back into the receiver to measure its IQ mismatch.
void ram_rfcal_rxiq(uint32_t shift, uint32_t tone, uint32_t attenuation, int8_t* result, int32_t switched, uint32_t debug) {
  const uint32_t gainSwitch = readAnalogField(clockPll, 0U, 0x10U, 0U, 0U);
  const uint32_t phaseSwitch = readAnalogField(clockPll, 0U, 0xfU, 6U, 6U);
  const uint32_t gain0 = readAnalogField(clockPll, 0U, 0x18U, 5U, 5U);
  const uint32_t phase0 = readAnalogField(clockPll, 0U, 0x18U, 3U, 3U);
  const uint32_t scale = readAnalogField(clockPll, 0U, 9U, 7U, 0U);
  uint8_t gainState = static_cast<uint8_t>(gainSwitch);
  uint8_t phaseState = static_cast<uint8_t>(phaseSwitch);
  rom(Rom::enableReceiveClock, 1U);
  if(switched != 0) { rom(Rom::findIqSwitches, &gainState, &phaseState); }
  writeAnalogField(clockPll, 0U, 0x10U, 2U, 2U, 1U);
  gainState = (gainState != gainSwitch) ? 1U : 0U;
  phaseState = (phaseState != phaseSwitch) ? 1U : 0U;
  writeAnalogField(clockPll, 0U, 0x18U, 7U, 7U, 1U);
  const uint32_t digital = rom<uint32_t>(Rom::setToneScale, attenuation);
  rom(Rom::startTone, 1U, tone, digital, 0U, 0U, 0U, 0U, 0U, 0U);
  rom(Rom::coverReceiveIq, shift, static_cast<uint32_t>(gainState), static_cast<uint32_t>(phaseState), gain0, phase0, &result[0], &result[1], switched, debug);
  rom(Rom::stopTone, 1U);
  writeAnalogField(clockPll, 0U, 0x10U, 0U, 0U, gainSwitch);
  writeAnalogField(clockPll, 0U, 0xfU, 6U, 6U, phaseSwitch);
  writeAnalogField(clockPll, 0U, 0x18U, 5U, 5U, gain0);
  writeAnalogField(clockPll, 0U, 0x18U, 3U, 3U, phase0);
  writeAnalogField(clockPll, 0U, 9U, 7U, 0U, scale);
  writeAnalogField(clockPll, 0U, 0x18U, 7U, 7U, 0U);
  writeAnalogField(clockPll, 0U, 0x10U, 2U, 2U, 0U);
  rom(Rom::enableReceiveClock, 0U);
}
}

#endif
