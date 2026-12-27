#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6_cal.o, in source, the transmit power: measured at the output by the power
// detector, calibrated to the targets, and followed while the radio sends.
#ifndef NONOSDK22x_190703
#error "esp8266PhyPower replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266PhyApi.hpp"
#include "esp8266PhyChip.hpp"

using namespace Esp8266Phy;

extern "C" {

int8_t rfcal_bb_atten_init = 60;                  // the attenuation the next calibration starts from
}

namespace {

  constexpr uint32_t sarControl = 0x60000d50U;
  constexpr uint32_t sarReset = 0x60000d60U;
  constexpr uint32_t sarResults = 0x60000d80U;
  constexpr uint32_t rateTable = 0x60000504U;
  constexpr uint32_t rates = 24U;
  constexpr uint32_t rates11b = 8U;
  constexpr uint32_t calibrationTone = 0x40U;
  constexpr uint32_t powerReading = 0x138U;
  constexpr uint32_t attenuationBase = 31U;
  constexpr uint8_t trackedAtOnce = 4U;           // the first corrections, taken without waiting for a trend

  uint8_t tracked;                                // the corrections since the start, up to 20

  constexpr int32_t half(int32_t value) { return value / 2; }
  // cppcheck-suppress shiftNegativeLHS
  constexpr int32_t quarterDown(int32_t value) { return value >> 2; }  // NOLINT(bugprone-signed-bitwise): rounds down

  void startTone(uint32_t tone, uint32_t attenuation) { rom(Rom::startTone, 1U, tone, attenuation, 0U, 0U, 0U, 0U, 0U, 0U); }

  // The tone's power at an attenuation, in 1/8 dB: the mean of two readings.
  int32_t tonePower(int32_t attenuation) {
    startTone(calibrationTone, static_cast<uint32_t>(attenuation) & 0xffU);
    int32_t sum = 0;
    for(int32_t i = 0; i < 2; i++) { sum = static_cast<int16_t>(sum + rom<int32_t>(Rom::getPowerDb, powerReading)); }
    rom(Rom::stopTone, 1U);
    return static_cast<int16_t>((sum + 2) / 4);
  }

  // The RF gain's last but one stage, each step in 0.25 dB.
  int32_t stageStep(uint32_t stage) {
    static constexpr uint8_t steps[] = { 14U, 10U, 8U, 7U, 6U, 5U };
    return (stage - 1U < sizeof(steps)) ? steps[stage - 1U] : 5;
  }

  // Moves `excess`, in 0.25 dB, from the attenuation into the RF gain as far as its two stages reach,
  // and leaves the rest.
  void correctGain(int8_t& excess, uint16_t& gain) {
    uint32_t stage = (static_cast<uint32_t>(gain) >> 9U) & 7U;
    uint32_t fine = ((static_cast<uint32_t>(gain) >> 4U) & 1U) * 6U + (gain & 0xfU);
    if(excess > 0) {
      if(fine == 4U) {
        fine = 6U;
        excess = static_cast<int8_t>(excess - 8);
      }
      for(; excess > 0 && stage < 7U; stage++) { excess = static_cast<int8_t>(excess - stageStep(stage)); }
      for(; excess > 0 && fine < 10U; fine += 2U) { excess = static_cast<int8_t>(excess - 8); }
    } else {
      for(; excess < 0 && fine > 6U; fine -= 2U) { excess = static_cast<int8_t>(excess + 8); }
      while(excess < 0 && stage > 1U) {
        stage--;
        excess = static_cast<int8_t>(excess + stageStep(stage));
      }
      if(excess < 0 && fine == 6U) {
        excess = static_cast<int8_t>(excess + 8);
        fine = 4U;
      }
    }
    if(fine > 5U) { fine += 10U; }
    gain = static_cast<uint16_t>(fine + ((stage * 16U + 15U) & 0xffU) * 32U);
  }

  // The rates' place among the target powers: 802.11b's eight, 802.11g's eight, then 802.11n's.
  uint32_t targetIndex(uint32_t rate, const uint8_t* indexes) {
    static constexpr uint8_t places11g[] = { 5U, 3U, 1U, 0U, 6U, 4U, 2U, 0U };
    const PhySettings& settings = chip6_phy_init_ctrl;
    const PhyCalibration& state = chip6_sleep_params;
    uint32_t index = 0U;
    if(rate < rates11b) {
      const bool slow = (rate & 2U) != 0U;        // 1 and 2 Mbit/s
      index = (settings.power11bEnable == 0U) ? indexes[0] : settings.power11b[slow ? 0U : 1U];
      if(state.power11bOwn != 0U && slow) { index += (state.channel < 7U) ? settings.edge1m2mLow : settings.edge1m2mHigh; }
      index &= 0xffU;
    } else {
      index = indexes[(rate < 16U) ? places11g[rate - rates11b] : rate - 16U];
    }
    uint32_t limit = 0U;
    if(state.channel == 1U) {
      limit = settings.powerLimit[0];
    } else if(state.channel == 11U) {
      limit = settings.powerLimit[1];
    } else if(state.channel == 13U) {
      limit = settings.powerLimit[2];
    } else if(state.channel == 14U) {
      limit = settings.powerLimit[3];
    }
    if(settings.transmitTest == 2U) { index = std::max(index, limit); }
    // An offset in the init data can point past the last target.
    return std::min<uint32_t>(std::max<uint32_t>(index, phy_set_most_tpw_index), sizeof(settings.targetPower) - 1U);
  }

  // The last frame's power in 1/8 dB: the forward wave over the reference, both less the background.
  int32_t framePower() {
    uint16_t samples[8];
    read_sar_dout(&samples[0]);
    const int32_t background = (samples[6] + samples[7]) * 3;
    const int32_t forward = static_cast<int16_t>((samples[1] + samples[2] + samples[3]) * 2 - background);
    const int32_t reference = static_cast<int16_t>((samples[4] + samples[5]) * 3 - background);
    const int32_t forwardDb = rom<int32_t>(Rom::linearToDb, std::max(forward, 0), 3U);
    const int32_t referenceDb = rom<int32_t>(Rom::linearToDb, std::max(reference, 0), 3U);
    return static_cast<int16_t>(static_cast<int32_t>(powerReading) + forwardDb - referenceDb);
  }

  // Sums the errors up, with a slow leak, and answers with a step of 0.5 dB when they add up to 16 dB.
  int32_t trendCorrection(int32_t error, int16_t& sum) {
    constexpr int32_t limit = 128;
    constexpr int32_t step = 2;
    const int32_t kept = sum - (sum >> 4);  // NOLINT(bugprone-signed-bitwise): rounds down
    sum = static_cast<int16_t>(error + kept);
    if(sum >= limit) {
      sum = static_cast<int16_t>(sum - limit);
      return -step;
    }
    if(sum <= -limit) {
      sum = static_cast<int16_t>(sum + limit);
      return step;
    }
    return 0;
  }

  int32_t firstCorrection(int32_t error) {
    if(error > -17 && error < 1) { return 0; }
    const int32_t quarter = quarterDown(error);
    return -quarterDown(error + ((error > 0) ? quarter : -quarter));
  }

  // Changes the output by `correction`, in 0.25 dB: by the RF gain when the attenuation runs out of
  // its best range, and by the attenuation for the rest.
  void adjustPower(int32_t correction) {
    PhyCalibration& state = chip6_sleep_params;
    int32_t lowest = 127;
    for(const int8_t (&channel)[6] : state.attenuation) { lowest = std::min<int32_t>(lowest, channel[5]); }
    const int32_t present = state.attenuationChange + lowest;
    const int32_t next = signedByte(present - correction);
    int32_t rest = correction;
    if((next > 36 && tx_rf_ana_gain > 0x3e4U) || (next < 12 && tx_rf_ana_gain < 0xff4U)) {
      const int32_t wanted = 24 - present + correction;
      int8_t excess = static_cast<int8_t>(wanted);
      correctGain(excess, tx_rf_ana_gain);
      const int32_t moved = wanted - excess;
      state.powerDrift = static_cast<int8_t>(state.powerDrift + moved);
      state.powerChange = static_cast<int8_t>(state.powerChange + moved);
      rest = signedByte(correction - moved);
      int8_t offsets[2];
      set_txdc_pbus(tx_rf_ana_gain, &offsets[0], 0);
      set_rfanagain_dc_reg(tx_rf_ana_gain, &offsets[0]);
      state.gain = tx_rf_ana_gain;
    }
    const int32_t attenuation = signedByte(present - rest);
    if((rest < 0 && attenuation < 71) || (rest > 0 && attenuation > 11)) {
      state.powerDrift = static_cast<int8_t>(state.powerDrift + rest);
      state.attenuationChange = static_cast<int8_t>(state.attenuationChange - rest);
      state.powerChange = static_cast<int8_t>(state.powerChange + rest);
      int8_t interpolated[8];
      tx_atten_set_interp(state.channel, &interpolated[0]);
      (void)rtc_mem_backup(&state.powerOffset, &state.powerChange, state.savedLength);
    }
  }

  // Compares the last frame's power with its rate's target.
  void trackPower(const uint8_t* targets, bool adjust) {
    PhyCalibration& state = chip6_sleep_params;
    const uint32_t rate = (reg(sarReset) >> 24U) & 0x1fU;
    const int32_t power = framePower();
    const uint8_t target = targets[targetIndex((rate < rates11b) ? (~rate & 7U) : rate, &chip6_phy_init_ctrl.targetPowerIndex[0])];
    const int32_t error = limited(static_cast<int16_t>(power - target * 4), -32, 32);
    int32_t correction = (tracked < trackedAtOnce) ? firstCorrection(error) : trendCorrection(error, state.powerError);
    if(state.powerChange > 19) { correction = std::min(correction, 0); }
    if(adjust && correction != 0) { adjustPower(correction); }
  }

  // Finds the attenuation for a target power, starting from `initial` + `change`, and keeps the new change.
  int32_t findAttenuation(uint32_t tone, int32_t target, int32_t initial, uint32_t reading, int32_t& change) {
    constexpr int32_t most = 100;
    constexpr int32_t tries = 10;
    int32_t before = 2;
    int32_t code = 0;
    for(int32_t k = 0; k < tries; k++) {
      code = limited(static_cast<int16_t>(initial + change), 0, most);
      startTone(tone, static_cast<uint32_t>(code));
      ets_delay_us(2U);
      const int32_t first = rom<int32_t>(Rom::getPowerDb, reading & 0xffffU);
      const int32_t sum = static_cast<int16_t>(first + rom<int32_t>(Rom::getPowerDb, reading & 0xffffU));
      const int32_t power = std::max<int32_t>(static_cast<int16_t>((sum + 4) >> 3), 0);  // NOLINT(bugprone-signed-bitwise): rounds down
      const int32_t error = limited(power - target, -24, 24);
      if((error == 0 && k > 0) || (error == -1 && (before == 0 || before == 1))) { break; }
      if((code == 0 && error < 0) || (code == most && error > 0)) { break; }
      const int32_t quarter = (error >= -2 && error <= 2) ? 0 : quarterDown(error);
      change = static_cast<int16_t>(change + error - quarter);
      before = error;
    }
    return code;
  }

  // The next step of the attenuation, in 0.25 dB, while the output is linear and `excess` over the wanted power.
  int32_t raisingStep(int32_t excess, bool undistorted) {
    const int32_t step = undistorted ? signedByte(half(excess) - 1) : -4;
    return (step * 2 < excess) ? half(excess - 1) : step;
  }

}  // namespace

extern "C" {
// Holds the gain in the output's stages and in each rate's entry, with the DC offsets that go with it.
void set_rfanagain_dc_reg(uint32_t gain, const int8_t* offsets) {
  const uint32_t first = static_cast<uint32_t>(static_cast<int32_t>(offsets[0]));
  const uint32_t second = static_cast<uint32_t>(static_cast<int32_t>(offsets[1]));
  for(uint32_t i = 0U; i < rates; i++) {
    setField(rateTable + i * 4U, 0x000fff00U, gain << 8U);
    const uint32_t pair = 0x60000404U + (i / 2U) * 4U;
    if((i & 1U) == 0U) {
      setField(pair, 0x3fffU, (second << 7U) | first);
    } else {
      setField(pair, 0x0fffc000U, (second << 21U) | (first << 14U));
    }
  }
}

// Finds the attenuation that gives each target power, from the last one, the least, to the first.
void ram_rfcal_pwrctrl(uint32_t tone, const uint8_t* targets, uint32_t count, uint32_t base, int32_t initial, int8_t* result, uint32_t reading, uint32_t /*debug*/) {
  const bool lowPower = chip6_phy_init_ctrl.lowPower != 0U;
  const int32_t last = static_cast<int32_t>(count) - 1;
  int32_t change = 0;
  for(int32_t i = last; i >= (lowPower ? last : 0); i--) {
    if(i < last) { change = static_cast<int16_t>(change + targets[i + 1] - targets[i]); }
    const int32_t code = findAttenuation(tone, targets[i], initial, reading, change);
    result[i] = std::max<int8_t>(static_cast<int8_t>(code - static_cast<int32_t>(base)), -24);
  }
  if(result[last] - result[0] > 50) { result[0] = static_cast<int8_t>(result[last] - 50); }
  if(lowPower) {
    const uint8_t* powers = &chip6_sleep_params.targetPower[0];
    for(int32_t i = 0; i < last; i++) { result[i] = static_cast<int8_t>(result[last] + powers[last] - powers[i]); }
  }
  rom(Rom::stopTone, 1U);
}

// Sets the RF gain so that the least target power needs an attenuation in the middle of the range.
void cal_rf_ana_gain() {
  PhyCalibration& state = chip6_sleep_params;
  const auto forceGain = []() -> void {
    force(7U, 1U, static_cast<uint32_t>(tx_rf_ana_gain) >> 5U);
    force(0U, 1U, tx_rf_ana_gain & 0x1fU);
  };
  int8_t offsets[2];
  const uint8_t target = state.targetPower[5];
  tx_rf_ana_gain = 0xbf0U;
  rfcal_bb_atten_init = 60;
  for(int32_t i = 0; i < 2; i++) {
    int8_t attenuation = 0;
    forceGain();
    set_txdc_pbus(tx_rf_ana_gain, &offsets[0], 1);
    ram_rfcal_pwrctrl(calibrationTone, &target, 1U, attenuationBase, rfcal_bb_atten_init, &attenuation, powerReading, 0U);
    rfcal_bb_atten_init = static_cast<int8_t>(attenuation + 31);
    if(attenuation > 11 && attenuation < 37) { break; }
    attenuation = static_cast<int8_t>(24 - attenuation);
    correctGain(attenuation, tx_rf_ana_gain);
    forceGain();
    rfcal_bb_atten_init = static_cast<int8_t>(55 - attenuation);
  }
  set_txdc_pbus(tx_rf_ana_gain, &offsets[0], 1);
  set_rfanagain_dc_reg(tx_rf_ana_gain, &offsets[0]);
  state.gain = tx_rf_ana_gain;
}

// How far, in 0.25 dB, the output stays below the first target power without distorting. A linear output
// loses 6.5 dB over 26 steps of attenuation; near saturation it loses less.
int32_t tx_pwr_backoff(const uint8_t* targets, uint8_t* saturated) {
  constexpr int32_t span = 26;
  constexpr int32_t linear = 44;                  // 5.5 dB over the span will do
  constexpr int32_t most = 111;
  constexpr int32_t tries = 10;
  const int32_t wanted = targets[0] * 2;
  bool raise = targets[0] >= 77U;                 // the output is linear: look for more power
  const uint8_t start = raise ? 50U : static_cast<uint8_t>(targets[0] - span);
  int8_t measured = 0;
  ram_rfcal_pwrctrl(calibrationTone, &start, 1U, attenuationBase, rfcal_bb_atten_init, &measured, powerReading, 0U);
  rfcal_bb_atten_init = static_cast<int8_t>(measured + 31);
  int32_t low = signedByte(rfcal_bb_atten_init);
  int32_t high = signedByte(low - span);
  int32_t before = 0;
  int32_t power = 0;
  int32_t loss = 0;
  for(int32_t i = 0; i < tries; i++) {
    high = std::max(high, 0);
    low = std::min(low, most);
    power = tonePower(high);
    const int32_t lowPower = tonePower(low);
    loss = static_cast<int16_t>(power - lowPower);
    if(i == 0 && power < wanted && loss > linear) { raise = true; }
    if(loss < linear || (loss == linear && power >= wanted)) { raise = false; }
    if(!raise && (loss > linear || (loss == linear && loss <= before))) { break; }
    if((raise && power >= wanted) || lowPower < 81 || low == most || high == 0) { break; }
    const int32_t step = raise ? raisingStep(power - wanted, i == 0 && loss > 48) : 2;
    before = raise ? 0 : loss;
    high = signedByte(high + step);
    low = signedByte(high + span);
  }
  *saturated = (loss > 48) ? 1U : 0U;
  return (power < wanted) ? static_cast<int16_t>(half(wanted - power + 1)) : 0;
}

// Sets each rate's attenuation: 802.11b's `offset` higher, the others' at least `power11b`.
void ram_set_txbb_atten(const uint8_t* indexes, int32_t offset, const int8_t* attenuation, uint32_t /*own11b*/, int32_t power11b) {
  for(uint32_t i = 0U; i < rates; i++) {
    const int32_t wanted = signedByte(attenuation[targetIndex(i, indexes)]);
    const int32_t value = signedByte(-((i < rates11b) ? (wanted + offset) : std::max(wanted, power11b)));
    setField(rateTable + i * 4U, 0xffU, static_cast<uint32_t>(std::min(value, 24)) & 0xffU);
  }
}

void tx_pwctrl_bg_init() {
  clearBits(0x60000d5cU, 0x00200000U);
  clearBits(0x60000d5cU, 0x00800000U);
  clearBits(sarControl, 1U);
  setBits(sarReset, 2U);
  clearBits(sarReset, 1U);
  setBits(sarReset, 1U);
}

// Follows the power of what the radio sends, and calibrates again when it has moved by 2 dB.
void tx_pwctrl_background(int32_t adjust, int32_t /*debug*/) {
  const PhySettings& settings = chip6_phy_init_ctrl;
  PhyCalibration& state = chip6_sleep_params;
  if((settings.calibration & 1U) != 0U || settings.lowPower != 0U || phy_set_most_tpw_disbg != 0U || tout_dis_txpwr_track != 0U) { return; }
  if((reg(sarControl) & 0x80000000U) == 0U && ((reg(sarControl) >> 24U) & 7U) == 0U) {
    uint8_t targets[8];
    get_phy_target_power(&targets[0], phy_in_vdd33_offset);
    trackPower(&targets[0], adjust != 0);
    if(tracked < 20U) { tracked++; }
  }
  tx_pwctrl_bg_init();
  if(abs(state.powerDrift) > 7) {
    state.powerDrift = 0;
    periodic_cal_top(0);
  }
}

void read_sar_dout(uint16_t* samples) {
  for(uint32_t i = 0U; i < 8U; i++) { samples[i] = static_cast<uint16_t>(sarSample(~reg(sarResults + i * 4U))); }
}

// The power detector's two waves, less the background, for the boot ROM's getPowerDb.
void ram_get_fm_sar_dout(uint16_t* forward, uint16_t* reference) {
  uint16_t samples[8];
  clearBits(sarControl, 2U);
  setBits(sarControl, 2U);
  ets_delay_us(25U);
  read_sar_dout(&samples[0]);
  const int32_t background = (samples[6] + samples[7]) * 3;
  *forward = static_cast<uint16_t>(std::max((samples[1] + samples[2] + samples[3]) * 2 - background, 0));
  *reference = static_cast<uint16_t>(std::max((samples[4] + samples[5]) * 3 - background, 0));
}
}

#endif
