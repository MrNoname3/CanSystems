#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy_chip_v6.o, in source, the bringing up: the settings, the clocks, the RTC memory
// that keeps the calibration through deep sleep, and the order it all happens in.
#ifndef NONOSDK22x_190703
#error "esp8266PhyInit replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266PhyChip.hpp"

#include <string.h>

using namespace Esp8266Phy;

struct PhyOperations {
  void (*initRf)(int channel, uint32_t argument);  // cppcheck-suppress unusedStructMember
  int (*changeChannel)(uint32_t frequency, int calibrate, int unused);  // cppcheck-suppress unusedStructMember
  void (*selectChannel)(int channel);  // cppcheck-suppress unusedStructMember
  int (*deleteChannel)();  // cppcheck-suppress unusedStructMember
  void (*enableAgc)();  // cppcheck-suppress unusedStructMember
  void (*disableAgc)();  // cppcheck-suppress unusedStructMember
  int (*initBaseband)();  // cppcheck-suppress unusedStructMember
  void (*setSense)();  // cppcheck-suppress unusedStructMember
};

extern "C" {
void** phy_get_romfuncs();
void fix_cache_bug();
void ets_update_cpu_frequency(uint32_t megahertz);
void gpio_output_set(uint32_t set, uint32_t clear, uint32_t enable, uint32_t disable);
void Uart_Init(uint8_t uart);
void uart_buff_switch(uint8_t uart);

void register_phy_ops(const PhyOperations* table);
void register_get_phy_addr(const PhyOperations* table);
uint32_t get_chip_version();
void pm_set_sleep_cycles(uint32_t cycles);
void pm_wakeup_opt(uint32_t cause, uint32_t mask);
void pm_wait4wakeup(uint32_t mode);
void pm_set_sleep_mode(uint32_t mode);
void pm_wakeup_init(uint32_t mode, uint32_t again);

void chip_v6_rf_init(int channel, uint32_t argument);
void chip_v6_set_chan(int channel);
void chip_v6_set_chan_wakeup_exit(uint32_t channel);
int chip_v6_unset_chanfreq();
void chip_v6_set_sense();
void rom_chip_v5_enable_cca();
void rom_chip_v5_disable_cca();
void ram_rxiq_cover_mg_mp();
void ram_cal_tos_v60();
void ram_pbus_debugmode();
void ram_chip_v6_rx_init();
void ram_get_fm_sar_dout();
void ram_restart_cal();
void ram_rxiq_get_mis();
void ram_ana_inf_gating_en();
void ram_rfcal_txiq(PhyCalibration* state, int8_t* result, uint32_t gain, uint32_t tone, uint32_t attenuation, uint32_t a, uint32_t b, uint32_t c);
void rc_cal();
void init_cal_dcoffset(uint32_t* flags, uint16_t* offsets);
void txpwr_offset(int offset);
void tx_pwctrl_bg_init();
void low_power_set(uint32_t on, uint32_t gain, int attenuation);

int ram_get_noisefloor();
void ram_set_noise_floor(int noise);
void ram_start_noisefloor(uint32_t samples);
void ram_tx_mac_enable();
void ram_tx_mac_disable();
int chip_v6_set_chanfreq(uint32_t frequency, int calibrate, int unused);
int chip_v6_initialize_bb();
void chip_v6_set_chan_misc(uint32_t channel);
int rtc_mem_recovery(void* first, const void* last, uint32_t offset);
bool rtc_mem_check(int check);
void write_data_to_rtc(const uint8_t* data);

void (**g_phyFuns)();
PhySettings chip6_phy_init_ctrl;
PhyCalibration chip6_sleep_params;
int16_t phy_freq_offset;
uint32_t adc_rand_noise;
uint32_t check_result;
uint8_t rx_table_renew_en;                        // the receiver's gain table has to be measured
uint8_t init_rf_no_cal;
uint8_t periodic_cal_flag;
uint8_t bbpll_cal_flag;
}

namespace {

  constexpr uint32_t rtcMemory = 0x60001000U;     // its first 27 words: the calibration and a checksum
  constexpr uint32_t rtcWords = 26U;
  constexpr uint32_t rtcChecksum = rtcMemory + rtcWords * 4U;
  constexpr uint32_t rtcChipId = rtcMemory + 0x60U;
  constexpr uint32_t rtcChipId2 = rtcMemory + 0x64U;
  constexpr uint32_t rtcOption = rtcMemory + 0x6cU;  // the wakes counted, and how to start after the next
  constexpr uint32_t rtcVersion = rtcMemory + 0x7cU;
  constexpr uint32_t rtcResetCause = rtcMemory + 0x100U;
  constexpr uint32_t deepSleepReset = 5U;

  constexpr uint32_t rtcControl = 0x60000700U;
  constexpr uint32_t systemClock = 0x3ff00014U;
  constexpr uint32_t rfClock = 0x60000d40U;
  constexpr uint32_t agcTimer = 0x3ff20400U;
  constexpr uint32_t carrierSense = 0x60009b64U;

  constexpr uint32_t optionCalibrate = 1U;
  constexpr uint32_t optionRfOff = 4U;
  constexpr uint32_t optionNoCalibration = 2U;

  constexpr uint32_t gainTableWords = 125U;
  constexpr size_t initDataTail = 128U;           // the RTC memory's image follows the init data

  bool registered;

  const PhyOperations operations = { chip_v6_rf_init, chip_v6_set_chanfreq, chip_v6_set_chan, chip_v6_unset_chanfreq, rom_chip_v5_enable_cca, rom_chip_v5_disable_cca, chip_v6_initialize_bb, chip_v6_set_sense };

  void setRom(Rom function, void (*replacement)()) { g_phyFuns[static_cast<size_t>(function)] = replacement; }
  template<typename Function>
  void setRom(Rom function, Function* replacement) { setRom(function, reinterpret_cast<void (*)()>(replacement)); }

  uint32_t wordsBetween(const void* first, const void* last) { return (reinterpret_cast<uintptr_t>(last) - reinterpret_cast<uintptr_t>(first)) / 4U + 1U; }

  uint8_t* changesStart(PhyCalibration& state) { return reinterpret_cast<uint8_t*>(&state) + offsetof(PhyCalibration, powerOffset); }

  // The calibration's results lie in the RTC memory as two pieces: up to powerOffset, which stays, and
  // from there to powerChange, which follows the work.
  void saveCalibration() {
    PhyCalibration& state = chip6_sleep_params;
    state.savedLength = static_cast<uint32_t>(rtc_mem_backup(&state, &state.reserved83, 0U));
    saveCalibrationChanges();
  }

  bool usesPins(uint8_t mode) { return mode == 1U || mode == 3U || mode == 4U || mode == 5U; }

  // Tells a Bluetooth chip on GPIO0 and GPIO3 who has the antenna: always opposite levels.
  void drivePins(bool gpio0) {
    gpio_output_set(gpio0 ? 1U : 0U, gpio0 ? 0U : 1U, 1U, 0U);
    gpio_output_set(gpio0 ? 0U : 8U, gpio0 ? 8U : 0U, 8U, 0U);
  }

  // The pins of the crystal another chip shares, of a Bluetooth chip and of an antenna switch.
  void configurePins() {
    constexpr uint32_t function = 0x130U;
    const PhySettings& settings = chip6_phy_init_ctrl;
    const uint8_t mode = settings.coexistence;
    const uint8_t protocol = settings.coexistenceProtocol;
    if(settings.sharedCrystal == 2U) { setField(0x600007a0U, 0x6bU, 0x69U); }
    if(!usesPins(mode)) {
      if(settings.dualAntenna == 3U) {
        setField(0x60000834U, function, 0x20U);
      } else if(settings.dualAntenna == 2U) {
        setField(0x60000814U, function, 0x20U);
      }
      return;
    }
    const bool swapped = mode == 3U || mode == 5U;
    uint32_t signals = 0U;
    if(protocol == 3U || protocol == 5U) {
      signals = swapped ? 0x03ed0000U : 0x03de0000U;
    } else if(protocol >= 2U) {
      signals = swapped ? 0x010d0000U : 0x010e0000U;
    }
    reg(0x60000300U) = signals;
    setField(0x60000808U, 0x1f0U, 0x30U);
    setField(0x6000080cU, 0x1f0U, 0x30U);
    setField(0x60000814U, function, (protocol < 2U) ? 0x30U : 0x20U);
    setField(0x60000834U, function, (protocol < 2U) ? 0U : 0x20U);
    if(protocol < 2U) { drivePins((protocol == 1U) == (mode < 4U)); }
  }

  void configureAntenna() {
    const PhySettings& settings = chip6_phy_init_ctrl;
    uint32_t first = 0U;
    uint32_t second = 0U;
    if(settings.coexistence == 1U || settings.coexistence == 3U) {
      first = 0x01010101U;
      second = 0x04010101U;
    } else if(settings.coexistence == 4U || settings.coexistence == 5U) {
      first = 0x04040404U;
      second = 0x01040404U;
    } else if(settings.dualAntenna == 2U) {
      first = 0x04010104U;
      second = 0x04040404U;
    } else if(settings.dualAntenna == 3U) {
      first = 0x01040401U;
      second = 0x01010101U;
    }
    if(first != 0U) {
      reg(0x60009d60U) = first;
      reg(0x60009d64U) = second;
    }
    setBits(0x60009b00U, 0x800000U);
    setField(0x60009b08U, 0x3c00U, 0x800U);
    reg(0x60009a28U) = 2U;
  }

  // The PLL's divider for the crystal and its fine tuning; it takes effect over a short sleep.
  void setPll() {
    const PhySettings& settings = chip6_phy_init_ctrl;
    reg(rtcControl + 0x24U) = 0xffffffffU;
    writeAnalog(0x6aU, 2U, 8U, 0U);
    reg(rtcControl + 0x0cU) = 0U;
    pm_set_sleep_cycles(3U);
    reg(rtcControl + 0x40U) = 0U;
    reg(rtcControl + 0x44U) = 0U;
    clearBits(rtcControl + 0xa8U, 1U);
    const uint32_t options = reg(rtcControl);
    reg(rtcControl) = 0x800070U;
    pm_wakeup_opt(8U, 0U);
    const uint32_t control = reg(rtcControl + 8U);
    if(settings.crystal == 1U) {
      writeAnalog(0x67U, 4U, 1U, 0x88U);
      writeAnalog(0x67U, 4U, 2U, 0x91U);
    } else if(settings.crystal == 2U) {
      writeAnalogField(0x67U, 4U, 2U, 7U, 5U, 2U);
    }
    writeAnalogField(0x67U, 4U, 4U, 4U, 0U, ((settings.frequencyCorrection & 3U) == 1U) ? 0x14U : 0x13U);
    if((settings.frequencyCorrection & 1U) == 0U) {
      writeAnalogField(0x77U, 0U, 0xfU, 3U, 3U, 1U);
      writeAnalogField(0x77U, 0U, 0x18U, 0U, 0U, 1U);
      writeAnalogField(0x77U, 0U, 0x1cU, 0U, 0U, 0U);
    } else {
      // The fraction's high and low half. The SDK leaves the low one out of the call, where its register happens to hold it.
      rom(Rom::gateAnalog, 1U, ((settings.frequencyCorrection & 2U) != 0U) ? 0xc6186U : 0xd0000U, 0xc6186U);
      writeAnalogField(0x77U, 0U, 0x1cU, 6U, 6U, 1U);
      writeAnalogField(0x77U, 0U, 0x1cU, 5U, 5U, 1U);
      ets_delay_us(5U);
    }
    reg(rtcControl + 8U) = control | 0x100000U;
    pm_wait4wakeup(1U);
    reg(rtcControl) = options;
  }

  // The boot loader's baud rate counts on a 40 MHz crystal: a UART in use is set up again.
  void configureCrystal() {
    const PhySettings& settings = chip6_phy_init_ctrl;
    if(settings.crystal == 0U && (settings.frequencyCorrection & 1U) == 0U) { return; }
    if((chip6_sleep_params.flags & PhyCalibration::waking) != 0U) { return; }
    setField(rfClock, 0xcU, 8U);
    setPll();
    if((reg(0x60000318U) & 0x40000U) != 0U && (reg(0x60000318U) >> 29U) == 2U && (reg(0x60000820U) & 0x100U) != 0U) {
      Uart_Init(1U);
      uart_buff_switch(1U);
    }
  }

  void configureBasebandBus() {
    setField(0x60000598U, 0x0fe00000U, 0x01800000U);
    setField(0x6000059cU, 0x0fe00000U, 0x01800000U);
    setField(0x60000594U, 0xe0000000U, 0xc0000000U);
    setField(0x60000598U, 0x001fc000U, 0x001f4000U);
    setField(0x600005a0U, 0x00ff0000U, 0x00ab0000U);
    setField(0x600005c8U, 0x0000ff00U, 0x00000100U);
    setField(0x60000598U, 0x0000007fU, 0x00000047U);
  }

  // Leaves the RF off: it only takes the least current.
  void leaveRfOff() {
    register_get_phy_addr(&operations);
    reg(rtcControl + 0x10U) = 0xd6000000U;
    writeAnalogField(0x62U, 1U, 3U, 7U, 4U, 0U);
    writeAnalogField(0x65U, 4U, 0U, 6U, 6U, 0U);
    writeAnalogField(0x65U, 4U, 0U, 7U, 7U, 0U);
    if(chip6_phy_init_ctrl.vdd33 == 0xffU) {
      clearBits(0x600005e8U, 0x08000000U);
      setBits(0x60000594U, 1U);
      force(6U, 1U, 2U);
      clearBits(0x60000594U, 1U);
    }
    clearBits(0x3ff00018U, 0x038f0000U);
    writeAnalog(0x6aU, 2U, 0U, 0x25U);
    rom(Rom::initSar);
  }

  // The settings lie in the init data in the same order, some in a denser form.
  void takeSettings(const uint8_t* data) {
    PhySettings& settings = chip6_phy_init_ctrl;
    uint8_t* bytes = reinterpret_cast<uint8_t*>(&settings);
    settings.version = data[0];
    settings.versionFlag = (static_cast<uint32_t>(data[1]) >> 1U) & 1U;
    std::copy_n(&data[2], sizeof(settings.gainSteps), reinterpret_cast<uint8_t*>(&settings.gainSteps[0]));
    for(size_t i = 0U; i < 3U; i++) {
      settings.receiveLevel[i] = static_cast<int8_t>(data[17U + i]);
      settings.receiveLevel2[i] = static_cast<int8_t>(data[17U + i] + data[20U + i]);
      settings.receiveLevel3[i] = -30;
    }
    settings.spurFrequency = data[26];
    settings.spurDivider = data[27];
    settings.spurChannels = static_cast<uint16_t>(data[29] | ((static_cast<uint32_t>(data[28]) & 0x3fU) << 8U));
    for(size_t i = 0U; i < sizeof(settings.powerLimit); i++) { settings.powerLimit[i] = (data[30U + i] > 5U) ? 0U : data[30U + i]; }
    std::copy_n(&data[34], sizeof(settings.targetPower) + sizeof(settings.targetPowerIndex), &bytes[offsetof(PhySettings, targetPower)]);
    settings.crystal = data[48];
    std::copy_n(&data[49], 8U, &bytes[offsetof(PhySettings, sdio)]);
    settings.spurFrequency2 = data[64];
    settings.spurDivider2 = data[65];
    settings.spurChannels2 = static_cast<uint16_t>(data[67] | ((static_cast<uint32_t>(data[66]) & 0x3fU) << 8U));
    std::copy_n(&data[68], 7U, &bytes[offsetof(PhySettings, spurFrequencyHigh)]);
    settings.edgeLowIndex = std::min<uint8_t>(data[75] & 0xfU, 5U);
    settings.edgeLowWidth = (static_cast<uint32_t>(data[75]) >> 4U) & 7U;
    settings.edgeLowInterpolate = data[75] >> 7U;
    settings.edgeHighIndex = std::min<uint8_t>(data[76] & 0xfU, 5U);
    settings.edgeHighWidth = (static_cast<uint32_t>(data[76]) >> 4U) & 7U;
    settings.edgeInterpolate = data[76] >> 7U;
    settings.edge1m2mLow = data[77] & 0xfU;
    settings.edge1m2mHigh = data[77] >> 4U;
    std::copy_n(&data[78], 37U, &bytes[offsetof(PhySettings, transmitTest)]);
    settings.reserved93 = 1U;
  }

  // Init data can write one register, or set the level the channel counts as busy at.
  void applyPatch() {
    const PhySettings& settings = chip6_phy_init_ctrl;
    if(settings.patch == 2U) {
      uint32_t address = 0U;
      uint32_t value = 0U;
      memcpy(&address, &settings.patchAddress[0], sizeof(address));
      memcpy(&value, &settings.patchValue[0], sizeof(value));
      reg(address) = value;
    } else if(settings.patch == 3U || settings.patch == 4U) {
      setField(carrierSense, 0xff000U, static_cast<uint32_t>(settings.patchAddress[0]) << 12U);
      if(settings.patch == 4U) { setBits(0x60009d68U, 0x40000U); }
    }
    if(settings.clearTimer == 2U) { reg(agcTimer) = 0x55555555U; }
  }

  // Whether the saved calibration may be used: how the chip starts, and what the settings and the
  // RTC memory ask for.
  struct Start {
    bool cold;                                    // the first start, and not out of deep sleep
    bool partly;                                  // of the calibration, take the capacitors and the noise floor alone
    bool wholly;                                  // take all of it
    bool rfOff;
    bool otherChip;                               // the calibration is another chip's
    uint32_t chipId;
    uint32_t chipId2;
  };

  // Reads how to start, stores the init data's calibration on a cold start, and counts the wake.
  Start startMode(const uint8_t* savedImage) {
    PhySettings& settings = chip6_phy_init_ctrl;
    if(settings.powerUpCalibration == 2U) { settings.powerUpCalibration = 1U; }
    uint32_t powerUp = reg(rtcControl + 0x3cU) & 0xffU;
    if(powerUp == 0U) { powerUp = settings.powerUpCalibration; }
    const bool slept = (reg(rtcControl + 0x14U) & 7U) == 2U && !registered && reg(rtcResetCause) == deepSleepReset;
    Start start = {};
    start.cold = !registered && !slept;
    start.partly = powerUp == 0U || powerUp == optionCalibrate;
    start.wholly = powerUp == optionNoCalibration;
    if(start.cold && (start.partly || start.wholly)) { write_data_to_rtc(savedImage); }
    if(!registered) {
      start.chipId = reg(0x3ff00054U) & 0x0fffffffU;
      start.chipId |= (reg(0x3ff00058U) & 0xf000U) << 16U;
      start.chipId2 = reg(0x3ff0005cU) & 0x00ffffffU;
      start.chipId2 |= reg(0x3ff00050U) & 0xff000000U;
      start.otherChip = start.chipId != reg(rtcChipId) || start.chipId2 != reg(rtcChipId2);
    }
    const uint32_t option = (reg(rtcOption) >> 16U) & 0xffU;
    if(registered) { return start; }

    uint32_t wakes = 0U;
    if(slept) {
      if(option == optionNoCalibration) { start.wholly = true; }
      start.rfOff = option == optionRfOff;
      const uint32_t before = reg(rtcOption) & 0xffffU;
      if(settings.deepSleepCalibration == 0U || option != 0U) {
        wakes = (before + 1U) & 0xffffU;
      } else if(before < settings.deepSleepCalibration) {
        start.wholly = true;
        wakes = before + 1U;
      }
    }
    setField(rtcOption, 0xffffU, wakes);
    return start;
  }

  // Takes the calibration the RTC memory keeps, and drops the parts to measure again; false when it
  // may not be used or is damaged.
  bool restoreCalibration(const Start& start) {
    PhyCalibration& state = chip6_sleep_params;
    const bool wanted = registered ? ((state.flags & PhyCalibration::allDone) != PhyCalibration::allDone) : ((start.partly || start.wholly) && !start.rfOff);
    if(!wanted || rtc_mem_check(1) || start.otherChip) { return false; }
    state.savedLength = static_cast<uint32_t>(rtc_mem_recovery(&state, &state.reserved83, 0U));
    (void)rtc_mem_recovery(changesStart(state), &state.powerChange, state.savedLength);
    if(registered) { return true; }
    if(start.wholly) {
      if(start.cold) { state.flags &= ~PhyCalibration::targetPowerDone; }
    } else if(start.partly) {
      state.flags = PhyCalibration::capacitorDone | PhyCalibration::noiseDone;
    }
    return true;
  }

  void storeCalibration(const Start& start) {
    saveCalibration();
    reg(rtcChipId) = start.chipId;
    reg(rtcChipId2) = start.chipId2;
    (void)rtc_mem_check(0);
    chip6_sleep_params.flags |= PhyCalibration::started;
  }

  // Puts the PHY's own functions in the place of the boot ROM's.
  void replaceRomFunctions() {
    g_phyFuns = reinterpret_cast<void (**)()>(phy_get_romfuncs());
    setRom(Rom::coverReceiveIq, ram_rxiq_cover_mg_mp);
    setRom(Rom::calibrateToneOffset, ram_cal_tos_v60);
    setRom(Rom::pbusDebugMode, ram_pbus_debugmode);
    setRom(Rom::initReceive, ram_chip_v6_rx_init);
    setRom(Rom::getNoiseFloor, ram_get_noisefloor);
    setRom(Rom::setNoiseFloor, ram_set_noise_floor);
    setRom(Rom::startNoiseFloor, ram_start_noisefloor);
    setRom(Rom::getSarOutput, ram_get_fm_sar_dout);
    setRom(Rom::restartCalibration, ram_restart_cal);
    setRom(Rom::enableMacTransmit, ram_tx_mac_enable);
    setRom(Rom::getReceiveIqMismatch, ram_rxiq_get_mis);
    setRom(Rom::gateAnalog, ram_ana_inf_gating_en);
    setRom(Rom::disableMacTransmit, ram_tx_mac_disable);
  }

}  // namespace

extern "C" {

void ram_tx_mac_enable() {}
void ram_tx_mac_disable() {}

// Copies the words from `first` to the one `last` is in to the RTC memory; returns their bytes.
int rtc_mem_backup(const void* first, const void* last, uint32_t offset) {
  const uint32_t* source = static_cast<const uint32_t*>(first);
  const uint32_t words = wordsBetween(first, last);
  for(uint32_t i = 0U; i < words; i++) { reg(rtcMemory + offset + i * 4U) = source[i]; }
  return static_cast<int>(words * 4U);
}

int rtc_mem_recovery(void* first, const void* last, uint32_t offset) {
  uint32_t* target = static_cast<uint32_t*>(first);
  const uint32_t words = wordsBetween(first, last);
  for(uint32_t i = 0U; i < words; i++) { target[i] = reg(rtcMemory + offset + i * 4U); }
  return static_cast<int>(words * 4U);
}

// Checks the calibration's checksum, true when it is wrong, or writes it.
bool rtc_mem_check(int check) {
  uint32_t sum = 0U;
  for(uint32_t i = 0U; i < rtcWords; i++) { sum += reg(rtcMemory + i * 4U); }
  if(check != 0) { return reg(rtcChecksum) != ~sum; }
  reg(rtcChecksum) = ~sum;
  return false;
}

// The same for a table whose last word is its checksum.
bool phy_check_data_table(uint32_t* table, int count, int check) {
  uint32_t sum = 0U;
  for(int i = 0; i < count - 1; i++) { sum += table[i]; }
  if(check != 0) { return table[count - 1] != ~sum; }
  table[count - 1] = ~sum;
  return false;
}

void write_data_to_rtc(const uint8_t* data) {
  for(uint32_t i = 0U; i < 32U; i++) {
    uint32_t word = 0U;
    memcpy(&word, &data[i * 4U], sizeof(word));
    reg(rtcMemory + i * 4U) = word;
  }
}

void get_data_from_rtc(uint8_t* data) {
  for(uint32_t i = 0U; i < 32U; i++) {
    const uint32_t word = reg(rtcMemory + i * 4U);
    memcpy(&data[i * 4U], &word, sizeof(word));
  }
}

void phy_afterwake_set_rfoption(uint32_t option) { reg(rtcOption) = (reg(rtcOption) & 0xffffU) | (option << 16U); }

void deep_sleep_set_option(uint32_t option) {
  phy_afterwake_set_rfoption(option);
  (void)rtc_mem_check(0);
}

void phy_set_powerup_option(uint32_t option) { reg(rtcControl + 0x3cU) = option; }

uint32_t phy_get_rand() { return reg(0x3ff20e44U) ^ adc_rand_noise; }

// Eight nibbles of the receiver's noise.
uint32_t get_adc_rand() {
  constexpr uint32_t samples = 0x60009830U;
  uint32_t random = 0U;
  for(uint32_t i = 0U; i < 8U; i++) {
    const uint32_t sample = reg(samples);
    random += ((sample & 3U) + ((sample >> 8U) & 0xcU)) << (i * 4U);
  }
  return random;
}

// Sets the receiver's stages for a wake from sleep, or clears them, and pulses their supply bit.
void sleep_set_rxpbus(uint32_t on) {
  constexpr uint32_t supply = 0x600005e8U;
  setField(0x60000594U, 0x00f00000U, (on == 0U) ? 0U : 0x00300000U);
  setField(0x60000594U, 0xfc000000U, (on == 0U) ? 0U : 0xd8000000U);
  setField(supply, 3U << 23U, 1U << 23U);
  ets_delay_us(1U);
  clearBits(supply, 3U << 23U);
}

// Calibrates the baseband's PLL, with the CPU on 80 MHz meanwhile.
void bbpll_cal(int thorough) {
  const uint32_t clock = reg(systemClock);
  clearBits(systemClock, 1U);
  ets_update_cpu_frequency(80U);
  ets_delay_us(1U);
  setField(rfClock, 0xcU, 8U);
  ets_delay_us((thorough == 0) ? 100U : 1000U);
  setField(rfClock, 0xcU, 4U);
  ets_delay_us(1U);
  reg(systemClock) = clock;
  if((clock & 1U) != 0U) { ets_update_cpu_frequency(160U); }
}

void periodic_cal() {
  uint32_t flags = 0U;                            // measure whatever was done
  do_pwctrl_flag = 0U;
  init_cal_dcoffset(&flags, &chip6_sleep_params.transmitDc[0]);
  saveCalibration();
}

// Calibrates on every second call.
void periodic_cal_top(int /*unused*/) {
  if(periodic_cal_flag == 0U) {
    periodic_cal_flag = 1U;
    return;
  }
  periodic_cal_flag = 0U;
  if((chip6_phy_init_ctrl.calibration & 2U) != 0U) { return; }
  pm_set_sleep_mode(4U);
  if(bbpll_cal_flag == 0U) { bbpll_cal(1); }
  bbpll_cal_flag = 0U;
  periodic_cal();
  pm_wakeup_init(4U, 0U);
}

// Sets the PLL again after a sleep that lost it.
void change_bbpll160() {
  const uint32_t version = get_chip_version();
  const uint8_t power = chip6_phy_init_ctrl.basebandPower;
  if(chip6_phy_init_ctrl.crystal == 0U) { return; }
  if(power == 1U || (power == 0U && version > 1U)) { setPll(); }
}

// The settings of the channel that chip_60_set_channel leaves to others.
void chip_v6_set_chan_misc(uint32_t channel) {
  constexpr uint32_t macWakeState = 0x3ff20c70U;
  const PhyCalibration& state = chip6_sleep_params;
  if((state.flags & PhyCalibration::capacitorDone) != 0U) { set_txcap_reg(&state.channelCapacitor[channel - 1U][0]); }
  if((reg(macWakeState) & 2U) == 0U) { return; }
  int8_t attenuation[6];
  tx_atten_set_interp(channel & 0xffU, &attenuation[0]);
  chip_v6_rxmax_ext(rxmax_ext_level);
  rom(Rom::setNoiseFloor, static_cast<int>(state.noiseFloor));
  ets_delay_us(30U);
}

int chip_v6_set_chanfreq(uint32_t frequency, int /*calibrate*/, int /*unused*/) {
  chip_v6_set_chan(rom<int>(Rom::frequencyToChannel, frequency, 0x80U));
  return 0;
}

// Brings the baseband up, calibrating what the RTC memory did not keep.
int chip_v6_initialize_bb() {
  PhyCalibration& state = chip6_sleep_params;
  const PhySettings& settings = chip6_phy_init_ctrl;
  writeAnalog(0x61U, 1U, 7U, 0x51U);
  configureBasebandBus();
  writeAnalogField(0x77U, 0U, 0x10U, 0U, 0U, 1U);
  rc_cal();
  init_cal_dcoffset(&state.flags, &state.transmitDc[0]);
  if((state.flags & PhyCalibration::targetPowerDone) == 0U) {
    txpwr_offset(0);
    state.flags |= PhyCalibration::targetPowerDone;
  }
  initTransmitCapacitors();
  initTransmitPower(settings.lowPower == 0U);
  const int attenuation = std::max<int>(static_cast<int8_t>(state.attenuation[3][3] + 31), 0);
  ram_rfcal_txiq(&state, &state.transmitIq[0], tx_rf_ana_gain, 0x40U, static_cast<uint32_t>(attenuation), 0U, 0U, 1U);
  if(rx_table_renew_en != 0U) { chip_v6_set_chan(6); }
  configureReceiver();
  setBits(0x3ff20c70U, 2U);
  initNoiseFloor();
  tx_pwctrl_bg_init();
  if((state.flags & PhyCalibration::waking) != 0U) { chip_v6_set_chan_wakeup_exit(state.channel); }
  writeAnalogField(0x77U, 0U, 0xfU, 1U, 1U, 1U);
  low_power_set(settings.lowPower, settings.lowPowerGain, settings.lowPowerAttenuation);
  setContinuousTransmit(settings.transmitTest == 1U);
  return 0;
}

// Brings the whole PHY up, from the calibration in the RTC memory where that may be used.
int register_chipv6_phy(uint8_t* initData) {
  const PhyCalibration& state = chip6_sleep_params;
  const PhySettings& settings = chip6_phy_init_ctrl;
  fix_cache_bug();
  replaceRomFunctions();
  const uint8_t channel = state.channel;
  if(!registered) {
    takeSettings(initData);
    setMostPower(settings.targetPower[0]);
  }
  configureCrystal();
  configureAntenna();
  if(!registered) { configurePins(); }
  setContinuousTransmit(false);
  if(!registered && (settings.frequencyCorrection & 0xcU) != 0U) { phy_freq_offset = static_cast<int16_t>(settings.frequencyOffset * 8); }

  const Start start = startMode(&initData[initDataTail]);
  const bool restored = restoreCalibration(start);
  init_rf_no_cal = (restored && start.wholly) ? 1U : 0U;
  const bool tableWrong = phy_check_data_table(phy_rx_gain_dc_table, gainTableWords, 1);
  rx_table_renew_en = (!tableWrong && (state.flags & PhyCalibration::receiveGainDone) != 0U) ? 0U : 1U;

  if(start.rfOff) {
    leaveRfOff();
  } else {
    register_phy_ops(&operations);
  }
  if(rx_table_renew_en != 0U) { (void)phy_check_data_table(phy_rx_gain_dc_table, gainTableWords, 0); }
  if(!registered) {
    if(!start.rfOff) { storeCalibration(start); }
  } else if((state.flags & PhyCalibration::waking) == 0U) {
    chip_v6_set_chan(channel);
  }
  setField(rtcVersion, 0xffff0000U, 0x04790000U);
  if(!restored && start.cold) { get_data_from_rtc(&initData[initDataTail]); }
  applyPatch();
  if((state.flags & PhyCalibration::waking) != 0U) { sleep_set_rxpbus(1U); }
  registered = true;
  return 0;
}

}  // extern "C"

namespace Esp8266Phy {

  void saveCalibrationChanges() {
    PhyCalibration& state = chip6_sleep_params;
    (void)rtc_mem_backup(changesStart(state), &state.powerChange, state.savedLength);
  }

}  // namespace Esp8266Phy

#endif
