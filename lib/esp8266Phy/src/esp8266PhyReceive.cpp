#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6.o, in source, the receiving part: the gain table with its DC and IQ
// calibration, the noise floor, the spur filters and the receiver's sensitivity.
#ifndef NONOSDK22x_190703
#error "esp8266PhyReceive replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266PhyApi.hpp"
#include "esp8266PhyChip.hpp"

using namespace Esp8266Phy;

extern "C" {
uint8_t phy_rx_gain_dc_flag;
uint32_t* phy_rx_gain_dc_table;                   // 64 words of gains, 60 of DC offsets and a checksum
uint8_t rxmax_ext_level;
}

namespace {

  constexpr uint32_t macClock = 0x3ff20c00U;
  constexpr uint32_t macWakeState = 0x3ff20c70U;
  constexpr uint32_t noiseControl = 0x60009b60U;
  constexpr uint32_t noiseLevel = 0x60009b64U;
  constexpr uint32_t noiseRunning = 1U << 1U;
  constexpr uint32_t radioReset = 0x60009a34U;
  constexpr uint32_t gainMemory = 0x60009e00U;
  constexpr uint32_t gainMemoryPart = 0x60009a68U;
  constexpr uint32_t pbusControl = 0x600005c8U;
  constexpr uint32_t iqControl = 0x60000590U;
  constexpr uint32_t iqBypass = 1U << 4U;

  constexpr size_t dcEntries = 30U;
  constexpr size_t gainWords = 64U;
  constexpr int32_t noiseLowest = -392;           // in 0.25 dBm
  constexpr int32_t noiseHighest = -340;
  constexpr uint8_t noiseTries = 10U;

  // The DC offsets of one gain: 9 bits of I and Q for each of the two amplifiers.
  struct DcOffset {
    uint32_t first;
    uint32_t second;
  };

  uint8_t lastGain = 0x55U;                       // the gain table's last entry
  uint8_t noiseWaits;                             // calls a running noise measurement has been waited for

  // The bit resets the receiver while it is set.
  void pulse(uint32_t address) {
    setBits(address, 1U);
    clearBits(address, 1U);
  }

  // Resets the receiver while the lower field of its register changes.
  void resetReceiver(uint32_t field) {
    setField(radioReset, 0x3ffU, field | 1U);
    clearBits(radioReset, 1U);
  }

  uint32_t enabledStages(uint32_t bits) { return static_cast<uint32_t>(__builtin_popcount(bits & 0x7fU)); }

  size_t dcEntry(uint32_t stages, uint32_t fine) {
    const uint32_t entry = std::min<uint32_t>(stages, 4U) * 6U + fine;
    return std::min<uint32_t>(entry, dcEntries - 1U);
  }

  void setDcOffset(uint32_t basebandGain, uint32_t fineGain, const DcOffset* offsets) {
    const DcOffset offset = offsets[dcEntry(enabledStages(basebandGain), (fineGain >> 3U) & 7U)];
    force(4U, 1U, (offset.first >> 9U) & 0x1ffU);
    force(5U, 1U, (offset.second >> 9U) & 0x1ffU);
    force(4U, 2U, offset.first & 0x1ffU);
    force(5U, 2U, offset.second & 0x1ffU);
  }

  // Sends a tone from the transmitter to the receiver at five gains and measures how far I and Q
  // are apart.
  void calibrateReceiveIq(uint16_t* result, const DcOffset* offsets) {
    static constexpr uint8_t basebandGains[] = { 0U, 0x40U, 0x60U, 0x70U, 0x78U };
    static constexpr int8_t attenuations[] = { 0, 0, 15, 40, 65 };
    constexpr uint32_t toneFrequency = 8U;
    constexpr int32_t tooStrong = 0x800001;
    clearBits(iqControl, iqBypass);
    writeAnalogField(0x77U, 0U, 0x12U, 7U, 0U, 0U);
    writeAnalogField(0x77U, 0U, 9U, 7U, 0U, 0U);
    for(uint32_t i = 0U; i < 5U; i++) {
      const uint32_t transmitGain = (i == 0U) ? 8U : 0U;
      int8_t toneOffset[2];
      rom(Rom::transmitOnLowGain, transmitGain);
      if(i < 2U) { rom(Rom::calibrateToneOffset, 0U, transmitGain, 500U, 12U, &toneOffset[0]); }
      rom(Rom::setLoopbackGain, 0U, 0x104U, static_cast<uint32_t>(basebandGains[i]), 0x16U);
      setDcOffset(basebandGains[i], 0x16U, offsets);
      rom(Rom::enableReceiveClock, 1U);

      int8_t attenuation = attenuations[i];
      for(int32_t n = 0; n < 2; n++) {
        rom(Rom::startTone, 1U, toneFrequency, static_cast<int32_t>(attenuation), 0U, 0U, 0U, 0U, 0U, 0U);
        rom(Rom::enableIqEstimate, 1U, 0x400U);
        const int32_t power = static_cast<int32_t>(reg(0x600005e4U));
        rom(Rom::disableIqEstimate);
        if(power < tooStrong) { break; }
        attenuation = static_cast<int8_t>(attenuation + 24);
      }
      rom(Rom::stopTone, 1U);

      // Two results in a row that agree, or the mean of four.
      int8_t mismatch[2] = {};
      int32_t last[2] = {};
      int32_t sum[2] = {};
      int32_t found[2] = {};
      bool agree = false;
      for(uint32_t n = 0U; n < 4U && !agree; n++) {
        ram_rfcal_rxiq(13U, toneFrequency, attenuation, &mismatch[0], 0U, 0U);
        agree = n != 0U && abs(last[0] - mismatch[0]) < 2 && abs(last[1] - mismatch[1]) < 2;
        for(uint32_t k = 0U; k < 2U; k++) {
          const int32_t value = signedByte(mismatch[k]);
          found[k] = halfUp(value + last[k]);
          last[k] = value;
          sum[k] += value;
        }
      }
      if(!agree) {
        found[0] = quarterUp(sum[0]);
        found[1] = quarterUp(sum[1]);
      }
      const uint32_t amplitude = static_cast<uint32_t>(limited(signedByte(found[0]), -15, 15));
      const uint32_t phase = static_cast<uint32_t>(limited(signedByte(found[1]), -31, 31));
      result[i] = static_cast<uint16_t>((phase & 0x3fU) | ((amplitude & 0x1fU) << 6U));
    }
    setBits(iqControl, iqBypass);
  }

  uint32_t gainAt(const uint32_t* gains, uint32_t index) { return gains[index >> 1U] >> ((index & 1U) * 16U); }

  // As in the SDK, the step after the last one is the first receiveLevel, which follows in the settings.
  int32_t nextStep(const int8_t (&steps)[15], size_t step) { return (step + 1U < std::size(steps)) ? steps[step + 1U] : chip6_phy_init_ctrl.receiveLevel[0]; }

  // The hardware's gain table, two 15-bit entries a word: an RF gain out of `rfGains`, moved on by
  // `steps`, the baseband amplifier's stages and its fine gain.
  void makeGainTable(uint32_t* gains, const int8_t (&steps)[15]) {
    static constexpr uint16_t rfGains[16] = { 0x0000U, 0x0400U, 0x2000U, 0x2400U, 0x2800U, 0x2c00U, 0x3000U, 0x3400U, 0x4000U, 0x6000U, 0x6400U, 0x6800U, 0x7000U, 0x7400U, 0x7800U, 0x7c00U };
    constexpr int32_t entries = 127;
    int32_t base = 0;
    size_t step = 0U;
    for(int32_t i = 0; i < entries; i++) {
      int32_t rest = signedByte(i - base);
      while(step < std::size(steps) && steps[step] <= rest && (steps[step] != 0 || rest >= nextStep(steps, step))) {
        base += static_cast<uint8_t>(steps[step]);
        step = static_cast<uint8_t>(step + 1U);
        rest = signedByte(i - base);
      }
      const uint32_t stages = (rest < 24) ? ((1U << (static_cast<uint32_t>(rest / 6) & 31U)) - 1U) : 15U;
      const int32_t fine = std::min((rest < 24) ? (rest % 6) : (rest - 24), 5);
      const uint32_t gain = (static_cast<uint32_t>(fine) & 0xffffU) + (stages & 0xffffU) * 8U + rfGains[step];
      uint32_t& word = gains[static_cast<size_t>(i) >> 1U];
      word = ((static_cast<uint32_t>(i) & 1U) == 0U) ? gain : (word + (gain << 16U));
      if(stages == 15U && fine == 5) {
        lastGain = static_cast<uint8_t>(i);
        return;
      }
    }
  }

  uint32_t packed(int16_t high, int16_t low) { return ((static_cast<uint32_t>(high) & 0x1ffU) << 9U) | (static_cast<uint32_t>(low) & 0x1ffU); }

  // Measures the DC offset for the entries the gains use: every second one of the first 24.
  void calibrateDcOffsets(DcOffset* offsets, const uint32_t* gains, uint32_t count) {
    uint32_t done = 0U;
    for(uint32_t i = 0U; i < count; i++) {
      const uint32_t gain = gainAt(gains, i);
      const size_t entry = dcEntry(enabledStages(gain >> 3U), gain & 7U);
      if(((done >> entry) & 1U) != 0U) { continue; }
      if(entry >= 24U) {
        offsets[entry] = offsets[entry - 6U];
      } else if((entry & 1U) != 0U) {
        offsets[entry] = offsets[entry - 1U];
      } else {
        int16_t measured[4];
        ram_pbus_set_rxgain(gain & 0xfffU);
        rom(Rom::calibrateDcOffset, 4000U, &measured[0], 10U, 0U, 0U);
        offsets[entry] = { packed(measured[0], measured[2]), packed(measured[1], measured[3]) };
      }
      done |= 1U << entry;
    }
  }

  // Calibrates the receiver unless that is done, and fills the hardware's gain memory.
  void setReceiveGains(PhyCalibration& state, DcOffset* offsets, const uint32_t* gains, uint32_t count) {
    if(rx_table_renew_en != 0U || (state.flags & PhyCalibration::receiveGainDone) == 0U) {
      setBits(pbusControl, 0x30000U);
      reg(gainMemoryPart) = 0x1e0U;
      rom(Rom::pbusDebugMode);
      const uint32_t saved = readAnalogField(0x77U, 0U, 0x12U, 7U, 0U);
      const uint32_t saved2 = readAnalogField(0x77U, 0U, 0x18U, 5U, 5U);
      writeAnalogField(0x77U, 0U, 0x18U, 5U, 5U, 0U);
      writeAnalogField(0x77U, 0U, 0x12U, 7U, 0U, 0U);
      calibrateDcOffsets(offsets, gains, count);
      if((state.flags & PhyCalibration::receiveGainDone) == 0U) { calibrateReceiveIq(&state.receiveIq[0], offsets); }
      clearBits(pbusControl, 0x30000U);
      writeAnalogField(0x77U, 0U, 0x18U, 5U, 5U, saved2);
      writeAnalogField(0x77U, 0U, 0x12U, 7U, 0U, saved);
      rom(Rom::transmitOff);
      rom(Rom::receiveOn);
      rom(Rom::pbusWorkMode);
      state.flags |= PhyCalibration::receiveGainDone;
    }
    for(uint32_t i = 0U; i < count; i++) {
      const uint32_t gain = gainAt(gains, i);
      const uint32_t stages = enabledStages(gain >> 3U);
      const DcOffset offset = offsets[dcEntry(stages, gain & 7U)];
      reg(gainMemoryPart) = 0x1eU;
      reg(gainMemory + i * 4U) = (gain << 17U) | (((offset.first >> 9U) & 0x1ffU) << 8U) | ((offset.first >> 1U) & 0xffU);
      const uint32_t iq = state.receiveIq[std::min<uint32_t>(stages, 4U)];
      reg(gainMemoryPart) = 0x1e0U;
      reg(gainMemory + i * 4U) = (((offset.second >> 9U) & 0x1ffU) << 22U) + (offset.first << 31U) + ((iq & 0x7ffU) << 2U) + ((offset.second & 0x1ffU) << 13U);
    }
  }

  // Moves the mean three quarters of the way down, 3 dB at the most, but only a quarter up.
  int16_t noiseMean(int32_t mean, int32_t noise) {
    if(mean < noise) { return static_cast<int16_t>((noise + mean * 3 - 2) / 4); }
    if(noise < mean - 16) { return static_cast<int16_t>(mean - 12); }
    return static_cast<int16_t>((noise < mean) ? ((mean + noise * 3 - 2) / 4) : mean);
  }

  int32_t limitedNoise(int32_t noise) { return limited(noise, noiseLowest, noiseHighest); }

  // One measurement; false when it does not end within `timeout` microseconds of `start`.
  bool measureNoise(uint32_t delay, uint32_t start, uint32_t timeout) {
    while((reg(noiseControl) & noiseRunning) != 0U) {
      if(reg(macClock) - start > timeout) { return false; }
    }
    ets_delay_us(delay);
    rom(Rom::startNoiseFloor, 1U);
    do {
      if((reg(noiseControl) & noiseRunning) == 0U) { return true; }
    } while(reg(macClock) - start <= timeout);
    return false;
  }

  // The nearest multiple of frequency / divider MHz within 10 MHz of the channel, as its distance
  // in 0.1 MHz; 0 when there is none.
  int32_t spurDistance(int32_t channel, uint32_t frequency, uint32_t divider) {
    if(divider == 0U || frequency == 0U) { return 0; }
    const int32_t scaled = static_cast<int32_t>(divider * (static_cast<uint32_t>(channel) & 0xffffU));
    const int32_t range = static_cast<int32_t>(divider * 10U);
    const int32_t modulus = static_cast<int32_t>(frequency);
    const int32_t rest = scaled % modulus;
    int32_t multiple = scaled / modulus;
    if(rest >= range) {
      if(modulus - rest >= range) { return 0; }
      multiple++;
    }
    const float period = static_cast<float>(modulus) / static_cast<float>(divider);
    return channel * -10 + static_cast<int32_t>(static_cast<float>(multiple) * period * 10.0F);
  }

  bool onChannel(uint32_t channels, int32_t channel) { return ((channels >> (static_cast<uint32_t>(channel - 1) & 31U)) & 1U) != 0U; }

  uint32_t carriersFor(bool lower, bool upper) {
    if(lower) { return 1U; }
    return upper ? 2U : 3U;
  }

  // A mask of 128 carriers over four registers; two bits each, so the pattern goes up by twice the position.
  void setCarrierMask(int32_t position, uint32_t pattern, uint32_t upper, uint32_t lower, uint32_t below, uint32_t lowest) {
    const uint32_t shift = static_cast<uint32_t>(position * 2);
    reg(upper) = (position < 16) ? 0U : (pattern << ((shift - 32U) & 31U));
    if(position > 0 && position < 16) {
      reg(lower) = pattern << ((shift - 2U) & 31U);
    } else {
      reg(lower) = (position == 0) ? (pattern >> 2U) : 0U;
    }
    reg(below) = (position < -15 || position > -1) ? 0U : (pattern << ((shift + 30U) & 31U));
    reg(lowest) = (position < -30 || position > -16) ? 0U : (pattern << ((shift + 60U) & 31U));
  }

  // The value set for channels 1, 6 and 11, at `channel`.
  int32_t levelAt(int32_t channel, const int8_t (&levels)[3]) {
    if(channel < 7) { return levels[0] + ((channel - 1) * (levels[1] - levels[0])) / 5; }
    return levels[1] + ((levels[2] - levels[1]) * (channel - ((channel < 14) ? 6 : 2))) / 5;
  }

}  // namespace

extern "C" {
// Which filter 802.11b is received and sent through: 1 is channel 14's, 2 the others'.
void dig_11b_filt_sel(int32_t filter) {
  constexpr uint32_t filters = 0x60009c04U;
  clearBits(filters, 0x3010U);
  if(filter == 1) {
    setBits(filters, 0x10U);
  } else if(filter == 2) {
    setBits(filters, 0x1000U);
  } else if(filter == 3) {
    setBits(filters, 0x2000U);
  }
}

void start_dig_rx(uint32_t saved) {
  clearBits(0x60009b08U, 1U << 27U);
  pulse(noiseControl);
  reg(0x60009a2cU) = saved;
}

uint32_t stop_dig_rx() {
  const uint32_t saved = reg(0x60009a2cU);
  setBits(0x60009b08U, 1U << 27U);
  clearBits(0x60009a2cU, 1U << 19U);
  return saved;
}

void phy_after_init_enrx() {
  clearBits(0x600005e8U, 3U << 23U);
  ets_delay_us(5U);
  resetReceiver(0xf0U);
  ets_delay_us(5U);
}

int32_t ram_get_noisefloor() { return static_cast<int16_t>((((reg(noiseLevel) >> 20U) + 1U) >> 1U) - 0x800U); }

int32_t get_noisefloor_sat() { return limitedNoise(rom<int32_t>(Rom::getNoiseFloor)); }

void ram_set_noise_floor(int32_t noise) {
  const uint32_t level = static_cast<uint32_t>((noise + 1) / 2) + 0x200U;
  clearBits(noiseControl, noiseRunning);
  setField(noiseLevel, 0x1ffU, level & 0x1ffU);
  setField(noiseControl, 0x28000U, noiseRunning);
}

void ram_start_noisefloor(uint32_t samples) {
  if((reg(noiseControl) & noiseRunning) != 0U) { return; }
  setField(noiseLevel, 0xfffU, ((samples & 7U) << 9U) | 0x1a0U);
  setBits(noiseControl, 0x28000U | noiseRunning);
}

int32_t read_hw_noisefloor() { return static_cast<int16_t>(((reg(0x60009824U) & 0xfffU) - 0xfffU) >> 1U); }

// Follows the noise floor: takes the last measurement into the mean and starts the next one.
void noise_check_loop(uint32_t samples, int32_t apply) {
  setField(noiseLevel, 0xe00U, 0x200U);
  if(((reg(noiseControl) >> 15U) & 5U) == 5U) {
    int32_t noise = -336;                         // what a measurement that does not end counts as
    if((reg(noiseControl) & noiseRunning) == 0U) {
      if(noiseWaits < noiseTries) { noise = rom<int32_t>(Rom::getNoiseFloor); }
    } else if(noiseWaits < noiseTries) {
      noiseWaits++;
      saveCalibrationChanges();
      return;
    }
    if(noise > -404) {
      PhyCalibration& state = chip6_sleep_params;
      if(noiseWaits < noiseTries) { noise = limitedNoise(noise); }
      state.noiseAverage = noiseMean(state.noiseAverage, noise);
      if(state.noiseFloor + 8 < state.noiseAverage || state.noiseAverage < state.noiseFloor - 8) {
        state.noiseFloor = state.noiseAverage;
        if(apply != 0) { rom(Rom::setNoiseFloor, static_cast<int32_t>(state.noiseFloor)); }
      }
    }
    rom(Rom::startNoiseFloor, samples);
    noiseWaits = 0U;
  } else {
    rom(Rom::startNoiseFloor, samples);
  }
  saveCalibrationChanges();
}

// Compensates the receiver's sensitivity for the channel at the level chip_v6_rxmax_ext takes.
void chip_v6_set_chan_rx_cmp(int32_t channel, int32_t level) {
  static constexpr int8_t none[3] = {};
  static constexpr int8_t lower[3] = { -6, -6, -6 };
  const PhySettings& settings = chip6_phy_init_ctrl;
  const int32_t base = levelAt(channel, settings.receiveLevel);
  int32_t extra = 0;
  if(level == 1) {
    extra = levelAt(channel, lower);
  } else if(level == 2) {
    extra = levelAt(channel, settings.receiveLevel2);
  } else if(level == 3) {
    extra = levelAt(channel, settings.receiveLevel3);
  } else {
    extra = levelAt(channel, none);
  }
  setField(0x60009d68U, 0xffU << 10U, (static_cast<uint32_t>(base + extra) & 0xffU) << 10U);
  pulse(radioReset);
}

void chip_v6_rxmax_ext_dig(int32_t level) {
  if(level == 0) {
    setBits(iqControl, iqBypass);
  } else {
    clearBits(iqControl, iqBypass);
  }
  chip_v6_set_chan_rx_cmp(chip6_sleep_params.channel, static_cast<int8_t>(level));
}

void chip_v6_rxmax_ext(int32_t level) {
  chip_v6_rxmax_ext_ana(level);
  chip_v6_rxmax_ext_dig(level);
}

// Points the notch filter at the strongest spur in the channel, whose frequency is in MHz: a harmonic
// of a clock the settings name, a fixed frequency, or a harmonic of the crystal.
int32_t phy_dig_spur_set(int32_t channel, int32_t frequency) {
  const PhySettings& settings = chip6_phy_init_ctrl;
  int32_t crystal = 40;
  if(settings.crystal == 1U) {
    crystal = 26;
  } else if(settings.crystal == 2U) {
    crystal = 24;
  }
  int32_t crystalSpur = 0;
  const int32_t rest = frequency % crystal;
  if(rest < 10) {
    crystalSpur = (frequency / crystal * crystal - frequency) * 10;
  } else if(crystal - rest < 10) {
    crystalSpur = ((frequency / crystal + 1) * crystal - frequency) * 10;
  }

  const int32_t first = spurDistance(frequency, static_cast<uint32_t>(settings.spurFrequencyHigh) << 8U | settings.spurFrequency, settings.spurDivider);
  const int32_t second = spurDistance(frequency, static_cast<uint32_t>(settings.spurFrequency2High) << 8U | settings.spurFrequency2, settings.spurDivider2);
  const int32_t third = frequency * -10 + settings.spurFrequency3 + 24000;
  const int32_t fourth = frequency * -10 + settings.spurFrequency4 + 24000;
  int32_t spur = crystalSpur;
  if(onChannel(settings.spurChannels, channel) && first != 0) {
    spur = first;
  } else if(onChannel(settings.spurChannels2, channel) && second != 0) {
    spur = second;
  } else if(third != 0 && abs(third) < 100) {
    spur = third;
  } else if(fourth != 0 && abs(fourth) < 100) {
    spur = fourth;
  }

  const double position = static_cast<double>(spur);
  const uint32_t coarse = static_cast<uint32_t>(static_cast<int32_t>(position * 51.2 / 10.0));
  const uint32_t fine = static_cast<uint32_t>(static_cast<int32_t>(position * 52428.8 / 10.0));
  setField(0x600098a0U, 0x3fffffffU, ((coarse & 0x3ffU) << 20U) | (fine & 0xfffffU));
  return spur;
}

// Leaves the one or two carriers `spur`, in 0.1 MHz, falls on out of the channel's estimate.
void phy_dig_spur_prot(int32_t spur) {
  const int32_t scaled = static_cast<int32_t>(static_cast<uint32_t>(spur) << 5U);
  const int32_t part = scaled / 10 % 10;
  int32_t position = 0;
  uint32_t carriers = 0U;                         // bit 0 the lower one, bit 1 the upper one
  if(spur > 0) {
    position = signedByte(scaled / 100);
    carriers = carriersFor(part < 2, part > 7);
  } else if(spur < 0) {
    position = signedByte(scaled / 100 - 1);
    carriers = carriersFor(part<-8, part> - 3);
  }
  const uint32_t above = (position > 0) ? (carriers << (static_cast<uint32_t>(position - 1) & 31U)) : (carriers >> 1U);
  const uint32_t below = (position < 0) ? (carriers << (static_cast<uint32_t>(position + 30) & 31U)) : 0U;
  reg(0x600098d4U) = above;
  reg(0x6000989cU) = below;
  reg(0x600099b0U) = above;
  reg(0x60009884U) = below;
  const uint32_t spread = (carriers & 1U) | ((carriers & 2U) << 1U);
  setCarrierMask(position, spread << 1U, 0x6000988cU, 0x60009888U, 0x60009d0cU, 0x60009d08U);
  setCarrierMask(position, spread, 0x600099bcU, 0x600099b8U, 0x600099acU, 0x600099a8U);
}

}  // extern "C"

namespace Esp8266Phy {

  // The baseband receiver's settings, then the gain table.
  void configureReceiver() {
    const PhySettings& settings = chip6_phy_init_ctrl;
    setBits(noiseControl, 0x1400U);
    setBits(0x60009b0cU, 0x10000000U);
    setField(0x60009d40U, 0x7f800000U, 0x10000000U);
    reg(0x60009b6cU) = 0x0914bc81U;
    reg(0x60009b68U) = 0x5ac64198U;
    clearBits(0x60009b50U, 0x80000000U);
    reg(0x60009d18U) = 0x190U;
    setField(0x600098ecU, 0x03ff0000U, 0x01900000U);
    clearBits(0x60009988U, 0x04000000U);
    setField(0x60009b48U, 0x7fU, static_cast<uint32_t>(lastGain) - 15U);
    setField(0x60009b28U, 0xff000000U, 0x18000000U);
    clearBits(radioReset, 0x7f000000U);
    setField(0x60009b44U, 0x7fU, ((settings.frequencyCorrection & 1U) != 0U) ? 0x2eU : 0x26U);
    setField(0x60009d70U, 0x3fU, 0x11U);
    setBits(0x600098a0U, 0xc0000000U);
    setField(noiseLevel, 0xff000U, 0x22000U);
    setField(noiseLevel, 0xfffU, 0xfa6U);
    setField(0x60009b5cU, 0x3fffffU, 0x385854U);
    setField(0x60009b50U, 0x0ff000ffU, 0x0b2000e6U);
    reg(0x60009d18U) = 0x80U;
    setBits(0x60009d10U, 4U);
    setField(0x60009d70U, 0x20000fc0U, 0x20000c40U);
    setField(0x60009d24U, 0x7f0000U, 0x130000U);
    setField(0x60009b58U, 0xfc0U, 0xd80U);
    setField(0x60009d4cU, 0x3ffffffU, 0x3fe0124U);
    setField(0x60009d20U, 0xf0000000U, 0xb0000000U);
    setBits(0x60009988U, 0x04000000U);
    setField(macWakeState, 0xf40000U, 0x240000U);
    clearBits(0x60009d44U, 0x400000U);
    chip_v6_rxmax_ext_dig(rxmax_ext_level);
    rom(Rom::senseBackoff, 0U);
    setField(0x60009838U, 0x30U, 0x20U);
    reg(0x60009c48U) = 0x800083U;
    setBits(0x60009c4cU, 6U);
    reg(0x60009d1cU) = 0xfffU;
    setBits(0x60009d1cU, 0xfffU);
    clearBits(0x60009a28U, 0x800U);
    setField(0x3ff00024U, 6U, 2U);
    clearBits(0x600005c0U, 1U);

    rom(Rom::pbusDebugMode);
    force(1U, 1U, 0xcU);
    if(rx_table_renew_en != 0U) {
      force(2U, 1U, 0x184U);
      force(3U, 2U, 6U);
    }
    rom(Rom::pbusWorkMode);
    if(rx_table_renew_en != 0U) { makeGainTable(phy_rx_gain_dc_table, settings.gainSteps); }
    setReceiveGains(chip6_sleep_params, reinterpret_cast<DcOffset*>(phy_rx_gain_dc_table + gainWords), phy_rx_gain_dc_table, static_cast<uint8_t>(lastGain + 1U));

    if((settings.frequencyCorrection & 1U) == 0U) {
      writeAnalog(0x77U, 0U, 0x12U, 0xe8U);
    } else {
      writeAnalog(0x77U, 0U, 0x12U, 0xd8U);
      writeAnalogField(0x77U, 0U, 0x18U, 1U, 1U, 1U);
    }
    setBits(0x60009860U, 1U);
    dig_11b_filt_sel(2);
  }

  // The lowest noise floor of channels 1, 6, 11 and 14, each measured seven times.
  void initNoiseFloor() {
    constexpr uint32_t measurements = 7U;
    constexpr uint32_t delay = 5U;
    constexpr uint32_t timeout = 0x7800U;
    static constexpr uint8_t channels[] = { 1U, 6U, 11U, 14U };
    PhyCalibration& state = chip6_sleep_params;
    if((state.flags & PhyCalibration::noiseDone) != 0U) {
      rom(Rom::setNoiseFloor, static_cast<int32_t>(state.noiseFloor));
      resetReceiver(0xc8U);
      return;
    }
    state.noiseFloor = -388;
    rom(Rom::setNoiseFloor, -388);
    resetReceiver(0xc8U);
    const uint32_t saved = reg(0x60009a2cU);
    const uint32_t saved2 = reg(0x60009d20U);
    const uint32_t saved3 = reg(0x60009d40U);
    clearBits(0x60009a2cU, 1U);
    clearBits(0x60009d20U, 1U << 30U);
    int32_t lowest = noiseHighest;
    for(const uint8_t channel : channels) {
      const uint32_t start = reg(macClock);
      chip_v6_set_chan(channel);
      for(uint32_t i = 0U; i < measurements && measureNoise(delay, start, timeout); i++) { lowest = std::min(lowest, get_noisefloor_sat()); }
      clearBits(radioReset, 1U);
    }
    reg(0x60009a2cU) = saved;
    reg(0x60009d20U) = saved2;
    reg(0x60009d40U) = saved3;
    state.noiseFloor = static_cast<int16_t>(lowest);
    rom(Rom::setNoiseFloor, lowest);
    state.flags |= PhyCalibration::noiseDone;
    state.noiseAverage = state.noiseFloor;
  }

}  // namespace Esp8266Phy

#endif
