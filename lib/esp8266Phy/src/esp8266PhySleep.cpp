#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_sleep.o, in source: puts the RF, baseband and MAC to sleep and wakes them,
// and measures the RTC clock. The mode is 1 or 2 for light sleep, 8 for modem sleep and 4 for the
// short stop a calibration needs. lib/esp8266Pp decides when to sleep.
#ifndef NONOSDK22x_190703
#error "esp8266PhySleep replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>

extern uint8_t chip6_phy_init_ctrl[];
extern uint32_t chip6_sleep_params;
extern uint32_t adc_rand_noise;
extern uint8_t sleep_mode_flag;
extern uint8_t periodic_cal_flag;
extern uint8_t bbpll_cal_flag;
extern uint8_t do_pwctrl_flag;
extern void (**g_phyFuns)();

void ets_delay_us(uint32_t microseconds);
void gpio_output_set(uint32_t set, uint32_t clear, uint32_t enable, uint32_t disable);
int register_chipv6_phy(uint8_t* initData);
void change_bbpll160();
void sleep_set_rxpbus(uint32_t on);
uint32_t get_adc_rand();
void noise_check_loop(int a, int b);
void periodic_cal(uint32_t powerControl);

void pm_set_sleep_mode(uint32_t mode);
void pm_wakeup_init(uint32_t mode, uint32_t again);
}

namespace {

  constexpr uint32_t modeLight = 1U;
  constexpr uint32_t modeLightKeepBaseband = 2U;
  constexpr uint32_t modeCalibration = 4U;
  constexpr uint32_t modeModem = 8U;

  // Offsets in the PHY's settings.
  constexpr size_t settingCrystal = 1U;
  constexpr size_t settingCoexistence = 53U;
  constexpr size_t settingCoexistencePriority = 54U;
  constexpr size_t settingSleepSupply = 57U;
  constexpr size_t settingCalibration = 100U;
  constexpr size_t settingBasebandPower = 101U;
  constexpr size_t settingModemAnalog = 108U;

  constexpr uint32_t rtc = 0x60000700U;
  constexpr uint32_t rtcSleepOptions = rtc + 0x00U;
  constexpr uint32_t rtcSleepUntil = rtc + 0x04U;
  constexpr uint32_t rtcControl = rtc + 0x08U;
  constexpr uint32_t rtcWaitTimes = rtc + 0x0cU;
  constexpr uint32_t rtcPower = rtc + 0x10U;
  constexpr uint32_t rtcWakeOptions = rtc + 0x18U;
  constexpr uint32_t rtcCounter = rtc + 0x1cU;
  constexpr uint32_t rtcClearCause = rtc + 0x24U;
  constexpr uint32_t rtcCause = rtc + 0x28U;
  constexpr uint32_t rtcMask = rtc + 0x40U;
  constexpr uint32_t rtcBaseband = rtc + 0x44U;
  constexpr uint32_t rtcSupply = rtc + 0x64U;
  constexpr uint32_t rtcWakeLevel = rtc + 0xa8U;
  constexpr uint32_t rtcControlSleep = 1U << 20U;

  constexpr uint32_t rtcMeasure = 0x6000036cU;
  constexpr uint32_t rtcMeasured = 0x60000370U;

  constexpr uint32_t systemMemory = 0x3ff00008U;
  constexpr uint32_t systemClockGate = 0x3ff00018U;
  constexpr uint32_t systemMemory2 = 0x3ff0001cU;
  constexpr uint32_t gateWatchdog = 1U << 3U;
  constexpr uint32_t gateSdio = 1U << 20U;
  constexpr uint32_t gateRadio = 0x038f0000U;
  constexpr uint32_t fuseMac = 0x3ff00054U;
  constexpr uint32_t fuseFlags = 0x3ff00058U;
  constexpr uint32_t fuseMac2 = 0x3ff0005cU;
  constexpr uint32_t fuseFlagEx = 1U << 15U;

  constexpr uint32_t macTransmitter = 0x3ff20004U;
  constexpr uint32_t macReceiveState = 0x3ff20410U;
  constexpr uint32_t macTransmitState = 0x3ff201d0U;
  constexpr uint32_t macTimer = 0x3ff20c14U;
  constexpr uint32_t macWakeState = 0x3ff20c70U;
  constexpr uint32_t macPower = 0x3ff20c74U;
  constexpr uint32_t macCoexistence = 0x3ff20de0U;

  constexpr uint32_t phyReset = 0x60009a34U;
  constexpr uint32_t phyControl = 0x60009b08U;
  constexpr uint32_t phyControlStop = 1U << 27U;
  constexpr uint32_t phyRestart = 0x60009b60U;

  constexpr uint32_t pinGpio3 = 0x60000814U;
  constexpr uint32_t pinGpio0 = 0x60000834U;
  constexpr uint32_t pinFunction = 0x130U;

  constexpr uint32_t sleepUntilSpare = 5000U;     // cycles a calibration fits in
  constexpr uint32_t macIdleTries = 5001U;

  // The CCK170 clock's last measurement ran, a sleep long enough for a calibration is set.
  bool measuring;
  uint8_t calibrationFits;
  uint16_t sleepMemory;                           // which memories light sleep keeps powered
  uint8_t refused;                                // the last sleep did not start
  uint8_t refusedBySdio;
  uint8_t refusedByHardware;
  int32_t chipVersion = -1;                       // read from the fuses on first use

  inline __attribute__((always_inline)) volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }
  inline __attribute__((always_inline)) void setBits(uint32_t address, uint32_t bits) { reg(address) = reg(address) | bits; }
  inline __attribute__((always_inline)) void clearBits(uint32_t address, uint32_t bits) { reg(address) = reg(address) & ~bits; }
  inline __attribute__((always_inline)) void setField(uint32_t address, uint32_t mask, uint32_t value) { reg(address) = (reg(address) & ~mask) | value; }

  // The analog blocks' registers, written over the chip's internal I2C bus.
  void writeAnalog(uint32_t block, uint32_t host, uint32_t address, uint32_t value) {
    reinterpret_cast<void (*)(uint32_t, uint32_t, uint32_t, uint32_t)>(g_phyFuns[38])(block, host, address, value);
  }
  void writeAnalogField(uint32_t block, uint32_t host, uint32_t address, uint32_t high, uint32_t low, uint32_t value) {
    reinterpret_cast<void (*)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)>(g_phyFuns[39])(block, host, address, high, low, value);
  }

  bool isLight(uint32_t mode) { return mode == modeLight || mode == modeLightKeepBaseband; }
  bool sleepsRadio(uint32_t mode) { return isLight(mode) || mode == modeModem; }

  // A Bluetooth chip shares the antenna: 1 and 3 with the pins' levels one way, 4 and 5 the other.
  bool sharesAntenna() {
    const uint8_t mode = chip6_phy_init_ctrl[settingCoexistence];
    return mode == 1U || mode == 3U || mode == 4U || mode == 5U;
  }
  bool sharesInverted() { return chip6_phy_init_ctrl[settingCoexistence] >= 4U; }

  // GPIO0 and GPIO3 tell the Bluetooth chip who has the antenna: always opposite levels.
  void drivePins(bool gpio0) {
    gpio_output_set(gpio0 ? 1U : 0U, gpio0 ? 0U : 1U, 1U, 0U);
    gpio_output_set(gpio0 ? 0U : 8U, gpio0 ? 8U : 0U, 8U, 0U);
  }

}  // namespace

extern "C" {

// Starts a measurement of the RTC clock that pm_rtc_clock_cali then only has to wait for.
void IRAM_ATTR pm_rtc_clock_cali_trig() {
  reg(rtcMeasure) = 0x101U;
  setBits(rtcMeasure, 1U << 31U);
  measuring = true;
}

// Measures the RTC clock against the crystal. The period, as in esp8266PhyTime.hpp, is kept in the
// state's second word: 5/8 of the new one and 3/8 of the old, or neither when they are too far apart.
void IRAM_ATTR pm_rtc_clock_cali(uint32_t* state) {
  if(!measuring) {
    reg(rtcMeasure) = 0x101U;
    setBits(rtcMeasure, 1U << 31U);
  }
  ets_delay_us(10U);
  while((reg(rtcMeasured) & (1U << 31U)) == 0U) {}
  const uint32_t count = reg(rtcMeasured) & 0x0fffffffU;
  measuring = false;
  const uint8_t crystal = chip6_phy_init_ctrl[settingCrystal];
  uint32_t megahertz = 40U;
  if(crystal == 1U) { megahertz = 26U; }
  if(crystal == 2U) { megahertz = 24U; }
  const uint32_t period = (count << 4U) / megahertz;
  if(period == 0U) { return; }
  const uint32_t old = state[1];
  if(old == 0U) {
    state[1] = period;
    return;
  }
  const uint32_t difference = (old < period) ? period - old : old - period;
  if(difference < 512U) { state[1] = (old * 3U + period * 5U) >> 3U; }
}

void pm_set_sleep_cycles(uint32_t cycles) {
  reg(rtcSleepUntil) = cycles + reg(rtcCounter);
  calibrationFits = (cycles > sleepUntilSpare) ? 1U : 0U;
}

// `baseband` 4 powers the baseband down.
void pm_sleep_opt(uint32_t baseband, uint32_t /*unused*/, uint32_t options, uint32_t mode) {
  const uint8_t supply = chip6_phy_init_ctrl[settingSleepSupply];
  if(supply == 0U) {
    clearBits(rtcSupply, 3U);
  } else if(supply == 1U) {
    options |= 1U << 5U;
  } else if(supply == 2U) {
    setBits(rtcSupply, 3U);
  }
  reg(rtcMask) = 0U;
  reg(rtcBaseband) = baseband;
  reg(rtcSleepOptions) = options;
  writeAnalog(119U, 0U, 28U, 40U);
  setField(0x600005c8U, 3U << 16U, 1U << 16U);
  ets_delay_us(1U);
  writeAnalog(119U, 0U, 28U, 8U);
  setField(0x600005e8U, 3U << 23U, 1U << 23U);
  writeAnalog(98U, 1U, 3U, 1U);
  if(mode == modeModem) {
    writeAnalogField(108U, 2U, 0U, 0U, 0U, 0U);
    writeAnalog(101U, 4U, 0U, 6U);
    reg(rtcPower) = 0xd6000000U;
  } else {
    reg(rtcPower) = 0x50000000U;
  }
}

void pm_wakeup_opt(uint32_t options, uint32_t level) {
  setField(rtcWakeOptions, 0x3fU, options);
  setField(rtcWakeLevel, 1U, level);
}

int32_t get_chip_version() {
  if(chipVersion == -1) {
    const bool ex = (reg(fuseFlags) & fuseFlagEx) != 0U;
    chipVersion = static_cast<int32_t>((reg(ex ? fuseMac : fuseMac2) >> 24U) & 0xfU);
  }
  return chipVersion;
}

namespace {

  constexpr uint32_t optionsLowPower = 0x00800000U;
  constexpr uint32_t optionsPowered = 0x00800050U;

}  // namespace

void pm_sleep_opt_bb_off(uint32_t mode) {
  const bool powered = get_chip_version() != 2 || chip6_phy_init_ctrl[settingBasebandPower] == 2U;
  pm_sleep_opt(4U, 0U, powered ? optionsPowered : optionsLowPower, mode);
}

void pm_sleep_opt_bb_on(uint32_t mode) {
  const bool powered = get_chip_version() != 2 || chip6_phy_init_ctrl[settingBasebandPower] == 2U;
  pm_sleep_opt(0U, 0U, powered ? optionsPowered : optionsLowPower, mode);
}

void pm_set_pll_xtal_wait_time() {
  const int32_t version = get_chip_version();
  reg(rtcWaitTimes) = (version == 0 || version == 1) ? 0xc8064U : 0x3203cU;
}

// Turns the SDIO slave's clock off; 1, with the clock left on, while a host is using it.
uint32_t pm_sdio_nidle() {
  constexpr uint32_t sdioState = 0x60000b3cU;
  constexpr uint32_t sdioBus = 0x60000b58U;
  constexpr uint32_t busIdle = 0x2011U;
  constexpr uint32_t stateIdleMask = 0x3ffc0000U;
  constexpr uint32_t stateIdle = (3U << 18U) | (2U << 20U);
  const uint32_t gated = reg(systemClockGate) & ~gateSdio;
  if((reg(0x60000318U) & (1U << 18U)) == 0U) { return 0U; }
  if(reg(sdioBus) != busIdle) { return 1U; }
  if((reg(sdioState) & stateIdleMask) != stateIdle) { return 1U; }
  if((reg(sdioState) & stateIdleMask) != stateIdle) { return 1U; }
  if(reg(sdioBus) != busIdle) { return 1U; }
  reg(systemClockGate) = gated;
  return 0U;
}

// Which parts of the RAM light sleep keeps powered on an ESP8266EX.
void chg_lslp_mem_opt_8266(uint32_t low, uint32_t middle, uint32_t high) { sleepMemory = static_cast<uint16_t>((low & 0xfU) | ((middle & 3U) << 4U) | ((high & 0x3fU) << 6U)); }

// Starts light sleep and returns after waking; 1 when the sleep cannot start. In RAM, as the flash
// is not readable while the chip falls asleep.
uint32_t IRAM_ATTR pm_goto_sleep(uint32_t mode) {
  const uint32_t memory = sleepMemory;
  const bool ex = (reg(fuseFlags) & fuseFlagEx) != 0U;
  if(mode != modeLight && mode != modeLightKeepBaseband) { return 1U; }
  refusedBySdio = static_cast<uint8_t>(pm_sdio_nidle());
  refused = static_cast<uint8_t>(static_cast<uint32_t>(refusedBySdio) | (static_cast<uint32_t>(calibrationFits) & periodic_cal_flag));
  if(refused != 0U) { return 1U; }
  bbpll_cal_flag = 1U;
  reg(rtcClearCause) = 0xffffffffU;
  if(ex) {
    setField(systemMemory, 0xfU << 16U, (memory & 0xfU) << 16U);
    setField(systemMemory, 3U << 12U, ((memory >> 4U) & 3U) << 12U);
    setField(systemMemory2, 0x3fU, (memory >> 6U) & 0x3fU);
  }
  setBits(rtcControl, rtcControlSleep);
  setField(0x60000d40U, 3U << 2U, 2U << 2U);
  for(uint32_t i = 0U; i < 100U; i++) { asm volatile(""); }
  if(ex) {
    while((reg(rtcCause) & 3U) == 0U) {}
    clearBits(systemMemory, 0xfU << 16U);
    clearBits(systemMemory, 3U << 12U);
    clearBits(systemMemory2, 0x3fU);
    refusedByHardware = static_cast<uint8_t>(reg(rtcCause) & 2U);
  }
  return 0U;
}

void pm_wait4wakeup(uint32_t mode) {
  if(!isLight(mode) || refused != 0U) { return; }
  while((reg(rtcCause) & 3U) == 0U) {}
  refusedByHardware = static_cast<uint8_t>(reg(rtcCause) & 2U);
}

void IRAM_ATTR clockgate_watchdog(int enable) {
  if(enable != 0) {
    clearBits(systemClockGate, gateWatchdog);
  } else {
    setBits(systemClockGate, gateWatchdog);
  }
}

void pm_open_rf() {
  reg(rtcPower) = 0xfe000000U;
  reg(rtcBaseband) = 0U;
  reg(rtcSleepOptions) = 1U << 24U;
  clearBits(0x600005c8U, 3U << 16U);
}

void pm_sleep_set_mac() {
  reg(macCoexistence) = 0x3333U;
  setField(macPower, 3U << 22U, 2U << 22U);
  setField(macPower, 3U << 24U, 2U << 24U);
  setField(macPower, 3U << 28U, 2U << 28U);
  setField(macPower, 3U << 30U, 2U << 30U);
  clearBits(macTransmitter, 1U << 31U);
}

// Which frames the MAC asks the Bluetooth chip for the antenna for.
void pm_unmask_bt(uint32_t priority) {
  static const uint32_t masks[] PROGMEM = { 0U, 0x3333U, 0x40001110U, 0x40001550U, 0x40003330U, 0x40003660U };
  if(priority < 6U) { reg(macCoexistence) = pgm_read_dword(&masks[priority]); }
}

void pm_set_wakeup_mac() {
  if(sharesAntenna()) {
    pm_unmask_bt(chip6_phy_init_ctrl[settingCoexistencePriority]);
  } else {
    reg(macCoexistence) = 0U;
  }
  clearBits(macPower, 3U << 30U);
  clearBits(macPower, 3U << 28U);
  clearBits(macPower, 3U << 24U);
  clearBits(macPower, 3U << 22U);
  setBits(macTransmitter, 1U << 31U);
}

// Waits, 10 ms at the most, until the MAC neither receives nor sends.
void pm_check_mac_idle() {
  ets_delay_us(20U);
  for(uint32_t i = 0U; i < macIdleTries; i++) {
    if((reg(macReceiveState) & 0xfU) == 0U && ((reg(macTransmitState) >> 12U) & 0xfU) == 0U) { return; }
    ets_delay_us(2U);
  }
}

// Asleep, the Bluetooth chip has the antenna.
void pm_set_sleep_btco() {
  if(!sharesAntenna()) { return; }
  setField(pinGpio3, pinFunction, 0x30U);
  clearBits(pinGpio0, pinFunction);
  if(chip6_phy_init_ctrl[settingCoexistencePriority] >= 2U) { drivePins(!sharesInverted()); }
}

// Awake, the MAC drives the pins itself from priority 2 up.
void pm_set_wakeup_btco() {
  if(!sharesAntenna()) { return; }
  const uint8_t priority = chip6_phy_init_ctrl[settingCoexistencePriority];
  if(priority >= 2U) {
    setField(pinGpio3, pinFunction, 0x20U);
    setField(pinGpio0, pinFunction, 0x20U);
    return;
  }
  setField(pinGpio3, pinFunction, 0x30U);
  clearBits(pinGpio0, pinFunction);
  drivePins((priority == 1U) != sharesInverted());
}

void pm_set_sleep_mode(uint32_t mode) {
  noise_check_loop(1, 0);
  setBits(phyControl, phyControlStop);
  pm_set_pll_xtal_wait_time();
  if(mode != modeCalibration) {
    sleep_mode_flag = 1U;
    if(mode == modeLight) {
      pm_sleep_opt_bb_off(mode);
    } else if(mode == modeLightKeepBaseband || mode == modeModem) {
      pm_sleep_opt_bb_on(mode);
    }
  }
  setField(macTimer, 0xfffU, 2U);
  clearBits(macTimer, 1U << 30U);
  setBits(macTimer, 1U << 31U);
  setField(macPower, 3U << 22U, 2U << 22U);
  pm_set_sleep_btco();
  pm_sleep_set_mac();
  pm_check_mac_idle();
  if(mode == modeModem && chip6_phy_init_ctrl[settingModemAnalog] == 255U) {
    setBits(0x60000594U, 1U);
    reinterpret_cast<void (*)(uint32_t, uint32_t, uint32_t)>(g_phyFuns[43])(6U, 1U, 2U);
    clearBits(0x60000594U, 1U);
  }
  if(sleepsRadio(mode)) { clearBits(systemClockGate, gateRadio); }
}

// Wakes from `mode`; `again` when the sleep did not start. A calibration that fell due runs here,
// in a short stop of its own.
void pm_wakeup_init(uint32_t mode, uint32_t again) {
  if(isLight(mode) && again == 0U && refused == 0U && refusedByHardware == 0U) { change_bbpll160(); }
  setField(0x60000d40U, 3U << 2U, 1U << 2U);
  setBits(systemClockGate, gateSdio);
  if(sleepsRadio(mode)) { setBits(systemClockGate, gateRadio); }
  reg(macTimer) = 0x80000fffU;
  clearBits(macPower, 3U << 22U);
  if(sleepsRadio(mode)) {
    sleep_set_rxpbus(0U);
    writeAnalog(98U, 1U, 3U, 241U);
    writeAnalog(98U, 1U, 11U, 128U);
    pm_open_rf();
    if(mode == modeModem) {
      writeAnalog(101U, 4U, 0U, 198U);
      writeAnalogField(108U, 2U, 0U, 0U, 0U, 1U);
    }
    constexpr uint32_t waking = 1U << 27U;        // has the driver restore rather than calibrate
    chip6_sleep_params |= waking;
    (void)register_chipv6_phy(nullptr);
    ets_delay_us(10U);
    chip6_sleep_params &= ~waking;
  } else {
    ets_delay_us(10U);
  }
  clearBits(phyControl, phyControlStop);
  setBits(phyRestart, 1U);
  clearBits(phyRestart, 1U);
  if((reg(macWakeState) & 2U) != 0U) {
    ets_delay_us(2U);
    setField(phyReset, 0x3ffU, 241U);
    setField(phyReset, 0x3ffU, 240U);
    ets_delay_us(2U);
  }
  adc_rand_noise = get_adc_rand();
  pm_set_wakeup_btco();
  pm_set_wakeup_mac();
  if(isLight(mode) && again == 0U && refusedBySdio == 0U && periodic_cal_flag == 1U && calibrationFits == 1U) {
    periodic_cal_flag = 0U;
    calibrationFits = 0U;
    if((chip6_phy_init_ctrl[settingCalibration] & 2U) == 0U) {
      pm_set_sleep_mode(modeCalibration);
      periodic_cal(do_pwctrl_flag);
      pm_wakeup_init(modeCalibration, 0U);
    }
  }
  sleep_mode_flag = 0U;
}

void sleep_opt_8266(uint32_t baseband, uint32_t power, uint32_t options) {
  reg(rtcMask) = 0U;
  reg(rtcBaseband) = baseband;
  reg(rtcSleepOptions) = options;
  reg(rtcPower) = power;
}

void sleep_opt_bb_on_8266() { sleep_opt_8266(0U, 0U, get_chip_version() == 2 ? optionsLowPower : optionsPowered); }

// Sleeps 1000 RTC cycles, which resets the analog part, and puts the RTC registers back to their
// values at power up.
void sleep_reset_analog_rtcreg_8266() {
  reg(rtcClearCause) = 0xffffffffU;
  sleep_opt_bb_on_8266();
  pm_wakeup_opt(8U, 0U);
  pm_set_pll_xtal_wait_time();
  pm_set_sleep_cycles(1000U);
  setBits(rtcControl, rtcControlSleep);
  pm_wait4wakeup(modeLightKeepBaseband);
  pm_open_rf();
  struct Default {
    uint8_t offset;
    uint32_t value;
  };
  static const Default defaults[] PROGMEM = {
    { 0x00U, 0x0019c06aU },
    { 0x04U, 0xfffU },
    { 0x08U, 0U },
    { 0x0cU, 0x000640c8U },
    { 0x10U, 0xf0000000U },
    { 0x18U, 4U },
    { 0x20U, 0U },
    { 0x40U, 0U },
    { 0x44U, 0U },
    { 0x48U, 0x20302020U },
    { 0x4cU, 0x20500000U },
    { 0x58U, 0U },
    { 0x5cU, 7U },
    { 0x60U, 7U },
    { 0x64U, 0U },
    { 0x68U, 0U },
    { 0x74U, 0U },
    { 0x80U, 0U },
    { 0x90U, 0U },
    { 0x94U, 0U },
    { 0x98U, 0U },
    { 0x9cU, 0U },
    { 0xa0U, 0U },
    { 0xa8U, 0U },
    { 0xacU, 0U },
    { 0xb0U, 0U },
    { 0xb4U, 0U },
  };
  for(const Default& entry : defaults) { reg(rtc + pgm_read_byte(&entry.offset)) = pgm_read_dword(&entry.value); }
}

}  // extern "C"

#endif
