#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6_ana.o, in source, the RF: its start, the channel and its PLL, the bus to
// the analog stages, and the check of the calibration's results.
#ifndef NONOSDK22x_190703
#error "esp8266PhyChannel replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266PhyChip.hpp"

using namespace Esp8266Phy;

extern "C" {
void pm_set_sleep_mode(uint32_t mode);
void pm_wakeup_init(uint32_t mode, uint32_t again);
void phy_after_init_enrx();
uint32_t stop_dig_rx();
void start_dig_rx(uint32_t state);
void bbpll_cal(int thorough);
int phy_dig_spur_set(int channel, int frequency);
void phy_dig_spur_prot(int offset);
void chip_v6_set_chan_misc(uint32_t channel);

void chip_v6_rxmax_ext_ana(uint32_t level);
void chip_v6_set_chan(int channel);
void ram_pbus_set_rxgain(uint32_t gain);
void ram_pbus_debugmode();
void ram_chip_v6_rx_init();
void ram_ana_inf_gating_en(uint32_t on, uint32_t high, uint32_t low);
void ram_restart_cal();
void chip_v6_set_chan_offset(uint8_t channel, int offset);
void chip_v6_set_chan_wakeup_exit(uint32_t channel);
void chip_v6_rf_init(int channel, uint32_t argument);
void low_power_set(uint32_t on, uint32_t gain, int attenuation);
uint32_t phy_get_check_flag(int unused);

extern uint8_t chan14_mic_en;
extern uint8_t init_rf_no_cal;
}

namespace {

  constexpr uint32_t pll = 0x62U;                 // the analog block of the RF's PLL
  constexpr uint32_t clockPll = 0x77U;            // and of the baseband's
  constexpr uint32_t pbusControl = 0x600005c8U;
  constexpr uint32_t rfPower = 0x60000710U;
  constexpr uint32_t rfClock = 0x60000d40U;
  constexpr uint32_t rfClockHeld = 1U << 10U;
  constexpr uint32_t macWakeState = 0x3ff20c70U;
  constexpr uint32_t attenuationTable = 0x60000504U;
  constexpr uint32_t attenuationEntries = 24U;
  constexpr uint32_t clockFraction = 0xc6186U;
  constexpr uint32_t modeModem = 4U;

  uint8_t lastCapacitor;                          // the PLL's last one, to lock faster on the next channel

  void waitForPll() {
    constexpr uint32_t tries = 100U;
    for(uint32_t i = 0U; i < tries; i++) {
      ets_delay_us(20U);
      if(readAnalogField(pll, 1U, 7U, 7U, 7U) != 0U) { return; }
    }
  }

  // Tunes the PLL to the channel, `offset` / 1024 MHz beside it, and gives the frequency in MHz.
  uint32_t tunePll(uint32_t channel, int offset, bool wait) {
    const PhySettings& settings = chip6_phy_init_ctrl;
    setBits(pbusControl, 0xf00000U);
    rom(Rom::resetPll);
    uint32_t frequency = channelFrequency(channel);
    if((settings.channel14Own & 1U) != 0U && channel == 14U) { frequency = settings.channel14Frequency[0] | (static_cast<uint32_t>(settings.channel14Frequency[1]) << 8U); }
    const uint32_t divider = pllDivider(frequency, offset, settings.crystal);
    const uint8_t bytes[] = { static_cast<uint8_t>(divider >> 16U), static_cast<uint8_t>(divider >> 8U), static_cast<uint8_t>(divider) };
    rom(Rom::writePll, &bytes[0]);
    rom(Rom::restartCalibration);
    if(wait) { waitForPll(); }
    clearBits(pbusControl, 0xf00000U);
    return frequency;
  }

  // The capacitor code moves by half its 16 steps when the receiver has to bear a stronger signal.
  uint32_t receiveCapacitor(int value, bool strong) { return ((static_cast<uint32_t>(limited(value, 0, 15)) + (strong ? 8U : 0U)) & 0xfU) | 0x40U; }

  uint32_t moved(uint32_t value, uint32_t from, uint32_t to) { return ((value >> from) & 1U) << to; }

  // Collects a bit for each kind of result that is out of its range.
  struct Check {
    uint32_t flags = 0U;
    void within(int value, int low, int high, uint32_t bit) {
      if(value < low || value > high) { flags |= 1U << bit; }
    }
    // An IQ mismatch: 5 bits of gain and 6 of phase, both signed.
    void iq(uint32_t gain, uint32_t phase, uint32_t bit) {
      within((gain > 15U) ? static_cast<int>(gain) - 32 : static_cast<int>(gain), -13, 13, bit);
      within((phase > 31U) ? static_cast<int>(phase) - 64 : static_cast<int>(phase), -27, 27, bit);
    }
  };

}  // namespace

namespace Esp8266Phy {

  // Follows the access point's frequency, by phy_freq_offset / 1024 MHz, with both PLLs.
  void setChannel(uint32_t channel, bool wait) {
    const PhySettings& settings = chip6_phy_init_ctrl;
    const bool correct = (settings.frequencyCorrection & 1U) != 0U;
    int offset = correct ? limited(phy_freq_offset, -300, 300) : 0;
    if((settings.frequencyCorrection & 2U) != 0U) { offset = std::min(offset, 0); }
    chip6_sleep_params.channel = static_cast<uint8_t>(channel);
    writeAnalog(pll, 1U, 1U, (lastCapacitor == 0U) ? 0x60U : lastCapacitor);
    const uint32_t frequency = tunePll(channel, offset, wait);
    lastCapacitor = static_cast<uint8_t>(readAnalog(pll, 1U, 5U));
    const uint32_t chip = (reg(0x3ff00058U) >> 13U) & 7U;
    const uint32_t mode = reg(0x60009830U) & 7U;
    if(chip == 0U && mode == 0U) { reg(0x60000d00U) = 0x01041d77U; }
    if(correct) {
      writeAnalog(clockPll, 0U, 4U, (clockFraction + static_cast<uint32_t>(offset / 3)) & 0xffU);
      writeAnalogField(clockPll, 0U, 0x1cU, 6U, 6U, 1U);
      writeAnalogField(clockPll, 0U, 0x1cU, 5U, 5U, 1U);
      ets_delay_us(5U);
    }
    reg(0x60009b14U) = (reg(0x60009b14U) & 0x1fffU) | (carrierRatio(channel) << 17U) | 0x6000U;
    phy_dig_spur_prot(phy_dig_spur_set(static_cast<int>(channel), static_cast<int>(frequency)));
  }

}  // namespace Esp8266Phy

extern "C" {

// The gain's bits lie scattered over the receiver's stages, some of them in the reverse order.
void ram_pbus_set_rxgain(uint32_t gain) {
  const uint32_t mixer = rom<uint32_t>(Rom::pbusRead, 3U, 2U);
  const uint32_t baseband = rom<uint32_t>(Rom::pbusRead, 2U, 1U);
  force(3U, 1U, moved(gain, 9U, 0U) | moved(gain, 8U, 1U) | moved(gain, 7U, 2U) | moved(gain, 6U, 3U) | moved(gain, 5U, 4U) | moved(gain, 4U, 5U) | moved(gain, 3U, 6U));
  force(3U, 2U, (mixer & 0x1c7U) | ((gain & 7U) << 3U));
  force(2U, 1U, (baseband & 0x185U) | (((gain >> 11U) & 0xfU) << 3U) | moved(gain, 10U, 1U));
}

// Takes the bus to the analog stages from the baseband, once a frame being sent is out.
void ram_pbus_debugmode() {
  if((reg(0x60000594U) & 1U) == 0U && (reg(macWakeState) & 2U) != 0U) {
    rom(Rom::disableMacTransmit);
    ets_delay_us(5U);
    do {
      while((~rom<uint32_t>(Rom::pbusRead, 2U, 1U) & 0x184U) != 0U) {}
    } while((~rom<uint32_t>(Rom::pbusRead, 3U, 2U) & 6U) != 0U);
  }
  setBits(0x60009b08U, 0x08000000U);
  setBits(0x60000594U, 1U);
  if((reg(macWakeState) & 2U) != 0U) {
    while((reg(0x600005a0U) & 0x40000000U) == 0U) {}
  }
}

void ram_pbus_xpd_tx_on(uint32_t gain) {
  force(2U, 1U, 0x81U);
  force(7U, 1U, gain >> 5U);
  force(0U, 1U, gain & 0x1fU);
  force(1U, 1U, 0x7fU);
  force(6U, 1U, 0x7fU);
}

// Tunes the receiver's input from the PLL's capacitor, which follows the frequency and the chip.
void chip_v6_rxmax_ext_ana(uint32_t level) {
  const int capacitor = static_cast<int>(readAnalogField(pll, 1U, 5U, 7U, 0U));
  writeAnalog(0x64U, 0U, 4U, receiveCapacitor((capacitor * 24 - 340) / 227, level > 2U));
  writeAnalog(0x64U, 0U, 7U, receiveCapacitor((capacitor * 23 + 29) / 207, level > 1U));
  writeAnalog(0x61U, 1U, 5U, (level == 0U) ? 0xe0U : 0xefU);
}

void ram_chip_v6_rx_init() {
  writeAnalog(0x61U, 1U, 8U, 0x11U);
  chip_v6_rxmax_ext_ana(rxmax_ext_level);
}

void set_txcap_reg(const uint8_t* capacitor) {
  writeAnalog(0x6bU, 2U, 1U, capacitor[0] | 0x40U);
  writeAnalog(0x6bU, 2U, 2U, capacitor[1] | (static_cast<uint32_t>(capacitor[2]) << 4U));
}

// Lets the baseband's PLL divide by a fraction, given as two halves of 20 bits, or by a whole number.
void ram_ana_inf_gating_en(uint32_t on, uint32_t high, uint32_t low) {
  if(on != 0U) {
    writeAnalogField(clockPll, 0U, 0x1cU, 0U, 0U, 0U);
    for(const uint8_t step : { 0x28U, 0x38U, 0x18U, 0x38U }) { writeAnalog(clockPll, 0U, 0x1aU, step); }
    writeAnalog(clockPll, 0U, 0U, (high >> 12U) & 0xffU);
    writeAnalog(clockPll, 0U, 1U, (high >> 4U) & 0xffU);
    writeAnalog(clockPll, 0U, 4U, low & 0xffU);
    writeAnalog(clockPll, 0U, 3U, (low >> 8U) & 0xffU);
    writeAnalog(clockPll, 0U, 2U, (high & 0xfU) | (((low >> 16U) & 0xfU) << 4U));
  }
  const uint32_t whole = ((on & 1U) == 0U) ? 1U : 0U;
  writeAnalogField(clockPll, 0U, 0xfU, 3U, 3U, whole);
  writeAnalogField(clockPll, 0U, 0x18U, 0U, 0U, whole);
  writeAnalogField(clockPll, 0U, 0x1cU, 0U, 0U, on);
}

void ram_restart_cal() {
  writeAnalogField(pll, 1U, 0U, 6U, 6U, 1U);
  writeAnalogField(pll, 1U, 0U, 5U, 5U, 0U);
  writeAnalogField(pll, 1U, 0U, 5U, 5U, 1U);
  writeAnalogField(pll, 1U, 0U, 6U, 6U, 0U);
}

void chip_v6_set_chan(int channel) {
  const bool started = (chip6_sleep_params.flags & PhyCalibration::started) != 0U;
  uint32_t receiving = 0U;
  if(started) {
    pm_set_sleep_mode(modeModem);
  } else {
    receiving = stop_dig_rx();
  }
  setChannel(static_cast<uint32_t>(channel), true);
  chip_v6_set_chan_misc(static_cast<uint32_t>(channel));
  bbpll_cal(0);
  if(started) {
    pm_wakeup_init(modeModem, 0U);
    phy_after_init_enrx();
  } else {
    start_dig_rx(receiving);
  }
  clearBits(0x60000d60U, 1U);
  setBits(0x60000d60U, 1U);
  if(chip6_phy_init_ctrl.clearTimer == 2U) { reg(0x3ff20400U) = 0x55555555U; }
  if(chan14_mic_en != 0U) { chan14_mic_cfg((channel == 14) ? 1 : 0); }
}

// Sets the channel again when the access point's frequency has moved; the init data can fix the
// offset or add its own.
void chip_v6_set_chan_offset(uint8_t channel, int offset) {
  const PhySettings& settings = chip6_phy_init_ctrl;
  const int own = settings.frequencyOffset * 8;
  if((settings.frequencyCorrection & 4U) != 0U) {
    phy_freq_offset = static_cast<int16_t>(own);
    return;
  }
  const int16_t wanted = static_cast<int16_t>(offset + (((settings.frequencyCorrection & 8U) != 0U) ? own : 0));
  if(phy_freq_offset == wanted) { return; }
  phy_freq_offset = wanted;
  chip_v6_set_chan(channel);
}

// Ends the channel change chip_v6_rf_init started on a wake, once the PLL has locked.
void chip_v6_set_chan_wakeup_exit(uint32_t channel) {
  const PhyCalibration& state = chip6_sleep_params;
  int8_t attenuation[8];
  set_txcap_reg(&state.channelCapacitor[channel - 1U][0]);
  tx_atten_set_interp(channel & 0xffU, &attenuation[0]);
  waitForPll();
  chip_v6_rxmax_ext(rxmax_ext_level);
  rom(Rom::setNoiseFloor, static_cast<int>(state.noiseFloor));
  clearBits(rfClock, rfClockHeld);
}

void chip_v6_rf_init(int /*channel*/, uint32_t /*argument*/) {
  const PhyCalibration& state = chip6_sleep_params;
  setBits(0x3ff00018U, 0xffff0000U);
  clearBits(0x600005e8U, 0x08000000U);
  setBits(rfPower, 0x02000000U);
  writeAnalog(0x6aU, 2U, 0U, 0x27U);
  if(init_rf_no_cal != 0U) { setField(0x600005e8U, 0x01800000U, 0x00800000U); }
  setBits(rfPower, 0x30000000U);
  setField(0x600005a0U, 0x1f000000U, 0x1c000000U);
  setField(0x60000598U, 0x30000000U, 0x10000000U);
  clearBits(macWakeState, 2U);
  ets_delay_us(2U);
  rom(Rom::pbusDebugMode);
  force(2U, 1U, 0x81U);
  setBits(rfPower, 0x0c000000U);
  rom(Rom::transmitOff);
  writeAnalog(0x6aU, 2U, 0U, 0x24U);
  writeAnalog(0x6aU, 2U, 0U, 0x25U);
  rom(Rom::pbusWorkMode);
  clearBits(rfClock, 0x600U);
  writeAnalog(pll, 1U, 0U, 0x28U);
  if((state.flags & PhyCalibration::waking) == 0U) {
    chip_v6_set_chan(1);
  } else {
    setBits(rfClock, rfClockHeld);
    setChannel(state.channel, false);
  }
  rom(Rom::initTransmit);
  writeAnalog(0x6bU, 2U, 1U, 0x48U);
  rom(Rom::initReceive);
  writeAnalog(0x6cU, 2U, 0U, 0x15U);
  rom(Rom::initSar);
  writeAnalog(clockPll, 0U, 0x1aU, 8U);
  writeAnalog(clockPll, 0U, 0x1aU, 0x38U);
  writeAnalog(0x67U, 4U, 4U, 0x93U);
  writeAnalog(0x6aU, 2U, 0U, 0x29U);
}

// Low power mode: every rate at the one `gain`, the attenuation moved from the last call's to this one's.
void low_power_set(uint32_t on, uint32_t gain, int attenuation) {
  if(on == 0U) { return; }
  int8_t& change = chip6_sleep_params.attenuationChange;
  for(uint32_t i = 0U; i < attenuationEntries; i++) {
    const uint32_t entry = reg(attenuationTable + i * 4U);
    reg(attenuationTable + i * 4U) = (gain << 13U) | (entry & 0xfffe1f00U) | ((entry - static_cast<uint32_t>(attenuation - change)) & 0xffU);
  }
  change = static_cast<int8_t>(attenuation);
}

// What the calibration measured out of its usual range, a bit for each kind, and above bit 15 how far
// the power has been moved since, in eighths.
uint32_t phy_get_check_flag(int /*unused*/) {
  const PhyCalibration& state = chip6_sleep_params;
  Check check;
  for(const int16_t backoff : state.powerBackoff) { check.within(backoff, 0, 12, 0U); }
  if(state.gain == 0x3e4U || state.gain == 0xff4U) {
    for(const int8_t (&channel)[6] : state.attenuation) { check.within(channel[5], 12, 60, 1U); }
  }
  check.iq(static_cast<uint8_t>(state.transmitIq[1]), static_cast<uint8_t>(state.transmitIq[0]), 2U);
  for(const uint16_t iq : state.receiveIq) { check.iq((static_cast<uint32_t>(iq) >> 6U) & 0x1fU, iq & 0x3fU, 3U); }
  for(const uint16_t offsets : state.transmitDc) {
    check.within(offsets & 0xff, 3, 124, 4U);
    check.within(offsets >> 8U, 3, 124, 4U);
  }
  return (static_cast<uint32_t>(state.powerChange / 8) << 16U) | check.flags;
}
}

#endif
