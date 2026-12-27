#pragma once

// What esp8266Phy's files offer each other and the rest of the WiFi stack: each file's shared
// variables and functions, under the SDK's names.

#include <stddef.h>
#include <stdint.h>

// The chip driver's operations, which esp8266PhyOps.cpp calls through.
struct PhyOperations {
  void (*initRf)(int32_t channel, uint32_t argument);
  int32_t (*changeChannel)(uint32_t frequency, int32_t calibrate, int32_t unused);
  void (*selectChannel)(int32_t channel);
  int32_t (*deleteChannel)();
  void (*enableAgc)();
  void (*disableAgc)();
  int32_t (*initBaseband)();
  void (*setSense)();
};

extern "C" {

// esp8266PhyAdc.cpp
extern uint8_t tout_dis_txpwr_track;
extern uint8_t sleep_mode_flag;
uint16_t test_tout(int32_t awake);
void phy_adc_read_fast(uint16_t* values, uint16_t count, uint8_t divider);
uint16_t phy_get_vdd33();

// esp8266PhyCalibration.cpp
uint32_t phy_get_bb_evm();
int32_t phy_get_bb_freqoffset();

// esp8266PhyChannel.cpp
void chip_v6_set_chan_offset(uint8_t channel, int32_t offset);
uint32_t phy_get_check_flag(int32_t unused);

// esp8266PhyInit.cpp
extern uint32_t adc_rand_noise;
extern uint8_t init_rf_no_cal;
extern uint8_t periodic_cal_flag;
extern uint8_t bbpll_cal_flag;
bool phy_check_data_table(uint32_t* table, int32_t count, int32_t check);
void write_data_to_rtc(const uint8_t* data);
void get_data_from_rtc(uint8_t* data);
void phy_afterwake_set_rfoption(uint32_t option);
void deep_sleep_set_option(uint32_t option);
void phy_set_powerup_option(uint32_t option);
uint32_t phy_get_rand();
uint32_t get_adc_rand();
void sleep_set_rxpbus(uint32_t on);
void periodic_cal();
void periodic_cal_top(int32_t unused);
void change_bbpll160();
int32_t register_chipv6_phy(uint8_t* initData);

// esp8266PhyOps.cpp
void register_phy_ops(const PhyOperations* table);
void register_get_phy_addr(const PhyOperations* table);
int32_t phy_change_channel(uint32_t frequency, int32_t calibrate, int32_t unused);
void phy_enable_agc();
void phy_disable_agc();

// esp8266PhyPower.cpp
void tx_pwctrl_background(int32_t adjust, int32_t debug);

// esp8266PhyReceive.cpp
extern uint8_t phy_rx_gain_dc_flag;
extern uint32_t* phy_rx_gain_dc_table;
int32_t read_hw_noisefloor();
void noise_check_loop(uint32_t samples, int32_t apply);
void chip_v6_rxmax_ext(int32_t level);

// esp8266PhySleep.cpp
void pm_rtc_clock_cali(uint32_t* state);
void pm_set_sleep_cycles(uint32_t cycles);
void pm_wakeup_opt(uint32_t options, uint32_t level);
int32_t get_chip_version();
uint32_t pm_goto_sleep(uint32_t mode);
void pm_wait4wakeup(uint32_t mode);
void clockgate_watchdog(int32_t enable);
void pm_set_sleep_mode(uint32_t mode);
void pm_wakeup_init(uint32_t mode, uint32_t again);
void sleep_reset_analog_rtcreg_8266();

// esp8266PhyTime.cpp
uint64_t pm_usec2rtc_64(uint64_t microseconds, uint32_t calibration);
uint32_t pm_rtc2usec(uint32_t ticks, uint32_t calibration);

// esp8266PhyTransmit.cpp
extern uint8_t chan14_mic_en;
void phy_set_most_tpw(uint8_t power);
void phy_vdd33_set_tpw(uint16_t vdd33);
}
