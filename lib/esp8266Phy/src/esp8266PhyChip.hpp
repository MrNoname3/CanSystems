#pragma once

#include "esp8266PhyState.hpp"

#include <algorithm>
#include <iterator>
#include <stdlib.h>

// What the parts of phy_chip_v6 use of each other and of libphy's other objects.

extern "C" {
void ets_delay_us(uint32_t microseconds);
void set_txcap_reg(const uint8_t* capacitor);
void set_txdc_pbus(uint32_t gain, int8_t* offsets, int force);
void set_rfanagain_dc_reg(uint32_t gain, const int8_t* offsets);
void ram_pbus_xpd_tx_on(uint32_t gain);

extern uint8_t rx_table_renew_en;
extern uint8_t do_pwctrl_flag;
extern uint8_t rxmax_ext_level;
extern uint16_t tx_rf_ana_gain;
extern int16_t phy_freq_offset;
extern uint32_t* phy_rx_gain_dc_table;

int rtc_mem_backup(const void* first, const void* last, uint32_t offset);
void dig_11b_filt_sel(int filter);
void phy_set_most_tpw(uint8_t power);
void chip_v6_rxmax_ext(int level);
void get_phy_target_power(uint8_t* targets, int8_t offset);
void chan14_mic_cfg(int on14);
void tx_atten_set_interp(uint32_t channel, int8_t* attenuation);
}

namespace Esp8266Phy {

  constexpr int halfUp(int value) { return (value + 1) >> 1; }  // NOLINT(bugprone-signed-bitwise): rounds down
  constexpr int quarterUp(int value) { return (value + 2) >> 2; }  // NOLINT(bugprone-signed-bitwise): rounds down

  constexpr int signedByte(int value) { return static_cast<int>((static_cast<uint32_t>(value) & 0xffU) ^ 0x80U) - 0x80; }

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
