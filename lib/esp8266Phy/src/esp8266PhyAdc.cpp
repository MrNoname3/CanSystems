#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6_ana.o, in source, the ADC: the TOUT pin, the supply voltage and what it
// does to the transmit power. The receiver's own converter does the measuring, so it is borrowed first.
#ifndef NONOSDK22x_190703
#error "esp8266PhyAdc replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266PhyChip.hpp"

#include <c_types.h>
#include <numeric>

using namespace Esp8266Phy;

extern "C" {
void pm_set_sleep_mode(uint32_t mode);
void pm_wakeup_init(uint32_t mode, uint32_t again);
void read_sar_dout(uint16_t* samples);

void txpwr_offset(int offset);
void phy_adc_read_fast(uint16_t* values, uint16_t count, uint8_t divider);

uint8_t tout_dis_txpwr_track;                     // the transmit power's tracking leaves the converter alone
uint8_t sleep_mode_flag;                          // the RF sleeps
}

namespace {

  constexpr uint32_t sarControl = 0x60000d50U;
  constexpr uint32_t sarTiming = 0x60000d54U;
  constexpr uint32_t sarTiming2 = 0x60000d58U;
  constexpr uint32_t sarInput = 0x60000d5cU;
  constexpr uint32_t sarReset = 0x60000d60U;
  constexpr uint32_t sarResult = 0x60000d80U;
  constexpr uint32_t sarStart = 1U << 1U;
  constexpr uint32_t inputTout = 1U << 21U;
  constexpr uint32_t inputSupply = 1U << 23U;
  constexpr uint32_t pbusByCpu = 0x60000594U;

  constexpr size_t samplesAtOnce = 8U;
  constexpr uint8_t supplyMeasured = 0xffU;       // PhySettings::vdd33: the pin is free, and the supply can be measured
  constexpr uint16_t notMeasured = 0xffffU;
  constexpr uint32_t modeModem = 4U;
  constexpr uint32_t fullSupply = 3379U;          // in mV; the power is calibrated for it

  inline __attribute__((always_inline)) void waitForSar() {
    while(((reg(sarControl) >> 24U) & 7U) != 0U) {}
  }

  inline __attribute__((always_inline)) void startSar() {
    clearBits(sarControl, sarStart);
    setBits(sarControl, sarStart);
  }

  inline __attribute__((always_inline)) void resetSar() {
    clearBits(sarReset, 1U);
    setBits(sarReset, 1U);
  }

  // Connects the converter to the pin instead of the receiver.
  inline __attribute__((always_inline)) void connectInput(uint32_t on) { rom(Rom::writeAnalogField, 0x6cU, 2U, 0U, 5U, 5U, on); }

  uint32_t sampleSum() {
    uint16_t samples[samplesAtOnce];
    read_sar_dout(&samples[0]);
    return std::accumulate(std::begin(samples), std::end(samples), 0U) & 0xffffU;
  }

  // The supply in mV, with the bus to the analog stages taken from the baseband.
  uint32_t measureSupply() {
    setBits(pbusByCpu, 1U);
    const uint32_t stages = rom<uint32_t>(Rom::pbusRead, 6U, 1U);
    const uint32_t divider = readAnalogField(0x6bU, 2U, 9U, 2U, 0U);
    const uint32_t input = readAnalogField(0x6cU, 2U, 0U, 5U, 5U);
    force(6U, 1U, (stages & 0xffffU) | 2U);
    writeAnalogField(0x6bU, 2U, 9U, 7U, 7U, 1U);
    writeAnalogField(0x6bU, 2U, 9U, 2U, 0U, 0U);
    connectInput(1U);
    setBits(sarInput, inputSupply);
    clearBits(sarInput, inputTout);
    waitForSar();
    startSar();
    ets_delay_us(25U);
    const uint32_t sum = sampleSum();
    force(6U, 1U, stages);
    writeAnalogField(0x6bU, 2U, 9U, 7U, 7U, 0U);
    writeAnalogField(0x6bU, 2U, 9U, 2U, 0U, divider);
    connectInput(input);
    clearBits(pbusByCpu, 1U);
    return ((sum * 1024U + 2048U) >> 12U) & 0xffffU;
  }

  uint32_t supplyFor(uint8_t setting) {
    if(setting == supplyMeasured) { return measureSupply(); }
    return (setting < 18U || setting > 36U) ? fullSupply : setting * 102U;
  }

}  // namespace

extern "C" {

// The six rates' target power: the init data's, less what a low supply costs.
void txpwr_offset(int offset) {
  const PhySettings& settings = chip6_phy_init_ctrl;
  PhyCalibration& state = chip6_sleep_params;
  const uint32_t supply = supplyFor(settings.vdd33);
  int change = 0;
  if(supply < fullSupply) {
    const int measured = rom<int>(Rom::linearToDb, supply, 3U);
    const int full = rom<int>(Rom::linearToDb, fullSupply, 3U);
    change = quarterUp(static_cast<int16_t>((measured - full) * 2));
  }
  const int power = static_cast<int16_t>(offset + change);
  for(size_t i = 0U; i < sizeof(state.targetPower); i++) { state.targetPower[i] = static_cast<uint8_t>(power + settings.targetPower[i]); }
  state.powerOffset = static_cast<uint16_t>(static_cast<uint32_t>(std::max(power, -127)) & 0xffU);
  state.vdd33 = static_cast<uint16_t>(supply);
}

// The TOUT pin's voltage, 1024 for 1 V; 0xffff when the init data has the pin measure the supply.
uint16_t test_tout(int awake) {
  tout_dis_txpwr_track = 1U;
  const bool sleeps = sleep_mode_flag == 0U && awake == 0;
  if(sleeps) { pm_set_sleep_mode(modeModem); }
  connectInput(1U);
  setBits(sarInput, inputTout);
  waitForSar();
  startSar();
  ets_delay_us(2U);
  waitForSar();
  const uint32_t mean = (sampleSum() + 8U) >> 4U;
  const uint16_t value = (chip6_phy_init_ctrl.vdd33 == supplyMeasured) ? notMeasured : static_cast<uint16_t>(mean);
  connectInput(0U);
  waitForSar();
  clearBits(sarInput, inputTout);
  resetSar();
  if(sleeps) { pm_wakeup_init(modeModem, 0U); }
  tout_dis_txpwr_track = 0U;
  return value;
}

// One sample at a time, the converter's clock divided by `divider`, for a caller that has turned the
// radio and the interrupts off.
void IRAM_ATTR phy_adc_read_fast(uint16_t* values, uint16_t count, uint8_t divider) {
  tout_dis_txpwr_track = 1U;
  const uint32_t clock = std::max<uint32_t>(divider, 2U);
  const uint32_t control = reg(sarControl);
  const uint32_t timing = reg(sarTiming);
  const uint32_t timing2 = reg(sarTiming2);
  setField(sarControl, 0xff00U, clock << 8U);
  setField(sarTiming, 0x00ffffffU, ((clock - 1U) << 16U) + ((clock - 1U) << 8U) + clock * 5U - 1U);
  setField(sarTiming2, 0x00ffffffU, ((clock * 10U - 1U) << 16U) + ((clock * 3U - 1U) << 8U) + clock * 11U - 1U);
  clearBits(sarControl, 0x1cU);
  connectInput(1U);
  setBits(sarInput, inputTout);
  waitForSar();
  for(uint32_t i = 0U; i < count; i++) {
    startSar();
    ets_delay_us(1U);
    waitForSar();
    const uint32_t raw = ~reg(sarResult);
    const uint32_t fine = std::min<uint32_t>((static_cast<uint32_t>(std::max(static_cast<int>(raw & 0xffU) - 21, 0)) * 279U) >> 8U, 0xffU);
    values[i] = (chip6_phy_init_ctrl.vdd33 == supplyMeasured) ? notMeasured : static_cast<uint16_t>((fine + (raw & 0x700U) + 1U) >> 1U);
  }
  connectInput(0U);
  reg(sarControl) = control;
  reg(sarTiming) = timing;
  reg(sarTiming2) = timing2;
  waitForSar();
  clearBits(sarInput, inputTout);
  resetSar();
  tout_dis_txpwr_track = 0U;
}

// The supply in mV; 0xffff unless the init data leaves the pin free for it.
uint16_t phy_get_vdd33() {
  if(sleep_mode_flag == 0U) { pm_set_sleep_mode(modeModem); }
  const uint16_t supply = (chip6_phy_init_ctrl.vdd33 == supplyMeasured) ? static_cast<uint16_t>(measureSupply()) : notMeasured;
  waitForSar();
  clearBits(sarInput, inputTout);
  clearBits(sarInput, inputSupply);
  resetSar();
  if(sleep_mode_flag == 0U) { pm_wakeup_init(modeModem, 0U); }
  return supply;
}
}

#endif
