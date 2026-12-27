#pragma once

#include <stddef.h>
#include <stdint.h>

// What the PHY's objects share: registers, settings, calibration results and the boot ROM's functions.
// The two structures are laid out as the SDK's objects read them.

/// @brief The PHY's settings, taken from the 128 bytes of init data.
struct PhySettings {
  uint8_t version = 0;
  uint8_t crystal = 0;                                // 0: 40 MHz, 1: 26 MHz, 2: 24 MHz
  uint8_t versionFlag = 0;
  int8_t gainSteps[15] = {};
  int8_t receiveLevel[3] = {};                         // on channels 1, 6 and 11
  int8_t receiveLevel2[3] = {};
  int8_t receiveLevel3[3] = {};
  uint8_t reserved27 = 0;
  uint8_t spurFrequency = 0;                          // a spur is at frequency / divider MHz and its multiples
  uint8_t spurDivider = 0;
  uint16_t spurChannels = 0;                          // bit 0 is channel 1
  uint8_t powerLimit[4] = {};                          // on channels 1, 11, 13 and 14
  uint8_t targetPower[6] = {};
  uint8_t targetPowerIndex[8] = {};
  uint8_t reserved50 = 0;
  uint8_t sdio = 0;
  uint8_t reserved52 = 0;
  uint8_t coexistence = 0;
  uint8_t coexistenceProtocol = 0;
  uint8_t dualAntenna = 0;
  uint8_t reserved56 = 0;
  uint8_t sharedCrystal = 0;
  uint8_t reserved58 = 0;
  uint8_t spurFrequency2 = 0;
  uint8_t spurDivider2 = 0;
  uint8_t reserved61 = 0;
  uint16_t spurChannels2 = 0;
  uint8_t spurFrequencyHigh = 0;
  uint8_t spurFrequency2High = 0;
  uint16_t spurFrequency3 = 0;                        // in 0.1 MHz above 2400 MHz
  uint16_t spurFrequency4 = 0;
  uint8_t edgeEnable = 0;                             // 802.11b's own power on the band's edges
  uint8_t edgeHighIndex = 0;
  uint8_t edgeLowIndex = 0;
  uint8_t edgeHighWidth = 0;
  uint8_t edgeLowWidth = 0;
  uint8_t edgeInterpolate = 0;
  uint8_t edgeLowInterpolate = 0;
  uint8_t edge1m2mHigh = 0;
  uint8_t edge1m2mLow = 0;
  uint8_t transmitTest = 0;                           // 1: transmit without pause
  uint8_t reserved80[5] = {};
  uint8_t patchAddress[4] = {};                        // a register the init data can write
  uint8_t patch = 0;
  uint8_t reserved90 = 0;
  uint8_t clearTimer = 0;
  uint8_t reserved92 = 0;
  uint8_t reserved93 = 0;
  uint8_t lowPower = 0;
  uint8_t lowPowerGain = 0;
  uint8_t lowPowerAttenuation = 0;
  uint8_t power11bEnable = 0;
  uint8_t power11b[2] = {};
  uint8_t calibration = 0;
  uint8_t basebandPower = 0;
  uint8_t patchValue[4] = {};
  uint8_t reserved106[2] = {};
  uint8_t vdd33 = 0;                                  // in 0.1 V; 255 measures it
  uint8_t deepSleepCalibration = 0;                   // the wakes from deep sleep between two calibrations
  uint8_t channel14Own = 0;                           // channel 14 is at channel14Frequency instead
  uint8_t channel14Frequency[2] = {};                 // in MHz, the low byte first
  uint8_t frequencyCorrection = 0;
  int8_t frequencyOffset = 0;                         // in 8 kHz
  uint8_t powerUpCalibration = 0;
};
static_assert(sizeof(PhySettings) == 116U, "the SDK's objects know the size");
static_assert(offsetof(PhySettings, spurFrequency) == 28U && offsetof(PhySettings, targetPowerIndex) == 42U && offsetof(PhySettings, coexistence) == 53U && offsetof(PhySettings, spurChannels2) == 62U, "layout");
static_assert(offsetof(PhySettings, edgeEnable) == 70U && offsetof(PhySettings, patch) == 89U && offsetof(PhySettings, lowPower) == 94U && offsetof(PhySettings, vdd33) == 108U && offsetof(PhySettings, frequencyCorrection) == 113U, "layout");

/// @brief The calibration's results, which the RTC memory keeps through deep sleep.
struct PhyCalibration {
  static constexpr uint32_t receiveGainDone = 1U << 16U;
  static constexpr uint32_t capacitorDone = 1U << 18U;
  static constexpr uint32_t powerDone = 1U << 20U;
  static constexpr uint32_t noiseDone = 1U << 21U;
  static constexpr uint32_t targetPowerDone = 1U << 22U;
  static constexpr uint32_t allDone = 0xffU << 16U;
  static constexpr uint32_t started = 1U << 25U;
  static constexpr uint32_t waking = 1U << 27U;   // the channel is set later, by chip_v6_set_chan_wakeup_exit
  static constexpr uint32_t powerAbnormal = 1U << 29U;

  uint32_t flags = 0;
  uint16_t transmitDc[4] = {};
  int16_t powerBackoff[4] = {};                        // on channels 1, 6, 11 and 14
  int8_t transmitIq[2] = {};
  uint16_t receiveIq[5] = {};
  uint8_t capacitor[4][3] = {};                        // on channels 1, 6, 11 and 14
  uint8_t filter = 0;
  uint8_t transmitFilter = 0;
  int16_t noiseFloor = 0;
  uint8_t channel = 0;
  int8_t power11b = 0;
  uint8_t targetPower[6] = {};
  int8_t attenuation[4][6] = {};                       // on channels 1, 6, 11 and 14
  int16_t powerError = 0;
  uint8_t power11bOwn = 0;
  uint8_t reserved83 = 0;
  uint16_t powerOffset = 0;
  uint16_t vdd33 = 0;                                 // in mV
  int16_t noiseAverage = 0;
  uint16_t gain = 0;
  int8_t attenuationChange = 0;
  int8_t powerChange = 0;
  uint8_t channelCapacitor[14][3] = {};
  uint8_t reserved136[4] = {};
  int8_t powerDrift = 0;
  uint32_t savedLength = 0;
};
static_assert(sizeof(PhyCalibration) == 148U, "the SDK's objects know the size");
static_assert(offsetof(PhyCalibration, capacitor) == 32U && offsetof(PhyCalibration, attenuation) == 56U && offsetof(PhyCalibration, noiseAverage) == 88U && offsetof(PhyCalibration, channelCapacitor) == 94U && offsetof(PhyCalibration, powerDrift) == 140U, "layout");

extern "C" {
extern PhySettings chip6_phy_init_ctrl;
extern PhyCalibration chip6_sleep_params;
extern void (**g_phyFuns)();
}

namespace Esp8266Phy {

  inline __attribute__((always_inline)) volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }
  inline __attribute__((always_inline)) void setBits(uint32_t address, uint32_t bits) { reg(address) = reg(address) | bits; }
  inline __attribute__((always_inline)) void clearBits(uint32_t address, uint32_t bits) { reg(address) = reg(address) & ~bits; }
  inline __attribute__((always_inline)) void setField(uint32_t address, uint32_t mask, uint32_t value) { reg(address) = (reg(address) & ~mask) | value; }

  /// @brief The boot ROM's PHY functions by their place in g_phyFuns; some are replaced by the PHY's own.
  enum class Rom : uint8_t {
    senseBackoff = 3,
    enablePowerDetector = 6,
    getSarOutput = 9,
    getNoiseFloor = 10,
    disableIqEstimate = 12,
    enableIqEstimate = 13,
    getPowerDb = 11,
    linearToDb = 14,
    enableTransmitClock = 15,
    enableReceiveClock = 16,
    frequencyToChannel = 17,
    getReceiveIqMismatch = 18,
    initSar = 19,
    setToneScale = 20,
    setLoopbackGain = 21,
    setNoiseFloor = 22,
    startNoiseFloor = 25,
    startTone = 26,
    stopTone = 27,
    getTonePower = 28,
    disableMacTransmit = 29,
    enableMacTransmit = 30,
    gateAnalog = 31,
    initReceive = 34,
    initTransmit = 35,
    readAnalog = 36,
    readAnalogField = 37,
    writeAnalog = 38,
    writeAnalogField = 39,
    pbusDebugMode = 40,
    startOffsetCalibration = 41,
    endOffsetCalibration = 42,
    pbusForce = 43,
    pbusRead = 44,
    pbusWorkMode = 47,
    receiveOff = 48,
    receiveOn = 49,
    transmitOff = 50,
    transmitOnLowGain = 52,
    restartCalibration = 54,
    resetPll = 55,
    writePll = 56,
    calibrateToneOffset = 58,
    calibrateDcOffset = 59,
    setReceiveIq = 62,
    setTransmitIq = 66,
    coverReceiveIq = 67,
    findIqSwitches = 69,
  };

  template<typename Result = void, typename... Arguments>
  Result rom(Rom function, Arguments... arguments) {
    return reinterpret_cast<Result (*)(Arguments...)>(g_phyFuns[static_cast<size_t>(function)])(arguments...);
  }

  // The analog blocks' registers, over the chip's internal I2C bus.
  inline uint32_t readAnalog(uint32_t block, uint32_t host, uint32_t address) { return rom<uint32_t>(Rom::readAnalog, block, host, address); }
  inline uint32_t readAnalogField(uint32_t block, uint32_t host, uint32_t address, uint32_t high, uint32_t low) { return rom<uint32_t>(Rom::readAnalogField, block, host, address, high, low); }
  inline void writeAnalog(uint32_t block, uint32_t host, uint32_t address, uint32_t value) { rom(Rom::writeAnalog, block, host, address, value); }
  inline void writeAnalogField(uint32_t block, uint32_t host, uint32_t address, uint32_t high, uint32_t low, uint32_t value) { rom(Rom::writeAnalogField, block, host, address, high, low, value); }
  inline void force(uint32_t bus, uint32_t part, uint32_t value) { rom(Rom::pbusForce, bus, part, value); }

  /// @brief A value measured on channels 1, 6, 11 and 14, at `channel`.
  template<typename T>
  T atChannel(uint32_t channel, int32_t one, int32_t six, int32_t eleven, int32_t fourteen) {
    const int32_t number = static_cast<int32_t>(channel);
    if(channel < 7U) { return static_cast<T>(one + ((number - 1) * (six - one)) / 5); }
    if(channel < 12U) { return static_cast<T>(six + ((number - 6) * (eleven - six)) / 5); }
    if(channel < 14U) { return static_cast<T>(eleven + ((number * 5 - 55) * (fourteen - eleven)) / 22); }
    return static_cast<T>(fourteen);
  }

  constexpr int32_t limited(int32_t value, int32_t low, int32_t high) {
    if(value < low) { return low; }
    return (value > high) ? high : value;
  }

  /// @brief The channel's middle in MHz; channel 14 stands apart from the others.
  constexpr uint32_t channelFrequency(uint32_t channel) { return (channel - 1U < 13U) ? 2407U + channel * 5U : 2484U; }

  /// @brief The RF PLL's divider with 16 fractional bits, less 32: it runs at 4/3 of the frequency.
  /// @param offset is added to the frequency, in 1/1024 MHz
  /// @param crystal is PhySettings::crystal
  constexpr uint32_t pllDivider(uint32_t frequency, int32_t offset, uint8_t crystal) {
    uint32_t megahertz = 40U;
    if(crystal == 1U) { megahertz = 26U; }
    if(crystal == 2U) { megahertz = 24U; }
    return ((frequency * 1024U + static_cast<uint32_t>(offset)) * 256U) / (megahertz * 3U) - (32U << 16U);
  }

  /// @brief 50 * 2^20 over the channel's MHz, by which the baseband turns a carrier's offset into a clock's.
  constexpr uint32_t carrierRatio(uint32_t channel) {
    const uint32_t frequency = channelFrequency(channel);
    return (frequency == 2484U) ? 21106U : (52428800U + frequency / 2U) / frequency;
  }

}  // namespace Esp8266Phy
