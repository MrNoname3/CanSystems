#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libmain app_main.o, in source: every global it defines is defined here, so the linker
// never pulls that member in. The boot path from call_user_start_local: flash size and clock from
// the image header, the system parameters and their boot record, the cache, .bss, the MAC from
// OTP, the RF calibration data, the radio, the watchdog, user_init and the interfaces. What runs
// before the cache is on (user_start and all it calls first) is IRAM_ATTR and calls the boot ROM
// only, as in the SDK; the rest runs from flash.
#ifndef NONOSDK22x_190703
#error "esp8266MainApp replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>
#include <spi_flash.h>

struct ResetRecord {
  uint32_t reason;
  uint32_t exccause;
  uint32_t epc1;
  uint32_t epc2;
  uint32_t epc3;
  uint32_t excvaddr;
  uint32_t depc;
};

struct IpInfo {
  uint32_t address;
  uint32_t netmask;
  uint32_t gateway;
};

// The interfaces' addresses and MACs, laid out as the SDK's user_interface reads them.
struct InterfaceInfo {
  IpInfo accessPoint;
  IpInfo station;
  uint8_t accessPointMac[6];
  uint8_t stationMac[6];
};

extern uint8_t g_ic[];
extern ResetRecord rst_if;
extern void (*done_cb)();
extern uint8_t* phy_rx_gain_dc_table;
extern int16_t TestStaFreqCalValInput;
extern int16_t TestStaFreqCalValDev;
extern uint8_t _bss_start[];
extern uint8_t _bss_end[];

extern const char SDK_VERSION[];
InterfaceInfo info;
ETSTimer check_timeouts_timer;
uint8_t freq_trace_enable;
uint16_t lwip_timer_interval;
uint32_t rf_cal_sec;
uint8_t user_init_flag;

void call_user_start_local();
void Cache_Read_Enable_New();
void NMI_Handler();
uint8_t esp_crc8(const uint8_t* data, uint32_t length);
uint32_t flash_data_check(const uint8_t* data);
void system_phy_freq_trace_enable(bool enable);
void uart_div_modify(uint8_t uart, uint32_t divider);
void user_uart_wait_tx_fifo_empty(uint32_t uart, uint32_t timeout);
void wdt_feed(void* argument, void* frame);
void wdt_init(uint32_t enable);
void user_rf_pre_init() __attribute__((weak));
void wifi_set_backup_mac(const uint8_t* mac) __attribute__((weak));

using ExceptionHandler = void (*)(void* frame, uint32_t cause);
ExceptionHandler _xtos_set_exception_handler(uint32_t cause, ExceptionHandler handler);
void Cache_Read_Enable(uint32_t odd, uint32_t region, uint32_t enable);
SpiFlashOpResult SPIRead(uint32_t address, uint32_t* destination, uint32_t size);
SpiFlashOpResult Wait_SPI_Idle(SpiFlashChip* chip);
int ets_memcmp(const void* left, const void* right, size_t length);
void ets_bzero(void* destination, size_t length);
void ets_delay_us(uint32_t microseconds);
void ets_run();
void ets_timer_init();
uint32_t system_get_time();
uint32_t system_get_checksum(const void* data, uint32_t length);
bool system_rtc_mem_read(uint32_t block, void* destination, uint32_t length);
bool system_rtc_mem_write(uint32_t block, const void* source, uint32_t length);
void system_restart_local();
void system_save_sys_param();
bool system_param_save_with_protect(uint16_t sector, const void* parameter, uint32_t length);
bool wifi_param_save_protect_with_check(uint32_t sector, uint32_t sectorSize, const void* data, uint32_t length);
void system_uart_swap();
void system_uart_de_swap();
uint32_t rtc_get_reset_reason();
uint32_t user_rf_cal_sector_set();
void user_spi_flash_dio_to_qio_pre_init();
void user_init();
void sleep_reset_analog_rtcreg_8266();
void* pvPortZalloc(size_t size, const char* file, int line);
void xthal_set_intclear(uint32_t mask);

void phy_get_bb_evm();
int register_chipv6_phy(uint8_t* initData);
void phy_disable_agc();
void phy_enable_agc();
int phy_check_data_table(uint8_t* table, int count, int flag);
void phy_afterwake_set_rfoption(int option);
void write_data_to_rtc(uint8_t* data);
void get_data_from_rtc(uint8_t* data);
void chip_v6_set_chan_offset(int enable, int offset);
void ieee80211_phy_init(uint32_t mode);
void lmacInit();
void wDev_Initialize(uint8_t* mac);
void wDev_ProcessFiq(void* argument, void* frame);
void wDev_Set_Beacon_Int(uint32_t interval);
void wDevEnableRx();
void pp_attach();
void pp_soft_wdt_init();
void pm_attach();
void fpm_attach();
void ieee80211_ifattach(uint8_t* ic, uint8_t* mac);
void cnx_attach(uint8_t* ic);
void wifi_softap_set_default_ssid();
void wifi_softap_cacl_mac(uint8_t* accessPointMac, const uint8_t* stationMac);
void wifi_station_set_default_hostname(const uint8_t* mac);
bool wifi_mode_set(uint8_t mode);
void wifi_station_start();
void wifi_softap_start(uint32_t restart);
uint8_t wifi_station_get_auto_connect();
bool wifi_station_connect();
void lwip_init();
void espconn_init();
void netif_set_default(void* netif);
void sys_check_timeouts(void* argument);
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

extern "C" const char SDK_VERSION[] = "2.2.2-dev(38a443e)";

namespace {

  template<typename T>
  T& field(void* base, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset); }

  inline __attribute__((always_inline)) volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  // The UARTs are 0xf00 apart; FIFO at 0, CLKDIV at 0x14, STATUS (TX count in bits 16..23) at
  // 0x1c, CONF0 (FIFO resets in bits 17 and 18) at 0x20.
  inline __attribute__((always_inline)) uint32_t uartBase(uint32_t uart) { return 0x60000000U + (uart * 0xf00U); }
  constexpr uint32_t uartTxCount = 0xff0000U;
  constexpr uint32_t uartFifoReset = 0x60000U;

  constexpr uint32_t spi0Control = 0x60000208U;
  constexpr uint32_t spi0User = 0x6000021cU;
  constexpr uint32_t spi0Boot = 0x60000318U;
  constexpr uint32_t ioMuxControl = 0x60000800U;
  constexpr uint32_t dportNmi = 0x3ff00000U;
  constexpr uint32_t dportEdgeInterrupt = 0x3ff00004U;
  constexpr uint32_t dportStrap = 0x3ff00028U;
  constexpr uint32_t efuse = 0x3ff00050U;
  constexpr uint32_t frc1Control = 0x6000060cU;
  constexpr uint32_t wdtControl = 0x60000900U;
  constexpr uint32_t resetCause = 0x60000730U;
  constexpr uint32_t rtcBoot = 0x60000714U;
  constexpr uint32_t phyVersion = 0x6000107cU;
  constexpr uint32_t ppVersion = 0x600011f8U;
  constexpr uint32_t frequencyCalibration = 0x60001078U;

  constexpr uint32_t initDataSize = 128U;
  constexpr uint32_t rfCalSize = 0x274U;
  constexpr uint32_t sysParamSize = 0x49cU;
  constexpr uint32_t bootBaudDivider = 0x42cU;
  constexpr uint32_t bootParamMagic = 0x55aa55aaU;
  constexpr uint32_t bootParamMagicHigh = 0xaa55aa55U;
  constexpr uint32_t flashCacheBase = 0xbfe00000U;
  constexpr uint32_t staMacOffset = 0x69eU;
  constexpr uint32_t reasonWatchdog = 1U;
  constexpr uint32_t reasonException = 2U;
  constexpr uint32_t reasonDeepSleepWake = 5U;
  constexpr uint32_t reasonExternal = 6U;

  alignas(4) const char appMainFile[] PROGMEM = "app_main.c";
  alignas(4) const char onlyEsp8266Text[] PROGMEM = "Firmware ONLY supports ESP8266!!!\n";
  alignas(4) const char emptyOtpText[] PROGMEM = "empty otp\n";
  alignas(4) const char needBootText[] PROGMEM = "need boot 1.4+\n";
  alignas(4) const char fatalText[] PROGMEM = "Fatal exception %d";
  alignas(4) const char newlineText[] PROGMEM = "\n";
  alignas(4) const char registersText[] PROGMEM = "epc1=0x%08x, epc2=0x%08x, epc3=0x%08x, excvaddr=0x%08x, depc=0x%08x\n";
  alignas(4) const char badRfCalText[] PROGMEM = "rf_cal[0] !=0x05,is 0x%02X\n";
  alignas(4) const char rfCalSectorText[] PROGMEM = "rf cal sector: %d\n";
  alignas(4) const char freqTraceText[] PROGMEM = "freq trace enable %d\n";
  alignas(4) const char rf112Text[] PROGMEM = "rf[112] : %02x\n";
  alignas(4) const char rf113Text[] PROGMEM = "rf[113] : %02x\n";
  alignas(4) const char rf114Text[] PROGMEM = "rf[114] : %02x\n";
  alignas(4) const char writeFlashText[] PROGMEM = "w_flash\n";
  alignas(4) const char sdkVersionText[] PROGMEM = "\nSDK ver: %s compiled @ Jul  3 2019 15:53:05\n";
  alignas(4) const char phyVersionText[] PROGMEM = "phy ver: %d_%d, pp ver: %d.%d\n\n";
  alignas(4) const char paramErrorText[] PROGMEM = "system param error, use last saved param!\n";
  alignas(4) const char registerPhyFile[] = "mai";
  alignas(4) const char assertText[] = "%s %u\n";

  // The names of the exception causes up to 29, as the SDK prints them; nullptr where it prints
  // none.
  alignas(4) const char cause0[] PROGMEM = "(IllegalInstructionCause):\n";
  alignas(4) const char cause1[] PROGMEM = "(SyscallCause):\n";
  alignas(4) const char cause2[] PROGMEM = "(InstructionRetchErrorCause):\n";
  alignas(4) const char cause3[] PROGMEM = "(LoadStoreErrorCause):\n";
  alignas(4) const char cause4[] PROGMEM = "(Level1InterruptCause):\n";
  alignas(4) const char cause5[] PROGMEM = "(AllocCause):\n";
  alignas(4) const char cause6[] PROGMEM = "(IntegerDivideByZeroCause):\n";
  alignas(4) const char cause8[] PROGMEM = "(PrivilegedCause):\n";
  alignas(4) const char cause9[] PROGMEM = "(LoadStoreAlignmentCause):\n";
  alignas(4) const char cause12[] PROGMEM = "(InstrPIFDataErrorCause):\n";
  alignas(4) const char cause13[] PROGMEM = "(LoadStorePIFDataErrorCause):\n";
  alignas(4) const char cause14[] PROGMEM = "(InstrPIFAddrErrorCause):\n";
  alignas(4) const char cause15[] PROGMEM = "(LoadStorePIFAddrErrorCause):\n";
  alignas(4) const char cause16[] PROGMEM = "(InstTLBMissCause):\n";
  alignas(4) const char cause17[] PROGMEM = "(InstTLBMultiHitCause):\n";
  alignas(4) const char cause18[] PROGMEM = "(InstFetchPrivilegeCause):\n";
  alignas(4) const char cause20[] PROGMEM = "(InstFetchProhibitedCause):\n";
  alignas(4) const char cause24[] PROGMEM = "(LoadStoreTLBMissCause):\n";
  alignas(4) const char cause25[] PROGMEM = "(LoadStoreTLBMultiHitCause):\n";
  alignas(4) const char cause26[] PROGMEM = "(LoadStorePrivilegeCause):\n";
  alignas(4) const char cause28[] PROGMEM = "(LoadProhibitedCause):\n";
  alignas(4) const char cause29[] PROGMEM = "(StoreProhibitedCause):\n";
  // clang-format off
  const char* const causeNames[] PROGMEM = {
    cause0, cause1, cause2, cause3, cause4, cause5, cause6, nullptr, cause8, cause9,
    nullptr, nullptr, cause12, cause13, cause14, cause15, cause16, cause17, cause18, nullptr,
    cause20, nullptr, nullptr, nullptr, cause24, cause25, cause26, nullptr, cause28, cause29,
  };
  // clang-format on

  const uint32_t fatalCauses[] PROGMEM = { 9U, 0U, 2U, 3U, 28U, 29U, 8U };

  void (*nmiFunction)();

  // Which cache map Cache_Read_Enable_New selects: 0 or 1, or 0xff for none until the image
  // header has been read. It lives in .data so that clearing .bss after it is set keeps it.
  uint8_t cacheMap = 0xffU;

  inline __attribute__((always_inline)) uint32_t readExccause() {
    uint32_t value = 0U;
    asm volatile("rsr.exccause %0" : "=a"(value));
    return value;
  }
  inline __attribute__((always_inline)) uint32_t readEpc1() {
    uint32_t value = 0U;
    asm volatile("rsr.epc1 %0" : "=a"(value));
    return value;
  }
  inline __attribute__((always_inline)) uint32_t readEpc2() {
    uint32_t value = 0U;
    asm volatile("rsr.epc2 %0" : "=a"(value));
    return value;
  }
  inline __attribute__((always_inline)) uint32_t readEpc3() {
    uint32_t value = 0U;
    asm volatile("rsr.epc3 %0" : "=a"(value));
    return value;
  }
  inline __attribute__((always_inline)) uint32_t readExcvaddr() {
    uint32_t value = 0U;
    asm volatile("rsr.excvaddr %0" : "=a"(value));
    return value;
  }
  inline __attribute__((always_inline)) uint32_t readDepc() {
    uint32_t value = 0U;
    asm volatile("rsr.depc %0" : "=a"(value));
    return value;
  }

  inline __attribute__((always_inline)) ResetRecord readFault(uint32_t reason) {
    ResetRecord record;  // NOLINT(cppcoreguidelines-pro-type-member-init): every field set below
    record.reason = reason;
    record.exccause = readExccause();
    record.epc1 = readEpc1();
    record.epc2 = readEpc2();
    record.epc3 = readEpc3();
    record.excvaddr = readExcvaddr();
    record.depc = readDepc();
    return record;
  }

  // Prints a string from flash before the cache is on: the boot ROM reads it into RAM first.
  void IRAM_ATTR printFromFlash(const char* text) {
    uint32_t buffer[9];  // NOLINT(cppcoreguidelines-pro-type-member-init): SPIRead fills it
    SPIRead(reinterpret_cast<uint32_t>(text) + flashCacheBase, buffer, sizeof(buffer));
    ets_printf(reinterpret_cast<const char*>(buffer));
  }

  [[noreturn]] void IRAM_ATTR haltWith(const char* text) {
    printFromFlash(text);
    for(;;) {}
  }

  // Reads the station MAC from the efuse words; halts on a chip that is not an ESP8266 or has an
  // empty OTP, and returns 0 when a MAC with its own vendor prefix fails its CRC.
  uint32_t IRAM_ATTR readMacFromOtp(uint8_t* mac) {
    const uint32_t word3 = reg(efuse + 12U);
    const uint32_t word2 = reg(efuse + 8U);
    const uint32_t word1 = reg(efuse + 4U);
    const uint32_t word0 = reg(efuse);
    if((word2 & 0x8000U) == 0U) { haltWith(onlyEsp8266Text); }
    if(word0 == 0U && word1 == 0U) { haltWith(emptyOtpText); }
    mac[4] = static_cast<uint8_t>(word1);
    mac[3] = static_cast<uint8_t>(word1 >> 8U);
    mac[5] = static_cast<uint8_t>(word0 >> 24U);
    if((word2 & 0x1000U) == 0U) {
      mac[0] = 0x18U;
      mac[1] = 0xfeU;
      mac[2] = 0x34U;
      return 1U;
    }
    mac[2] = static_cast<uint8_t>(word3);
    mac[1] = static_cast<uint8_t>(word3 >> 8U);
    mac[0] = static_cast<uint8_t>(word3 >> 16U);
    uint8_t prefix[3];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled below
    prefix[0] = mac[2];
    prefix[1] = mac[1];
    prefix[2] = mac[0];
    return (esp_crc8(prefix, sizeof(prefix)) == static_cast<uint8_t>(word2 >> 24U)) ? 1U : 0U;
  }

  // The flash clock: divider 1 is 80 MHz, the system clock itself.
  void IRAM_ATTR selectFlashClock(uint32_t divider) {
    const uint32_t padBit = ((reg(dportStrap) & 2U) != 0U) ? 0x200U : 0x100U;
    uint32_t clock = 0x1000U;
    if(divider < 2U) {
      reg(spi0Control) |= 0x1000U;
      reg(ioMuxControl) |= padBit;
    } else {
      clock = ((divider - 1U) << 8U) + (((divider / 2U) - 1U) << 4U) + divider - 1U;
      reg(spi0Control) &= ~0x1000U;
      reg(ioMuxControl) &= ~padBit;
    }
    reg(spi0Control) = (reg(spi0Control) & 0xfffff000U) | clock;
  }

  // Whether the running image is the one the boot record names.
  uint32_t IRAM_ATTR userbinCheck(const uint32_t* parameter) {
    const uint32_t word = parameter[0];
    const bool second = (word & 4U) != 0U;
    return (((word & 3U) == 1U) == second) ? 1U : 0U;
  }

  uint32_t IRAM_ATTR uartTxOneChar(uint8_t character) {
    const uint32_t start = system_get_time();
    while(((reg(uartBase(0U) + 0x1cU) & uartTxCount) >> 16U) > 125U) {
      if(system_get_time() - start > 100000U) { return 0U; }
    }
    reg(uartBase(0U)) = character;
    return 0U;
  }

  void IRAM_ATTR uartWriteChar(char character) {
    if(character == '\n') {
      uartTxOneChar('\r');
      uartTxOneChar('\n');
    } else if(character != '\r') {
      uartTxOneChar(static_cast<uint8_t>(character));
    }
  }

  __attribute__((noinline)) void printFatal() {
    const ResetRecord fault = readFault(reasonException);
    sdkPrintf(fatalText, fault.exccause);
    const char* const name = (fault.exccause < 30U) ? static_cast<const char*>(pgm_read_ptr(static_cast<const void*>(&causeNames[fault.exccause]))) : nullptr;
    sdkPrintf((name != nullptr) ? name : newlineText);
    sdkPrintf(registersText, fault.epc1, fault.epc2, fault.epc3, fault.excvaddr, fault.depc);
    reg(resetCause) = reasonException;
    system_rtc_mem_write(0U, &fault, sizeof(fault));
    system_restart_local();
    for(;;) {}
  }

  void IRAM_ATTR fatalExceptionHandler(void* /*frame*/, uint32_t /*cause*/) {
    ets_intr_lock();
    Wait_SPI_Idle(flashchip);
    Cache_Read_Enable_New();
    printFatal();
  }

  __attribute__((noinline)) void clearBss() {
    const uint32_t length = reinterpret_cast<uint32_t>(_bss_end) - reinterpret_cast<uint32_t>(_bss_start);
    for(uint32_t i = 0U; i < length; ++i) { _bss_start[i] = 0U; }
  }

  __attribute__((noinline)) void reportParamError() { sdkPrintf(paramErrorText); }

  // Brings the radio up on the PHY init data.
  void attachRadio(uint8_t* initData, uint8_t* mac) {
    if(register_chipv6_phy(initData) != 0) {
      ets_printf(assertText, registerPhyFile, 0x112U);
      for(;;) {}
    }
    uart_div_modify(0U, bootBaudDivider);
    uart_div_modify(1U, bootBaudDivider);
    phy_disable_agc();
    ieee80211_phy_init(field<uint32_t>(g_ic, 0x550));
    lmacInit();
    wDev_Initialize(mac);
    pp_attach();
    ieee80211_ifattach(g_ic, mac);
    ets_isr_attach(0, wDev_ProcessFiq, nullptr);
    ets_isr_unmask(1);
    pm_attach();
    fpm_attach();
    phy_enable_agc();
    cnx_attach(g_ic);
    wDevEnableRx();
  }

  // Puts the out-of-range fields of the saved configuration back to their defaults, and saves it
  // when the operating mode was unset.
  void sanitizeConfig() {
    bool save = false;
    if(g_ic[0x214] == 0xffU) {
      save = true;
      g_ic[0x214] = 2U;
    }
    wifi_softap_set_default_ssid();
    wifi_station_set_default_hostname(info.stationMac);
    if(g_ic[0x341] > 13U || g_ic[0x341] == 0U) { g_ic[0x341] = 1U; }
    uint16_t& beacon = field<uint16_t>(g_ic, 0x578);
    if(beacon > 60000U || beacon < 100U) { beacon = 100U; }
    wDev_Set_Beacon_Int(static_cast<uint32_t>(static_cast<uint16_t>(beacon / 100U)) * 0x19000U);
    if(g_ic[0x342] >= 5U || g_ic[0x342] == 1U) {
      g_ic[0x342] = 0U;
      ets_bzero(&g_ic[0x2e0], 64U);
    }
    if(g_ic[0x343] >= 2U) { g_ic[0x343] = 0U; }
    if(g_ic[0x344] > 8U) { g_ic[0x344] = 4U; }
    if(field<uint32_t>(g_ic, 0x218) == 0xffffffffU) {
      ets_bzero(&g_ic[0x218], 36U);
      ets_bzero(&g_ic[0x243], 64U);
    }
    field<uint32_t>(g_ic, 0x580) = 0U;
    field<uint32_t>(g_ic, 0x57c) = 0U;
    g_ic[0x215] = 0U;
    if(g_ic[0x2b5] >= 2U) { g_ic[0x2b5] = 0U; }
    if(g_ic[0x348] >= 6U) { g_ic[0x348] = 1U; }
    uint32_t& phyMode = field<uint32_t>(g_ic, 0x550);
    if(phyMode >= 4U || phyMode == 0U) { phyMode = 3U; }
    if(g_ic[0x6a4] == 0xffU) { g_ic[0x6a4] = 0x81U; }
    if(g_ic[0x6a5] == 0xffU) { g_ic[0x6a5] = 0U; }
    if(save) {
      const uint32_t sectors = flashchip->chip_size / flashchip->sector_size;
      system_param_save_with_protect(static_cast<uint16_t>(sectors - 3U), &g_ic[0x20c], sysParamSize);
    }
  }

  // The frequency trace mode in byte 112 of the RF data, chosen from the mode stored there, the
  // offset in byte 113 and whether tracing is enabled.
  void applyFrequencyTrace(uint8_t* rf) {
    const uint8_t enable = freq_trace_enable;
    if(enable > 1U) { return; }
    const uint8_t mode = rf[112];
    const int8_t offset = static_cast<int8_t>(rf[113]);
    uint8_t result = (enable != 0U) ? 3U : 0U;
    if(mode == 5U || mode == 7U || mode == 9U || mode == 11U) {
      if(offset < 0) {
        result = (enable != 0U) ? 11U : 7U;
      } else if((mode == 5U || mode == 9U) && offset >= 7) {
        result = (enable != 0U) ? 9U : 5U;
      } else {
        rf[113] = 0U;
      }
    }
    rf[112] = result;
  }

  // Keeps the reset record of a watchdog or exception reset, the deep-sleep record of a wake, and
  // otherwise starts a new one.
  void takeResetRecord(uint32_t cause) {
    system_rtc_mem_read(0U, &rst_if, sizeof(rst_if));
    if(cause == 0U) {
      const uint32_t reason = rtc_get_reset_reason();
      if(reason == 1U) {
        ets_memset(&rst_if, 0, sizeof(rst_if));
      } else if(reason == 2U) {
        if(rst_if.reason != reasonDeepSleepWake || rst_if.epc1 != 0U || rst_if.excvaddr != 0U) {
          ets_memset(&rst_if, 0, sizeof(rst_if));
          rst_if.reason = reasonExternal;
        }
      } else {
        rtc_get_reset_reason();
      }
    } else if(cause >= 7U) {
      ets_memset(&rst_if, 0, sizeof(rst_if));
    }
    system_rtc_mem_write(0U, &rst_if, sizeof(rst_if));
  }

  void startInterfaces() {
    ets_timer_disarm(&check_timeouts_timer);
    ets_timer_arm_new(&check_timeouts_timer, lwip_timer_interval, 1, 1);
    reg(rtcBoot) = 115U;
    user_init_flag = 1U;
    const uint8_t mode = g_ic[0x214];
    wifi_mode_set(mode);
    if(mode == 1U || mode == 3U) { wifi_station_start(); }
    if(mode == 2U || mode == 3U) { wifi_softap_start((mode == 2U && g_ic[0x1de] == 2U) ? 1U : 0U); }
    if(mode == 1U) { netif_set_default(*field<void**>(g_ic, 0x10)); }
    if(wifi_station_get_auto_connect() == 1U) { wifi_station_connect(); }
    if(done_cb != nullptr) { done_cb(); }
  }

  // The station MAC: the efuse one, saved when it differs; when its CRC fails, the saved one if that
  // is unicast, else the efuse's last three bytes under the 5c:cf:7f prefix, saved.
  void selectStationMac() {
    uint8_t* const savedMac = &g_ic[staMacOffset];
    if(readMacFromOtp(info.stationMac) != 0U) {
      if(ets_memcmp(info.stationMac, savedMac, sizeof(info.stationMac)) != 0) {
        ets_memcpy(savedMac, info.stationMac, sizeof(info.stationMac));
        system_save_sys_param();
      }
    } else if((savedMac[0] & 1U) == 0U) {
      ets_memcpy(info.stationMac, savedMac, sizeof(info.stationMac));
    } else {
      info.stationMac[0] = 0x5cU;
      info.stationMac[1] = 0xcfU;
      info.stationMac[2] = 0x7fU;
      ets_memcpy(savedMac, info.stationMac, sizeof(info.stationMac));
      system_save_sys_param();
    }
  }

  // With frequency calibration on, a wake from deep sleep takes the offset back from the RTC
  // register, any other boot clears it.
  void restoreFrequencyCalibration() {
    if((g_ic[0x1df] & 1U) == 0U) { return; }
    if(rst_if.reason == reasonDeepSleepWake) {
      TestStaFreqCalValInput = static_cast<int16_t>(reg(frequencyCalibration) >> 16U);
      chip_v6_set_chan_offset(1, TestStaFreqCalValInput);
      TestStaFreqCalValDev = TestStaFreqCalValInput;
    } else {
      TestStaFreqCalValInput = 0;
      reg(frequencyCalibration) &= 0xffffU;
    }
  }

  // Everything after the cache is on: MAC, network stack, configuration, RF calibration, radio,
  // watchdog, user_init and the interfaces.
  __attribute__((noinline)) void startSystem() {
    for(const uint32_t& cause : fatalCauses) { _xtos_set_exception_handler(pgm_read_dword(&cause), fatalExceptionHandler); }
    sleep_reset_analog_rtcreg_8266();
    selectStationMac();
    wifi_set_backup_mac(info.stationMac);
    wifi_softap_cacl_mac(info.accessPointMac, info.stationMac);
    info.accessPoint.address = 0x0104a8c0U;
    info.accessPoint.gateway = 0x0104a8c0U;
    info.accessPoint.netmask = 0x00ffffffU;
    ets_timer_init();
    lwip_init();
    espconn_init();
    lwip_timer_interval = 25U;
    ets_timer_setfn(&check_timeouts_timer, sys_check_timeouts, nullptr);
    sanitizeConfig();
    if((reg(dportStrap) & 1U) != 0U) {
      system_uart_swap();
    } else {
      system_uart_de_swap();
    }
    while((reg(uartBase(0U) + 0x1cU) & uartTxCount) != 0U) {}
    while((reg(uartBase(1U) + 0x1cU) & uartTxCount) != 0U) {}
    reg(ioMuxControl + 0x34U) &= ~0x100U;
    reg(ioMuxControl + 0x38U) &= ~0x100U;
    const uint32_t cause = reg(resetCause);

    ResetRecord* const cleared = static_cast<ResetRecord*>(pvPortZalloc(sizeof(ResetRecord), appMainFile, 0x454));
    takeResetRecord(cause);

    const uint32_t sectors = flashchip->chip_size / flashchip->sector_size;
    rf_cal_sec = user_rf_cal_sector_set();
    if(rf_cal_sec == 0U || rf_cal_sec >= sectors) { rf_cal_sec = sectors - 5U; }
    uint8_t* const initData = static_cast<uint8_t*>(pvPortZalloc(0x2f4U, appMainFile, 0x473));
    uint8_t* const rf = initData + initDataSize;
    spi_flash_read(flashchip->sector_size * (sectors - 4U), reinterpret_cast<uint32_t*>(initData), initDataSize);
    spi_flash_read(flashchip->sector_size * rf_cal_sec, reinterpret_cast<uint32_t*>(rf), rfCalSize);
    phy_rx_gain_dc_table = initData + 0x100U;
    const bool rfBad = flash_data_check(rf) != 0U || phy_check_data_table(phy_rx_gain_dc_table, 125, 1) != 0;
    if(rst_if.reason != reasonDeepSleepWake) { phy_afterwake_set_rfoption(1); }
    if(rst_if.reason != reasonDeepSleepWake && !rfBad) { write_data_to_rtc(rf); }
    user_rf_pre_init();

    if(initData[0] != 5U) {
      sdkPrintf(badRfCalText, initData[0]);
      ets_delay_us(10000U);
      system_restart_local();
    } else {
      applyFrequencyTrace(initData);
      attachRadio(initData, info.stationMac);
    }
    g_ic[0x1df] = ((initData[112] & 5U) == 1U) ? 1U : 0U;
    sdkPrintf(rfCalSectorText, rf_cal_sec);
    sdkPrintf(freqTraceText, freq_trace_enable);
    sdkPrintf(rf112Text, initData[112]);
    sdkPrintf(rf113Text, initData[113]);
    sdkPrintf(rf114Text, initData[114]);
    if(rfBad && ((rst_if.reason != reasonDeepSleepWake && rtc_get_reset_reason() == 2U) || rtc_get_reset_reason() == 1U)) {
      sdkPrintf(writeFlashText);
      get_data_from_rtc(rf);
      wifi_param_save_protect_with_check(rf_cal_sec, flashchip->sector_size, rf, rfCalSize);
    }
    vPortFree(initData, appMainFile, 0x51f);

    sdkPrintf(sdkVersionText, SDK_VERSION);
    sdkPrintf(phyVersionText, (reg(phyVersion) >> 16U) & 0xfffU, reg(phyVersion) >> 28U, (reg(ppVersion) & 0xff00U) >> 8U, reg(ppVersion) & 0xffU);
    restoreFrequencyCalibration();
    system_rtc_mem_write(0U, cleared, sizeof(ResetRecord));
    vPortFree(cleared, appMainFile, 0x555);

    wdt_init(1U);
    user_init();
    startInterfaces();
  }

  // The flash size of the image header's size code, and whether that code is one of the layouts
  // with two images of 1 MB, whose cache map the boot record decides.
  struct FlashLayout {
    uint32_t size;
    bool split;
  };

  inline __attribute__((always_inline)) FlashLayout flashLayout(uint32_t code) {
    if(code == 1U) { return { 0x40000U, false }; }
    if(code >= 2U && code <= 4U) { return { 0x80000U << (code - 1U), false }; }
    if(code == 5U || code == 6U) { return { 0x80000U << (code - 3U), true }; }
    if(code == 8U || code == 9U) { return { 0x80000U << (code - 4U), true }; }
    return { 0x80000U, false };
  }

  // The flash clock divider of the image header's frequency code (0 40 MHz, 1 26 MHz, 2 20 MHz,
  // 15 80 MHz); the boot strapping in mode 5 keeps 40 MHz.
  inline __attribute__((always_inline)) uint32_t flashDivider(uint32_t bootMode, uint32_t code) {
    if(bootMode == 5U) { return 2U; }
    if(code < 3U) { return code + 2U; }
    return (code == 15U) ? 1U : 2U;
  }

  // From the image header to the cache: the flash is read through the boot ROM, and only the ROM
  // and this file's IRAM code run until Cache_Read_Enable_New.
  void IRAM_ATTR user_start() {
    uint32_t header;                      // NOLINT(cppcoreguidelines-init-variables): SPIRead fills it
    uint32_t bootRecord[8];               // NOLINT(cppcoreguidelines-pro-type-member-init): SPIRead fills it
    uint32_t sysParam[sysParamSize / 4U]; // NOLINT(cppcoreguidelines-pro-type-member-init): SPIRead fills it
    const uint32_t bootMode = (reg(spi0Boot) >> 16U) & 7U;
    phy_get_bb_evm();
    ets_install_putc1(uartWriteChar);
    readMacFromOtp(reinterpret_cast<uint8_t*>(sysParam));
    reg(spi0User) |= 0x20U;
    SPIRead(0U, &header, sizeof(header));
    const uint32_t sizeCode = header >> 28U;
    const FlashLayout layout = flashLayout(sizeCode);
    flashchip->chip_size = layout.size;
    if(!layout.split) { cacheMap = 0U; }
    selectFlashClock(flashDivider(bootMode, (header >> 24U) & 0xfU));

    const uint32_t sectorSize = flashchip->sector_size;
    const uint32_t sectors = flashchip->chip_size / sectorSize;
    SPIRead((sectors - 1U) * sectorSize, bootRecord, sizeof(bootRecord));
    const uint32_t copy = (static_cast<uint8_t>(bootRecord[0]) != 0U) ? 1U : 0U;
    SPIRead((sectors - 3U + copy) * sectorSize, sysParam, sizeof(sysParam));
    const uint32_t checksum = bootRecord[copy + 5U];
    const uint32_t length = bootRecord[copy + 3U];
    const uint32_t bootVersion = (sysParam[0] >> 8U) & 0x1fU;
    const uint32_t running = userbinCheck(sysParam);
    if(layout.split) {
      if(bootVersion < 4U || bootVersion >= 32U) { haltWith(needBootText); }
      cacheMap = (running != 0U) ? 1U : 0U;
    }
    Cache_Read_Enable_New();
    clearBss();
    ets_install_putc1(uartWriteChar);

    if(bootRecord[1] == bootParamMagic) {
      if(bootRecord[7] == bootParamMagicHigh || bootRecord[7] == 0xffffffffU) {
        if(length != 32U || system_get_checksum(sysParam, length) != checksum) { reportParamError(); }
      } else {
        reportParamError();
      }
    } else if(bootRecord[1] != 0xffffffffU) {
      reportParamError();
    }
    if((sysParam[0] & 8U) == 0U) { user_spi_flash_dio_to_qio_pre_init(); }
    ets_memcpy(&g_ic[0x20c], sysParam, sysParamSize);
    startSystem();
  }

}  // namespace

extern "C" {

void IRAM_ATTR call_user_start_local() {
  user_start();
  ets_run();
}

void IRAM_ATTR Cache_Read_Enable_New() {
  if(cacheMap == 0U) {
    Cache_Read_Enable(0U, 0U, 1U);
  } else if(cacheMap == 1U) {
    Cache_Read_Enable(1U, 0U, 1U);
  }
}

// The NMI of the FRC1 timer: its function, then the edge acknowledged and the timer's interrupt
// cleared.
void IRAM_ATTR NmiTimSetFunc(void (*func)()) {
  reg(dportNmi) = (reg(dportNmi) & ~0x1fU) | 15U;
  nmiFunction = func;
}

void IRAM_ATTR NMI_Handler() {
  do { reg(dportNmi) = (reg(dportNmi) & ~0x1fU) | 14U; } while((reg(dportNmi) & 1U) != 0U);
  if(nmiFunction != nullptr) { nmiFunction(); }
  xthal_set_intclear(8U);
  reg(frc1Control) &= ~1U;
}

// CRC-8 with the reflected polynomial 0x8c.
uint8_t IRAM_ATTR esp_crc8(const uint8_t* data, uint32_t length) {
  uint32_t crc = 0U;
  for(uint32_t i = 0U; i < length; ++i) {
    crc ^= data[i];
    for(uint32_t bit = 0U; bit < 8U; ++bit) { crc = ((crc & 1U) != 0U) ? ((crc >> 1U) ^ 0x8cU) : (crc >> 1U); }
  }
  return static_cast<uint8_t>(crc);
}

// The RF calibration data's checksum: the complement of the sum of its first 26 words, words 24
// and 25 replaced by the chip's efuse ID; 1 when word 26 does not match.
uint32_t flash_data_check(const uint8_t* data) {
  uint32_t words[32];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled below
  for(uint32_t i = 0U; i < 32U; ++i) {
    words[i] = static_cast<uint32_t>(data[(i * 4U)]) | (static_cast<uint32_t>(data[(i * 4U) + 1U]) << 8U) |
               (static_cast<uint32_t>(data[(i * 4U) + 2U]) << 16U) | (static_cast<uint32_t>(data[(i * 4U) + 3U]) << 24U);
  }
  words[24] = ((reg(efuse + 8U) & 0xf000U) << 16U) | (reg(efuse + 4U) & 0x0fffffffU);
  words[25] = (reg(efuse) & 0xff000000U) | (reg(efuse + 12U) & 0x00ffffffU);
  uint32_t sum = 0U;
  for(uint32_t i = 0U; i < 26U; ++i) { sum += words[i]; }
  return (words[26] != ~sum) ? 1U : 0U;
}

void system_phy_freq_trace_enable(bool enable) { freq_trace_enable = enable ? 1U : 0U; }

void uart_div_modify(uint8_t uart, uint32_t divider) {
  const uint32_t base = uartBase(uart);
  reg(base + 0x14U) = divider & 0xfffffU;
  reg(base + 0x20U) |= uartFifoReset;
  reg(base + 0x20U) &= ~uartFifoReset;
}

void user_uart_wait_tx_fifo_empty(uint32_t uart, uint32_t timeout) {
  const uint32_t start = system_get_time();
  const uint32_t status = uartBase(uart) + 0x1cU;
  while((reg(status) & uartTxCount) != 0U && system_get_time() - start <= timeout) {}
}

// The hardware watchdog's interrupt: it records the reset for the next boot and lets the
// watchdog reset the chip.
void IRAM_ATTR wdt_feed(void* /*argument*/, void* /*frame*/) {
  ResetRecord record = readFault(reasonWatchdog);
  ResetRecord previous;  // NOLINT(cppcoreguidelines-pro-type-member-init): read and dropped, as in the SDK
  system_rtc_mem_read(0U, &previous, sizeof(previous));
  reg(resetCause) = reasonWatchdog;
  system_rtc_mem_write(0U, &record, sizeof(record));
}

void wdt_init(uint32_t enable) {
  if(enable != 0U) {
    reg(wdtControl) &= ~1U;
    ets_isr_attach(8, wdt_feed, nullptr);
    reg(dportEdgeInterrupt) |= 1U;
    reg(wdtControl + 4U) = 11U;
    reg(wdtControl + 8U) = 13U;
    reg(wdtControl) |= 0x38U;
    reg(wdtControl) &= ~6U;
    reg(wdtControl) |= 1U;
    ets_isr_unmask(0x100);
  }
  pp_soft_wdt_init();
}

void user_rf_pre_init() {}

void wifi_set_backup_mac(const uint8_t* /*mac*/) {}

}  // extern "C"

#endif
