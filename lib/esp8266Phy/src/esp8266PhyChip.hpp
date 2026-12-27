#pragma once

#include "esp8266MainSdk.hpp"
#include "esp8266PhyApi.hpp"
#include "esp8266PhyState.hpp"

#include <algorithm>
#include <iterator>
#include <stdlib.h>

// What the parts of the chip's driver use of each other. The names are the SDK's.

extern "C" {
void set_txcap_reg(const uint8_t* capacitor);
void set_txdc_pbus(uint32_t gain, int8_t* offsets, int32_t apply);
void set_rfanagain_dc_reg(uint32_t gain, const int8_t* offsets);
void ram_pbus_xpd_tx_on(uint32_t gain);

extern uint8_t rx_table_renew_en;
extern uint8_t do_pwctrl_flag;
extern uint8_t rxmax_ext_level;
extern uint16_t tx_rf_ana_gain;
extern int8_t phy_in_vdd33_offset;
extern uint8_t phy_set_most_tpw_disbg;            // the power asked for is above what the calibration gives
extern uint8_t phy_set_most_tpw_index;            // the first target power that is not above it
extern int8_t rfcal_bb_atten_init;
extern int16_t phy_freq_offset;

void ram_rfcal_pwrctrl(uint32_t tone, const uint8_t* targets, uint32_t count, uint32_t base, int32_t initial, int8_t* result, uint32_t reading, uint32_t debug);
void ram_rfcal_txcap(uint32_t tone, uint8_t attenuation, uint32_t readings, uint32_t debug, uint8_t* capacitor);
int32_t tx_pwr_backoff(const uint8_t* targets, uint8_t* saturated);
void cal_rf_ana_gain();
void ram_set_txbb_atten(const uint8_t* indexes, int32_t offset, const int8_t* attenuation, uint32_t own11b, int32_t power11b);
void bbpll_cal(int32_t thorough);
void chip_v6_set_chan_misc(uint32_t channel);

void phy_after_init_enrx();
uint32_t stop_dig_rx();
void start_dig_rx(uint32_t saved);
int32_t phy_dig_spur_set(int32_t channel, int32_t frequency);
void phy_dig_spur_prot(int32_t spur);
int32_t ram_get_noisefloor();
void ram_set_noise_floor(int32_t noise);
void ram_start_noisefloor(uint32_t samples);

void read_sar_dout(uint16_t* samples);
void ram_get_fm_sar_dout(uint16_t* forward, uint16_t* reference);
void txpwr_offset(int32_t offset);
void tx_pwctrl_bg_init();

void chip_v6_rf_init(int32_t channel, uint32_t argument);
void chip_v6_set_chan(int32_t channel);
void chip_v6_set_chan_wakeup_exit(uint32_t channel);
void chip_v6_rxmax_ext_ana(int32_t level);
void ram_chip_v6_rx_init();
void ram_pbus_debugmode();
void ram_pbus_set_rxgain(uint32_t gain);
void ram_ana_inf_gating_en(uint32_t on, uint32_t high, uint32_t low);
void ram_restart_cal();
void low_power_set(uint32_t on, uint32_t gain, int32_t attenuation);

void fix_cache_bug();
void rc_cal();
void init_cal_dcoffset(uint32_t* flags, uint16_t* offsets);
void ram_cal_tos_v60(int32_t apply, uint32_t gain, uint32_t unused, uint32_t tries, uint8_t* offsets);
void ram_rfcal_txiq(uint32_t* flags, int8_t* result, uint32_t gain, uint32_t tone, uint32_t attenuation, int32_t switched, uint32_t debug, uint32_t thorough);
void ram_rxiq_get_mis(uint32_t shift, uint32_t phaseSwitch, uint32_t gainSwitch, uint32_t phaseNow, uint32_t gainNow, int8_t* mismatch, uint32_t debug);
void ram_rxiq_cover_mg_mp(uint32_t shift, uint32_t phaseSwitch, uint32_t gainSwitch, uint32_t gain0, uint32_t phase0, int8_t* gain, int8_t* phase, uint32_t switched, uint32_t debug);
void ram_rfcal_rxiq(uint32_t shift, uint32_t tone, uint32_t attenuation, int8_t* result, int32_t switched, uint32_t debug);

int32_t rtc_mem_backup(const void* first, const void* last, uint32_t offset);
void dig_11b_filt_sel(int32_t filter);
void get_phy_target_power(uint8_t* targets, int8_t offset);
void chan14_mic_cfg(int32_t on14);
void tx_atten_set_interp(uint32_t channel, int8_t* attenuation);
}

namespace Esp8266Phy {

  constexpr int32_t halfUp(int32_t value) { return (value + 1) >> 1; }  // NOLINT(bugprone-signed-bitwise): rounds down
  constexpr int32_t quarterUp(int32_t value) { return (value + 2) >> 2; }  // NOLINT(bugprone-signed-bitwise): rounds down

  constexpr int32_t signedByte(int32_t value) { return static_cast<int32_t>((static_cast<uint32_t>(value) & 0xffU) ^ 0x80U) - 0x80; }

  /// @brief A sample of the converter, inverted: 3 bits of coarse and 8 of fine, which starts at 21.
  inline __attribute__((always_inline)) uint32_t sarSample(uint32_t raw) {
    const uint32_t fine = ((raw & 0xffU) > 21U) ? ((raw & 0xffU) - 21U) * 279U / 256U : 0U;
    return std::min<uint32_t>(fine, 0xffU) + (raw & 0x700U);
  }

  /// @brief Tunes the RF to the channel and the frequency offset; without `wait` the PLL may not have locked yet.
  void setChannel(uint32_t channel, bool wait);
  void configureReceiver();
  void initNoiseFloor();
  void setMostPower(uint8_t power);
  void initTransmitCapacitors();
  void initTransmitPower(bool calibrate);
  void setContinuousTransmit(bool on);
  void saveCalibrationChanges();

}  // namespace Esp8266Phy
