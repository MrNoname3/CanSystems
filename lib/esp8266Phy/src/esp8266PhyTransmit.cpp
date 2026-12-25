#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6.o, in source, the sending part: the calibration of the output stage's
// capacitors and power, and the attenuation of each rate for the power asked for.
#ifndef NONOSDK22x_190703
#error "esp8266PhyTransmit replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266PhyChip.hpp"

using namespace Esp8266Phy;

extern "C" {
extern int8_t rfcal_bb_atten_init;

void ram_rfcal_pwrctrl(uint32_t tone, const uint8_t* targets, uint32_t count, uint32_t a, int attenuation, int8_t* result, uint32_t b, uint32_t debug);
void ram_rfcal_txcap(uint32_t tone, uint8_t attenuation, uint32_t a, uint32_t b, uint8_t* capacitor);
int tx_pwr_backoff(const uint8_t* targets, uint8_t* saturated);
void cal_rf_ana_gain();
void ram_set_txbb_atten(const uint8_t* targetIndex, int offset, const int8_t* attenuation, uint32_t own11b, int power11b);

uint16_t tx_rf_ana_gain = 0x0bf0U;
uint8_t do_pwctrl_flag;
int8_t phy_in_vdd33_offset;
uint8_t phy_set_most_tpw_disbg;                   // the power asked for is above what the calibration gives
uint8_t phy_set_most_tpw_index;                   // the first target power that is not above it
uint8_t chan14_mic_en;
}

namespace {

  constexpr uint32_t channelGroup(uint32_t channel) { return (channel - 1U) / 5U; }  // of 1, 6 and 11
  // Channel 14 takes 11's results. The power starts on 6, where the RF gain is set as well.
  constexpr uint8_t capacitorChannels[] = { 1U, 6U, 11U };
  constexpr uint8_t powerChannels[] = { 6U, 1U, 11U };
  constexpr uint32_t calibrationTone = 0x40U;
  constexpr uint32_t powerReading = 0x138U;
  constexpr int8_t noOwnPower = -128;
  constexpr uint32_t rateTable = 0x60000504U;
  constexpr uint32_t rates = 24U;
  constexpr uint8_t normalStage = 0xfU;

  uint8_t mostPower;                              // in 0.25 dBm
  uint8_t mostPowerElsewhere;                     // the same outside channel 14
  uint8_t mostPower14 = 0x34U;
  bool limited14;

  uint32_t continuousSaved[4];
  bool continuous;

  void selectChannel(int channel) { chip_60_set_channel(channel, chip6_phy_init_ctrl.crystal, 0U, phy_freq_offset, &chip6_sleep_params, 100U, 1U); }

  void startCalibration() {
    int8_t offsets[2];
    rom(Rom::pbusDebugMode);
    rom(Rom::receiveOff, 1U);
    ram_pbus_xpd_tx_on(tx_rf_ana_gain & 0xfffU);
    set_txdc_pbus(tx_rf_ana_gain, &offsets[0], 1);
    rom(Rom::enablePowerDetector, 0U);
  }

  void endCalibration() {
    rom(Rom::transmitOff);
    rom(Rom::receiveOn);
    rom(Rom::pbusWorkMode);
  }

  void lowerTargets(uint8_t* targets, const uint8_t* from, int backoff) {
    for(size_t i = 0U; i < 6U; i++) { targets[i] = static_cast<uint8_t>(from[i] - std::min(backoff, 24)); }
  }

  // How far the output is below the first target power: the mean of two measurements, 0 when one finds
  // the output saturated on target.
  int measureBackoff(const uint8_t* targets) {
    int sum = 0;
    for(int i = 0; i < 2; i++) {
      uint8_t saturated = 0U;
      const int backoff = tx_pwr_backoff(targets, &saturated);
      sum = static_cast<int16_t>(sum + backoff);
      if(backoff == 0 && saturated == 1U) { return 0; }
    }
    return static_cast<int16_t>((sum + 1) / 2);
  }

  // The attenuation that gives each target power on one channel.
  void calibratePower(uint32_t channel, bool calibrate) {
    PhyCalibration& state = chip6_sleep_params;
    selectChannel(static_cast<int>(channel));
    set_txcap_reg(&state.channelCapacitor[channel - 1U][0]);
    if(do_pwctrl_flag == 0U && channel == 6U) { cal_rf_ana_gain(); }
    const int backoff = calibrate ? measureBackoff(&state.targetPower[0]) : 0;
    uint8_t targets[6];
    lowerTargets(&targets[0], &state.targetPower[0], backoff);
    const uint32_t group = channelGroup(channel);
    state.powerBackoff[group] = static_cast<int16_t>(backoff);
    if(calibrate) { setField(0x600005fcU, 0xffU << (group * 8U), (static_cast<uint32_t>(backoff) & 0xffU) << (group * 8U)); }
    rfcal_bb_atten_init = static_cast<int8_t>(rfcal_bb_atten_init - 6);
    int8_t* attenuation = &state.attenuation[group][0];
    ram_rfcal_pwrctrl(calibrationTone, &targets[0], 6U, 0x1fU, rfcal_bb_atten_init, attenuation, powerReading, 0U);
    rfcal_bb_atten_init = static_cast<int8_t>(attenuation[5] + 37);
    if(state.targetPower[0] - state.targetPower[1] + 4 < attenuation[1] - attenuation[0]) { state.flags |= PhyCalibration::powerAbnormal; }
  }

  // Which bits of the RF gain's last stage send above what the calibration reaches, by the
  // distance in dB.
  uint32_t boostStage(uint32_t distance) {
    if(distance < 2U) { return 14U; }
    if(distance < 6U) { return 13U; }
    if(distance < 8U) { return 9U; }
    if(distance < 11U) { return 12U; }
    if(distance < 14U) { return 8U; }
    return (distance < 17U) ? 4U : 0U;
  }

  void setLastStage(uint32_t stage) {
    for(uint32_t i = 0U; i < rates; i++) { reg(rateTable + i * 4U) = (stage << 13U) | (reg(rateTable + i * 4U) & ~(0xfU << 13U)); }
  }

  // Picks the target powers that stay below the power asked for, or boosts the last stage above them.
  void limitPower() {
    uint8_t targets[6];
    get_phy_target_power(&targets[0], phy_in_vdd33_offset);
    if(mostPower < targets[5]) {
      phy_set_most_tpw_index = 5U;
      phy_set_most_tpw_disbg = 1U;
      setLastStage(boostStage(static_cast<uint32_t>(targets[5] - mostPower) >> 2U));
      return;
    }
    phy_set_most_tpw_disbg = 0U;
    uint8_t index = 5U;
    while(index > 0U && mostPower >= targets[index - 1U]) { index--; }
    phy_set_most_tpw_index = index;
    setLastStage((chip6_phy_init_ctrl.lowPower == 0U) ? normalStage : chip6_phy_init_ctrl.lowPowerGain);
  }

  // Finds 802.11b's own attenuation for the band's edges; false away from them.
  bool edgePower(uint32_t channel, int8_t& power) {
    const PhySettings& settings = chip6_phy_init_ctrl;
    const int8_t (&attenuation)[4][6] = chip6_sleep_params.attenuation;
    if(settings.transmitTest != 1U && !continuous) { return false; }
    if(settings.edgeEnable == 0U) {
      if(channel >= 3U && channel < 10U) { return false; }
      power = attenuation[(channel < 3U) ? 0U : 2U][2];
      return true;
    }
    const int width = settings.edgeLowWidth;
    const int number = static_cast<int>(channel);
    if(channel <= settings.edgeLowWidth) {
      power = attenuation[0][settings.edgeLowIndex];
      if(settings.edgeInterpolate != 1U) { return true; }
      const int8_t inner = static_cast<int8_t>(attenuation[0][0] + (width * (attenuation[1][0] - attenuation[0][0])) / 5);
      power = static_cast<int8_t>(power + ((number - 1) * (inner - power)) / width);
      return true;
    }
    if(number < 15 - settings.edgeHighWidth) { return false; }
    power = attenuation[3][settings.edgeHighIndex];
    // The low edge's width counts here too, as in the SDK.
    if(settings.edgeInterpolate != 1U || width == 0) { return true; }
    int8_t inner = 0;
    if(channel < 12U) {
      inner = static_cast<int8_t>(attenuation[1][0] + ((attenuation[2][0] - attenuation[1][0]) * (8 - width)) / 5);
    } else {
      inner = static_cast<int8_t>(attenuation[2][0] + ((attenuation[3][0] - attenuation[2][0]) * (3 - width) * 5) / 22);
    }
    power = static_cast<int8_t>(power + ((inner - power) * (14 - number)) / width);
    return true;
  }

}  // namespace

extern "C" {

// The target powers on the present channel, `offset` higher.
void get_phy_target_power(uint8_t* targets, int8_t offset) {
  const PhyCalibration& state = chip6_sleep_params;
  const int16_t backoff = atChannel<int16_t>(state.channel, state.powerBackoff[0], state.powerBackoff[1], state.powerBackoff[2], state.powerBackoff[3]);
  lowerTargets(targets, &state.targetPower[0], backoff);
  for(size_t i = 0U; i < 6U; i++) { targets[i] = static_cast<uint8_t>(targets[i] + offset); }
}

// Sets every rate's attenuation for the channel; `attenuation` receives the six it chooses from.
void tx_atten_set_interp(uint32_t channel, int8_t* attenuation) {
  PhyCalibration& state = chip6_sleep_params;
  if(chip6_phy_init_ctrl.lowPower == 0U) { limitPower(); }
  const int8_t (&measured)[4][6] = state.attenuation;
  for(size_t i = 0U; i < 6U; i++) { attenuation[i] = static_cast<int8_t>(state.attenuationChange + atChannel<int8_t>(channel, measured[0][i], measured[1][i], measured[2][i], measured[3][i])); }
  state.power11b = noOwnPower;
  state.power11bOwn = edgePower(channel, state.power11b) ? 1U : 0U;
  ram_set_txbb_atten(&chip6_phy_init_ctrl.targetPowerIndex[0], 5, attenuation, state.power11bOwn, state.power11b);
}

void phy_set_most_tpw(uint8_t power) {
  int8_t attenuation[6];
  mostPower = power;
  tx_atten_set_interp(chip6_sleep_params.channel, &attenuation[0]);
}

// The change of the output power with the supply, in 0.25 dB, against the supply at the calibration.
int get_vdd33_offset(uint16_t vdd33) {
  constexpr uint16_t lowest = 1800U;
  constexpr uint16_t highest = 3300U;
  const uint16_t supply = (vdd33 < lowest || vdd33 > highest) ? highest : vdd33;
  const uint16_t calibratedAt = chip6_sleep_params.vdd33;
  const int now = rom<int>(Rom::linearToDb, static_cast<uint32_t>(supply), 3U);
  const int before = rom<int>(Rom::linearToDb, static_cast<uint32_t>(calibratedAt), 3U);
  return limited(static_cast<int16_t>(quarterUp(static_cast<int16_t>((now - before) * 2))), -127, 127);
}

void phy_vdd33_set_tpw(uint16_t vdd33) { phy_in_vdd33_offset = static_cast<int8_t>(get_vdd33_offset(vdd33)); }

// Lets channel 14 send with a filter and a power of its own.
void chan14_mic_enable(int enable, int power) {
  chan14_mic_en = static_cast<uint8_t>(enable);
  if(enable == 0) {
    chan14_mic_cfg(0);
    return;
  }
  if(!limited14) {
    mostPowerElsewhere = mostPower;
    limited14 = true;
  }
  mostPower14 = static_cast<uint8_t>(std::min(power, 0x34));
}

void chan14_mic_cfg(int on14) {
  dig_11b_filt_sel((on14 == 1) ? 1 : 2);
  writeAnalogField(0x66U, 3U, 1U, 5U, 0U, (on14 == 1) ? 0x3cU : chip6_sleep_params.transmitFilter);
  phy_set_most_tpw((on14 == 1) ? mostPower14 : mostPowerElsewhere);
}

}  // extern "C"

namespace Esp8266Phy {

  void setMostPower(uint8_t power) { mostPower = power; }

  // Tunes the output stage's three capacitors on channels 1, 6 and 11 and sets every channel's.
  void initTransmitCapacitors() {
    PhyCalibration& state = chip6_sleep_params;
    if((state.flags & PhyCalibration::capacitorDone) == 0U) {
      startCalibration();
      for(size_t i = 0U; i < sizeof(capacitorChannels); i++) {
        selectChannel(capacitorChannels[i]);
        if(i == 0U) {
          const uint8_t target = 0x30U;
          int8_t attenuation = 0;
          rfcal_bb_atten_init = 60;
          ram_rfcal_pwrctrl(calibrationTone, &target, 1U, 0x1fU, 60, &attenuation, powerReading, 0U);
          rfcal_bb_atten_init = static_cast<int8_t>(attenuation + 31);
        }
        uint8_t* capacitor = &state.capacitor[i][0];
        ram_rfcal_txcap(calibrationTone, static_cast<uint8_t>(rfcal_bb_atten_init), 2U, 0U, capacitor);
        if(capacitor[0] == 0U && capacitor[1] == 0U && capacitor[2] == 0U) {
          capacitor[0] = 15U;
          capacitor[1] = 7U;
          capacitor[2] = 3U;
        }
      }
      std::copy_n(&state.capacitor[2][0], 3U, &state.capacitor[3][0]);
      endCalibration();
      state.flags |= PhyCalibration::capacitorDone;
    }
    if((state.flags & PhyCalibration::waking) != 0U) { return; }
    for(size_t i = 0U; i < 3U; i++) {
      const int one = state.capacitor[0][i];
      const int six = state.capacitor[1][i];
      for(uint32_t channel = 1U; channel <= 14U; channel++) {
        // Channels 2 to 5 take channel 1's, as in the SDK.
        state.channelCapacitor[channel - 1U][i] = (channel < 6U) ? static_cast<uint8_t>(one) : atChannel<uint8_t>(channel, one, six, state.capacitor[2][i], state.capacitor[3][i]);
      }
    }
    set_txcap_reg(&state.channelCapacitor[state.channel - 1U][0]);
  }

  void initTransmitPower(bool calibrate) {
    PhyCalibration& state = chip6_sleep_params;
    if((state.flags & PhyCalibration::powerDone) != 0U) {
      int8_t offsets[2];
      tx_rf_ana_gain = state.gain;
      set_txdc_pbus(tx_rf_ana_gain, &offsets[0], 0);
      set_rfanagain_dc_reg(tx_rf_ana_gain, &offsets[0]);
    } else {
      startCalibration();
      for(const uint8_t channel : powerChannels) { calibratePower(channel, calibrate); }
      state.powerBackoff[3] = state.powerBackoff[2];
      std::copy_n(&state.attenuation[2][0], 6U, &state.attenuation[3][0]);
      endCalibration();
      state.powerChange = 0;
      state.attenuationChange = 0;
      state.powerError = 0;
      state.powerDrift = 0;
      state.flags |= PhyCalibration::powerDone;
    }
    if((state.flags & PhyCalibration::waking) == 0U) {
      int8_t attenuation[6];
      tx_atten_set_interp(state.channel, &attenuation[0]);
    }
  }

  // Keeps the transmitter's stages powered between frames, or lets the MAC switch them again.
  void setContinuousTransmit(bool on) {
    if(on && !continuous) {
      continuousSaved[0] = readAnalog(0x66U, 3U, 1U);
      continuousSaved[1] = reg(0x60000594U);
      continuousSaved[2] = reg(0x60000598U);
      continuousSaved[3] = reg(0x6000059cU);
      writeAnalogField(0x66U, 3U, 1U, 5U, 0U, 0x3cU);
      setBits(0x6000059cU, 0x0fe03f80U);
      setBits(0x60000598U, 0x0fffffffU);
      clearBits(0x60000594U, 0x00300000U);
    } else if(!on && continuous) {
      writeAnalog(0x66U, 3U, 1U, continuousSaved[0] & 0xffU);
      reg(0x60000594U) = continuousSaved[1];
      reg(0x60000598U) = continuousSaved[2];
      reg(0x6000059cU) = continuousSaved[3];
    }
    continuous = on;
  }

}  // namespace Esp8266Phy

#endif
