#ifdef ARDUINO_ARCH_ESP8266

// The system half of the SDK's libmain user_interface.o, in source: the system_* calls, the
// deferral of station, soft AP and restart requests while the radio sleeps, OTA boot selection,
// the image length behind the flash erase protection, deep sleep, the parameter sectors, the
// tasks and os_printf. With esp8266MainWifi.cpp it defines every global of that object, so the
// linker never pulls it in. system_restart_local and its callers share this file: the SDK's own
// calls reach it directly, never through the core's --wrap of it.
#ifndef NONOSDK22x_190703
#error "esp8266MainSystem replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdint.h>

#include "esp8266MainInterface.hpp"

extern "C" {

uint8_t protect_flag;
uint8_t deep_sleep_flag;
uint8_t cpu_overclock;
uint32_t bin_sum_len = 0xffffffffU;
uint8_t timer2_ms_flag = 1U;
void (*done_cb)();
rst_info rst_if;

void system_pp_recycle_rx_pkt(void* packet);
void system_restart_hook(rst_info* record) __attribute__((weak));
void system_restart_local();
int32_t system_get_test_result();
bool spi_flash_erase_sector_check(uint16_t sector);
int32_t system_get_current_sumlength();
int32_t get_irom0_bin_len(uint32_t address);
int32_t get_flash_bin_len(uint32_t address);
uint8_t system_phy_temperature_alert();
void system_deep_sleep_local_2();

int fpm_allow_tx();
void fpm_do_wakeup();
int pm_is_open();
int pm_is_waked();
void pm_post(int event);
void pm_open_rf();
void pm_set_sleep_cycles(uint32_t low, uint32_t high);
uint32_t pm_rtc_clock_cali_proc();
uint64_t pm_usec2rtc_64(uint64_t microseconds, uint32_t calibration);
void deep_sleep_set_option(uint8_t option);
void clockgate_watchdog(int enable);
void ppRecycleRxPkt(void* packet);
uint16_t test_tout(int fast);
void phy_adc_read_fast(uint16_t* values, uint16_t count, uint8_t divider);
uint16_t phy_get_vdd33();
uint8_t phy_get_check_flag(int flag);
void phy_set_most_tpw(uint8_t power);
void phy_vdd33_set_tpw(uint16_t vdd33);
void system_restart_core();
void user_uart_wait_tx_fifo_empty(uint32_t uart, uint32_t timeout);
void wifi_station_stop();
void wifi_softap_stop(uint32_t restart);
extern ETSTimer sta_con_timer;
extern uint32_t WdevTimOffSet;
extern void (*event_cb)(System_Event_t* event);
extern uint8_t status_led_output_level;
extern const char SDK_VERSION[];
extern uint8_t _data_start, _data_end, _rodata_start, _rodata_end, _bss_start, _bss_end, _heap_start;

uint8_t system_get_checksum(const uint8_t* data, uint16_t length);
void wifi_param_save_protect_with_check(uint16_t sector, uint32_t sectorSize, const void* data, uint16_t length);
void system_station_got_ip_set(const ip_addr_t* address, const ip_addr_t* mask, const ip_addr_t* gateway);
uint8_t system_get_data_of_array_8(const uint8_t* array, uint32_t index);
uint16_t system_get_data_of_array_16(const uint16_t* array, uint32_t index);
bool system_get_string_from_flash(const char* source, char* destination, uint16_t size);
void system_save_sys_param();
bool system_overclock();
bool system_restoreclock();
uint32_t system_relative_time(uint32_t time);

void phy_afterwake_set_rfoption(uint8_t option);
void phy_set_powerup_option(uint8_t option);
uint32_t ets_get_cpu_frequency();
void ets_write_char(char character);
size_t xPortGetFreeHeapSize();
size_t xPortWantedSizeAlign(size_t size);
SpiFlashOpResult Wait_SPI_Idle(SpiFlashChip* chip);
void Cache_Read_Disable();
}

namespace esp8266MainInterface {

  // A request system_func1 defers: the soft AP or station configuration, or the operating
  // mode, as the caller left it for the deferred call.
  DeferredStation deferredStation;
  DeferredAccessPoint deferredAccessPoint;
  DeferredOpmode deferredOpmode;
  alignas(4) const char sourceFile[] PROGMEM = "user_interface.c";

}  // namespace esp8266MainInterface

using namespace esp8266MainInterface;

namespace {

  inline volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  constexpr uint32_t rtc = 0x60000600U;
  constexpr uint32_t dport = 0x3feffe00U;
  constexpr uint32_t resetCause = 0x60000730U;
  constexpr uint32_t uartDrainTimeout = 500000U;
  constexpr uint32_t imageMagic = 0xe9U;
  constexpr uint32_t imageMagicV2 = 0xeaU;
  constexpr uint32_t reasonSoftRestart = 4U;
  constexpr uint32_t deferredSlots = 10U;
  constexpr uint32_t flashCodeBase = 0x40200000U;
  constexpr uint32_t rtcUserMemory = 0x60001100U;
  constexpr uint32_t rtcUserWords = 192U;
  constexpr uint8_t userTaskPriorities = 3U;
  constexpr uint8_t eventTaskPriority = 21U;
  constexpr uint32_t paramRecordFirst = 0x55aa55aaU;
  constexpr uint32_t paramRecordLast = 0xaa55aa55U;
  constexpr uint32_t paramRecordSum = 32U;

  // The record in the third sector of a parameter area: which of the first two holds the
  // parameters, a save counter, and a checksum over the start of each copy.
  struct ParamRecord {
    uint8_t which;
    uint8_t reserved[3];
    uint32_t first;
    uint32_t saves;
    uint32_t length[2];
    uint32_t checksum[2];
    uint32_t last;
  };
  static_assert(sizeof(ParamRecord) == 32U, "the SDK's record is 32 bytes");

  // A string's length rounded up to whole words, as the SDK copies a flash string.
  uint16_t wordLength(uint32_t length) {
    return static_cast<uint16_t>((length == 0U) ? 4U : (((length - 1U) / 4U) + 1U) * 4U);
  }

  bool readParamRecord(uint16_t sector, ParamRecord* record) {
    return spi_flash_read((sector + 2U) * flashchip->sector_size, reinterpret_cast<uint32_t*>(record), sizeof(ParamRecord)) == SPI_FLASH_RESULT_OK;
  }

  alignas(4) const char deferredOverflowText[] PROGMEM = "DEFERRED FUNC NUMBER IS BIGGER THAN 10\n";
  alignas(4) const char needBoot13Text[] PROGMEM = "failed: need boot >= 1.3\n";
  alignas(4) const char flashMapText[] PROGMEM = "don't supported flash map.\n";
  alignas(4) const char userBinText[] PROGMEM = "restart to use user bin @ %x\n";
  alignas(4) const char testPassedText[] PROGMEM = "test already passed.\n";
  alignas(4) const char testBinText[] PROGMEM = "reboot to use test bin @ %x\n";
  alignas(4) const char typeText[] PROGMEM = "don't supported type.\n";
  alignas(4) const char sumLengthText[] PROGMEM = "get bin sumlen failed\n";
  alignas(4) const char eraseErrorText[] PROGMEM = "warn: want to erase error sec %d!\n";
  alignas(4) const char flashLengthText[] PROGMEM = "get flash len error\n";
  alignas(4) const char iromErrorText[] PROGMEM = "get irom0 error\n";
  alignas(4) const char iromMagicText[] PROGMEM = "error magic!\n";
  alignas(4) const char flashMagicText[] PROGMEM = "error magic!\n";
  alignas(4) const char readErrorText[] PROGMEM = "flash read err, %d\n";
  alignas(4) const char tailReadErrorText[] PROGMEM = "flash read err, %d\n";
  alignas(4) const char rebootToText[] PROGMEM = "reboot to use";
  alignas(4) const char oneText[] PROGMEM = "1\n";
  alignas(4) const char twoText[] PROGMEM = "2\n";
  alignas(4) const char enterDeepSleepText[] PROGMEM = "enter deep sleep\n";
  alignas(4) const char tooLongInstantText[] PROGMEM = "deep sleep too long\n";
  alignas(4) const char tooLongText[] PROGMEM = "deep sleep too long\n";
  alignas(4) const char gotIpText[] PROGMEM = "ip:%d.%d.%d.%d,mask:%d.%d.%d.%d,gw:%d.%d.%d.%d";
  alignas(4) const char newLineText[] PROGMEM = "\n";
  alignas(4) const char dataText[] PROGMEM = "data  : 0x%x ~ 0x%x, len: %d\n";
  alignas(4) const char rodataText[] PROGMEM = "rodata: 0x%x ~ 0x%x, len: %d\n";
  alignas(4) const char bssText[] PROGMEM = "bss   : 0x%x ~ 0x%x, len: %d\n";
  alignas(4) const char heapText[] PROGMEM = "heap  : 0x%x ~ 0x%x, len: %d\n";
  alignas(4) const char eraseFailText[] PROGMEM = "[E]";
  alignas(4) const char writeFailText[] PROGMEM = "[W]";
  alignas(4) const char readFailText[] PROGMEM = "[R]";
  alignas(4) const char sectorErrorText[] PROGMEM = "sec %x error\n";
  alignas(4) const char taskPriorityText[] PROGMEM = "err: task prio < %d\n";
  alignas(4) const char taskQueueText[] PROGMEM = "err: task queue error\n";
  alignas(4) const char postPriorityText[] PROGMEM = "err: post prio < %d\n";

  // The requests system_func1 holds while the radio sleeps, run in order from a 10 ms timer.
  struct Deferred {
    bool timerReady = false;
    ETSTimer timer;
    bool armed = false;
    uint8_t count = 0U;
    uint8_t first = 0U;
    uint8_t requests[deferredSlots] = {};
  };
  Deferred deferred;

  uint8_t osPrint = 1U;
  uint8_t upgradeFlag;
  uint8_t deepSleepOption;
  uint64_t sleepCycles;

  uint32_t little32(const uint8_t* bytes) {
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) | (static_cast<uint32_t>(bytes[2]) << 16U) |
           (static_cast<uint32_t>(bytes[3]) << 24U);
  }

  uint16_t scaleAdc(uint16_t raw) { return static_cast<uint16_t>(static_cast<int32_t>(raw) * 12 / 11); }

  void runDeferred(void* /*argument*/) {
    deferred.armed = false;
    while(deferred.count != 0U) {
      if(pm_is_waked() == 0 && pm_is_open() != 0) { break; }
      switch(deferred.requests[deferred.first]) {
        case 1U: wifi_station_disconnect(); break;
        case 2U: wifi_station_connect(); break;
        case 3U: applyStationConfig(&deferredStation.config, deferredStation.save); break;
        case 4U: system_restart_local(); break;
        case 5U: applyOpmode(deferredOpmode.mode, deferredOpmode.save); break;
        case 6U: applyAccessPointConfig(&deferredAccessPoint.config, deferredAccessPoint.save); break;
        default: break;
      }
      deferred.first = static_cast<uint8_t>(deferred.first + 1U);
      deferred.count = static_cast<uint8_t>(deferred.count - 1U);
      if(deferred.first == deferredSlots) { deferred.first = 0U; }
    }
    if(deferred.count == 0U) {
      ets_timer_disarm(&deferred.timer);
      deferred.armed = false;
      return;
    }
    if(fpm_allow_tx() == 0) { fpm_do_wakeup(); }
    pm_post(1);
    ets_timer_disarm(&deferred.timer);
    ets_timer_arm_new(&deferred.timer, 10, 0, 1);
    deferred.armed = true;
  }

  // Whether the boot loader is 1.3 or later, as the OTA calls need.
  bool bootVersionSupported() {
    const uint8_t version = system_get_boot_version();
    if(version < 3U || version == 31U) {
      sdkPrintf(needBoot13Text);
      return false;
    }
    return true;
  }

  // The first sector of the running user image, by the flash map.
  uint32_t imageSector() {
    const uint8_t map = system_get_flash_size_map();
    uint32_t sector = 65U;
    if(map >= 2U && map <= 4U) {
      sector = 129U;
    } else if(map == 5U || map == 6U) {
      sector = 257U;
    }
    return (system_upgrade_userbin_check() == 0U) ? 1U : sector;
  }

  bool enterDeepSleep() {
    sdkPrintf(enterDeepSleepText);
    deep_sleep_set_option(deepSleepOption);
    reg(0x3ff20de0U) = 0x3333U;
    ets_delay_us(20U);
    user_uart_wait_tx_fifo_empty(0U, uartDrainTimeout);
    user_uart_wait_tx_fifo_empty(1U, uartDrainTimeout);
    reg(rtc + 0x100U) = 0U;
    reg(rtc + 0x100U) &= ~0x4000U;
    reg(rtc + 0x100U) |= 0x30U;
    reg(rtc + 0x144U) = 4U;
    reg(rtc + 0x10cU) = 0x10010U;
    reg(rtc + 0x148U) = (reg(rtc + 0x148U) & 0xffff01ffU) | 0xfc00U;
    reg(rtc + 0x148U) = (reg(rtc + 0x148U) & 0xfffffe00U) | 0x80U;
    reg(rtc + 0x110U) = 0U;
    reg(rtc + 0x104U) = reg(rtc + 0x11cU) + 136U;
    reg(rtc + 0x118U) = 8U;
    reg(rtc + 0x108U) = 0x100000U;
    ets_delay_us(200U);
    reg(rtc + 0x19cU) = 17U;
    reg(rtc + 0x1a0U) = 3U;
    reg(rtc + 0x10cU) = 0x640c8U;
    reg(rtc + 0x100U) &= ~0x30U;
    reg(rtc + 0x19cU) = 17U;
    reg(rtc + 0x1a0U) = 3U;
    reg(dport + 0x204U) &= ~1U;
    ets_isr_mask(0x100U);
    do { reg(dport + 0x200U) = (reg(dport + 0x200U) & ~0x1fU) | 14U; } while((reg(dport + 0x200U) & 1U) != 0U);
    reg(rtc + 0x140U) = 0xffffffffU;
    reg(rtc + 0x144U) = 32U;
    const uint32_t low = static_cast<uint32_t>(sleepCycles);
    const uint32_t high = static_cast<uint32_t>(sleepCycles >> 32U);
    pm_set_sleep_cycles(low, high);
    reg(rtc + 0x118U) = (low == 0U && high == 0U) ? 0U : 8U;
    system_deep_sleep_local_2();
    return true;
  }

  void enterDeepSleepFromTimer(void* /*argument*/) { enterDeepSleep(); }

  // Converts the sleep time to RTC cycles; false, with the SDK's message, past 2^31 cycles.
  bool setSleepCycles(uint64_t microseconds, const char* tooLong) {
    sleepCycles = pm_usec2rtc_64(microseconds, pm_rtc_clock_cali_proc());
    if(sleepCycles > 0x7fffffffU) {
      sdkPrintf(tooLong);
      return false;
    }
    return true;
  }

  void stopInterfaces(uint8_t mode) {
    if(mode == 3U || mode == 1U) { wifi_station_stop(); }
    if(mode == 3U || mode == 2U) { wifi_softap_stop(0U); }
  }

  void restartFromTimer(void* /*argument*/) { system_restart_local(); }

  // XORs count whole 16-byte blocks from next into checksum, the last one left in words.
  bool sumBlocks(uint32_t& next, uint32_t count, uint32_t* words, uint8_t& checksum) {
    const uint8_t* const block = reinterpret_cast<const uint8_t*>(words);
    for(uint32_t i = 0U; i < count; ++i) {
      if(spi_flash_read(next, words, 16U) != SPI_FLASH_RESULT_OK) {
        sdkPrintf(readErrorText, 1000);
        return false;
      }
      next += 16U;
      for(uint32_t k = 0U; k < 16U; ++k) { checksum ^= block[k]; }
    }
    return true;
  }

  // The length in the 8-byte segment header at position, read on into the block at next when the
  // header straddles two; position moves past it.
  bool nextSegmentLength(uint32_t& next, uint32_t& position, uint32_t* words, uint32_t& length) {
    uint8_t* const block = reinterpret_cast<uint8_t*>(words);
    const uint32_t room = 16U - position;
    if(room >= 8U) {
      length = little32(&block[position + 4U]);
      position += 8U;
      return true;
    }
    uint8_t header[8];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled from the two blocks
    ets_memcpy(header, &block[position], room);
    if(spi_flash_read(next, words, 16U) != SPI_FLASH_RESULT_OK) { return false; }
    ets_memcpy(&header[room], block, 8U - room);
    next += 16U;
    position = 8U - room;
    length = little32(&header[4]);
    return true;
  }

  // The bytes between two linker symbols, which are not one array to C++.
  uint32_t span(const uint8_t* start, const uint8_t* end) { return reinterpret_cast<uint32_t>(end) - reinterpret_cast<uint32_t>(start); }

}  // namespace

extern "C" {

// Holds request 1 to 6 while the radio is asleep and runs it from a timer once it is awake;
// -1 when held, 0 when the caller is to go ahead itself.
int32_t system_func1(uint32_t request) {
  if(fpm_allow_tx() == 0) { fpm_do_wakeup(); }
  if(pm_is_open() == 0) { return 0; }
  if(!deferred.timerReady) {
    ets_timer_setfn(&deferred.timer, runDeferred, nullptr);
    deferred.timerReady = true;
  }
  if(pm_is_waked() != 0 && !deferred.armed) { return 0; }
  if(!deferred.armed) {
    pm_post(1);
    ets_timer_disarm(&deferred.timer);
    ets_timer_arm_new(&deferred.timer, 10, 0, 1);
    deferred.armed = true;
  }
  deferred.count = static_cast<uint8_t>(deferred.count + 1U);
  if(deferred.count > deferredSlots) {
    sdkPrintf(deferredOverflowText);
    deferred.count = deferredSlots;
  }
  const uint32_t position = deferred.first + deferred.count;
  deferred.requests[(position <= deferredSlots) ? position - 1U : position - deferredSlots - 1U] = static_cast<uint8_t>(request);
  return -1;
}

void system_pp_recycle_rx_pkt(void* packet) { ppRecycleRxPkt(packet); }

uint16_t system_adc_read() {
  const uint16_t raw = test_tout(0);
  if(raw == 0xffffU) { return raw; }
  const uint16_t value = scaleAdc(raw);
  return (value > 0x400U) ? 0x400U : value;
}

void system_adc_read_fast(uint16_t* values, uint16_t count, uint8_t divider) {
  phy_adc_read_fast(values, count, divider);
  for(uint16_t i = 0U; i < count; ++i) {
    if(values[i] == 0xffffU) { continue; }
    const uint16_t value = scaleAdc(values[i]);
    values[i] = (value > 0x400U) ? 0x400U : value;
  }
}

uint16_t system_get_vdd33() {
  const uint16_t raw = phy_get_vdd33();
  return (raw == 0xffffU) ? raw : scaleAdc(raw);
}

void system_restart_hook(rst_info* /*record*/) {}

void system_restart_local() {
  if(system_func1(4U) == -1) {
    clockgate_watchdog(0);
    reg(dport + 0x218U) = 0xffff00ffU;
    pm_open_rf();
  }
  rst_info record = {};
  system_rtc_mem_read(0U, &record, sizeof(record));
  if(record.reason != 3U && record.reason != 2U) {
    ets_memset(&record, 0, sizeof(record));
    reg(resetCause) = reasonSoftRestart;
    record.reason = reasonSoftRestart;
    system_rtc_mem_write(0U, &record, sizeof(record));
  }
  system_restart_hook(&record);
  user_uart_wait_tx_fifo_empty(0U, uartDrainTimeout);
  user_uart_wait_tx_fifo_empty(1U, uartDrainTimeout);
  ets_intr_lock();
  reg(dport + 0x218U) |= 0x7500U;
  reg(dport + 0x218U) &= 0xffff8affU;
  reg(0x60000d48U) |= 2U;
  reg(0x60000d48U) &= ~2U;
  system_restart_core();
}

void system_restart() {
  stopInterfaces(wifi_get_opmode());
  ets_timer_disarm(&sta_con_timer);
  ets_timer_setfn(&sta_con_timer, restartFromTimer, nullptr);
  ets_timer_arm_new(&sta_con_timer, 100, 0, 1);
}

void system_restore() {
  uint8_t* const parameter = static_cast<uint8_t*>(pvPortMalloc(sysParamSize, sourceFile, 0x1cc));
  if(parameter == nullptr) { return; }
  ets_memset(parameter, 0xff, sysParamSize);
  ets_memcpy(parameter, &g_ic[0x20c], 8U);
  system_param_save_with_protect(static_cast<uint16_t>(paramSector()), parameter, sysParamSize);
  vPortFree(parameter, sourceFile, 0x1d7);
}

flash_size_map system_get_flash_size_map() {
  uint32_t header[2];  // NOLINT(cppcoreguidelines-pro-type-member-init): spi_flash_read fills it
  spi_flash_read(0U, header, sizeof(header));
  return static_cast<flash_size_map>(header[0] >> 28U);
}

uint8_t system_get_boot_version() { return static_cast<uint8_t>((field<uint32_t>(g_ic, 0x20c) >> 8U) & 0x1fU); }

int32_t system_get_test_result() {
  if(!bootVersionSupported()) { return -1; }
  return static_cast<int32_t>((field<uint32_t>(g_ic, 0x20c) >> 13U) & 1U);
}

uint32_t system_get_userbin_addr() {
  const uint8_t* const boot = &g_ic[0x20c];
  if((boot[1] >> 7U) == 0U) {
    if((boot[0] & 4U) != 0U) {
      return static_cast<uint32_t>(boot[5]) | (static_cast<uint32_t>(boot[6]) << 8U) | (static_cast<uint32_t>(boot[7]) << 16U);
    }
    return static_cast<uint32_t>(boot[2]) | (static_cast<uint32_t>(boot[3]) << 8U) | (static_cast<uint32_t>(boot[4]) << 16U);
  }
  const uint8_t map = system_get_flash_size_map();
  if(system_upgrade_userbin_check() == 0U) { return ((boot[1] & 0x1fU) != 31U) ? 0x1000U : 0U; }
  uint32_t sector = map;
  if(map == 0U) {
    sector = 65U;
  } else if(map >= 2U && map <= 4U) {
    sector = 129U;
  } else if(map == 5U || map == 6U || map == 8U || map == 9U) {
    sector = 257U;
  }
  return sector << 12U;
}

uint8_t system_get_boot_mode() {
  const uint8_t flags = g_ic[0x20d];
  const uint8_t version = flags & 0x1fU;
  if(version < 3U || version == 31U) { return 1U; }
  return static_cast<uint8_t>(flags >> 7U);
}

bool system_restart_enhance(uint8_t type, uint32_t address) {
  uint8_t* const parameter = static_cast<uint8_t*>(pvPortMalloc(sysParamSize, sourceFile, 0x24c));
  if(parameter == nullptr) { return false; }
  system_param_load(static_cast<uint16_t>(paramSector()), 0U, parameter, sysParamSize);
  if(!bootVersionSupported()) {
    vPortFree(parameter, sourceFile, 0x255);
    return false;
  }
  if(type == 0U) {
    const uint8_t map = system_get_flash_size_map();
    if(map != 0U && map != 2U && map != 3U && map != 4U) {
      sdkPrintf(flashMapText);
      vPortFree(parameter, sourceFile, 0x263);
      return false;
    }
    const uint32_t current = system_get_userbin_addr();
    sdkPrintf(userBinText, address);
    parameter[5] = static_cast<uint8_t>(address);
    parameter[6] = static_cast<uint8_t>(address >> 8U);
    parameter[7] = static_cast<uint8_t>(address >> 16U);
    parameter[2] = static_cast<uint8_t>(current);
    parameter[3] = static_cast<uint8_t>(current >> 8U);
    parameter[4] = static_cast<uint8_t>(current >> 16U);
    parameter[1] &= 0x7fU;
    parameter[0] = static_cast<uint8_t>((parameter[0] & 0xfbU) | 4U);
  } else if(type == 1U) {
    if(system_get_test_result() == 0) {
      sdkPrintf(testPassedText);
      vPortFree(parameter, sourceFile, 0x278);
      return false;
    }
    sdkPrintf(testBinText, address);
    parameter[2] = static_cast<uint8_t>(address);
    parameter[3] = static_cast<uint8_t>(address >> 8U);
    parameter[4] = static_cast<uint8_t>(address >> 16U);
    parameter[1] &= 0xbfU;
  } else {
    sdkPrintf(typeText);
    vPortFree(parameter, sourceFile, 0x288);
    return false;
  }
  system_param_save_with_protect(static_cast<uint16_t>(paramSector()), parameter, sysParamSize);
  system_restart();
  vPortFree(parameter, sourceFile, 0x28b);
  return true;
}

bool system_upgrade_userbin_set(uint8_t userbin) {
  const uint8_t version = system_get_boot_version();
  if(userbin >= 2U) { return false; }
  uint32_t& boot = field<uint32_t>(g_ic, 0x20c);
  if(version == 2U || version == 31U) {
    boot = (boot & ~0xfU) | (userbin & 0xfU);
  } else {
    boot = (boot & ~3U) | (userbin & 3U);
  }
  return true;
}

uint8_t system_upgrade_userbin_check() {
  const uint8_t version = system_get_boot_version();
  const uint32_t boot = field<uint32_t>(g_ic, 0x20c);
  if(version == 31U || version == 2U) { return ((boot & 0xfU) == 1U) ? 1U : 0U; }
  const bool second = (boot & 4U) != 0U;
  return (((boot & 3U) == 1U) == second) ? 1U : 0U;
}

void system_upgrade_flag_set(uint8_t flag) {
  if(flag < 3U) { upgradeFlag = flag; }
}

uint8_t system_upgrade_flag_check() { return upgradeFlag; }

bool spi_flash_erase_protect_enable() {
  bin_sum_len = static_cast<uint32_t>(system_get_current_sumlength());
  protect_flag = (bin_sum_len == 0xffffffffU) ? 0U : 1U;
  return protect_flag != 0U;
}

bool spi_flash_erase_protect_disable() {
  protect_flag = 0U;
  return true;
}

// Whether a sector may be erased while the running image is protected.
bool spi_flash_erase_sector_check(uint16_t sector) {
  const uint8_t version = system_get_boot_version();
  if(version == 2U || version == 31U) { return true; }
  const uint32_t first = imageSector();
  const int32_t length = static_cast<int32_t>(bin_sum_len);
  if(length == -1) {
    sdkPrintf(sumLengthText);
    return false;
  }
  const uint32_t sectors = (bin_sum_len / 0x1000U) + (((bin_sum_len & 0xfffU) != 0U) ? 1U : 0U);
  if((sector < first || sector > sectors) && sector < flashchip->chip_size / flashchip->sector_size && sector != 0U) { return true; }
  sdkPrintf(eraseErrorText, sector);
  return false;
}

int32_t system_get_current_sumlength() {
  const uint32_t start = imageSector() << 12U;
  const int32_t irom = get_irom0_bin_len(start);
  if(irom == -1) {
    sdkPrintf(iromErrorText);
    return -1;
  }
  const int32_t rest = get_flash_bin_len(static_cast<uint32_t>(irom) + start + 16U);
  if(rest == -1) {
    sdkPrintf(flashLengthText);
    return -1;
  }
  return irom + rest + 52;
}

// The length of the irom0 image at address: 0 for a plain image, the size field of a v2 image.
int32_t get_irom0_bin_len(uint32_t address) {
  uint32_t words[4];  // NOLINT(cppcoreguidelines-pro-type-member-init): spi_flash_read fills it
  spi_flash_read(address, words, sizeof(words));
  const uint8_t* const header = reinterpret_cast<const uint8_t*>(words);
  if(header[0] == imageMagic) { return 0; }
  if(header[0] == imageMagicV2 && header[1] == 4U) { return static_cast<int32_t>(little32(&header[12])); }
  sdkPrintf(iromMagicText);
  return -1;
}

// The summed segment length of the image at address, once its checksum (the last byte of the
// 16-byte block holding the end of the last segment) matches; -1 otherwise. The image is read in
// 16-byte blocks, in the order the SDK reads them.
int32_t get_flash_bin_len(uint32_t address) {
  uint32_t words[4];  // NOLINT(cppcoreguidelines-pro-type-member-init): spi_flash_read fills it
  uint8_t* const block = reinterpret_cast<uint8_t*>(words);
  if(spi_flash_read(address, words, sizeof(words)) != SPI_FLASH_RESULT_OK) { return -1; }
  uint32_t segments = block[1];
  if(block[0] != imageMagic) {
    sdkPrintf(flashMagicText);
    return -1;
  }
  uint32_t remaining = little32(&block[12]);
  uint32_t total = remaining;
  if(spi_flash_read(address + 16U, words, sizeof(words)) != SPI_FLASH_RESULT_OK) { return -1; }
  uint32_t next = address + 32U;
  if(segments == 0U) { return 0; }
  uint8_t checksum = 0xefU;
  uint32_t position = 0U;
  for(;;) {
    const uint32_t left = 16U - position;
    const uint8_t* cursor = &block[position];
    uint32_t tail = remaining;
    if(remaining >= left) {
      for(uint32_t i = 0U; i < left; ++i) { checksum ^= *cursor++; }
      tail = (remaining + position - 16U) & 0xfU;
      position = 0U;
      if(!sumBlocks(next, (remaining - left) >> 4U, words, checksum)) { return -1; }
      if(spi_flash_read(next, words, sizeof(words)) != SPI_FLASH_RESULT_OK) {
        sdkPrintf(tailReadErrorText, 1021);
        return -1;
      }
      next += 16U;
      cursor = block;
    }
    for(uint32_t i = 0U; i < tail; ++i) { checksum ^= *cursor++; }
    if(--segments == 0U) { return (block[15] == checksum) ? static_cast<int32_t>(total) : -1; }
    position += tail;
    if(!nextSegmentLength(next, position, words, remaining)) { return -1; }
    total += remaining;
  }
}

// Switches the boot record to the other user image once an upgrade is flagged complete.
void system_upgrade_reboot() {
  uint8_t* const parameter = static_cast<uint8_t*>(pvPortMalloc(sysParamSize, sourceFile, 0x468));
  if(parameter == nullptr) { return; }
  system_param_load(static_cast<uint16_t>(paramSector()), 0U, parameter, sysParamSize);
  const uint8_t version = system_get_boot_version();
  if(upgradeFlag != 2U) {
    vPortFree(parameter, sourceFile, 0x472);
    return;
  }
  sdkPrintf(rebootToText);
  uint32_t& boot = *reinterpret_cast<uint32_t*>(parameter);
  if(version == 2U || version == 31U) {
    if((boot & 0xfU) == 1U) {
      sdkPrintf(oneText);
      boot &= ~0xfU;
    } else {
      sdkPrintf(twoText);
      boot = (boot & ~0xfU) | 1U;
    }
  } else {
    boot |= 0x8000U;
    const bool first = (boot & 3U) == 1U;
    if((boot & 4U) == 0U) {
      sdkPrintf(first ? twoText : oneText);
      boot |= 4U;
    } else {
      sdkPrintf(first ? oneText : twoText);
      boot = (boot & ~3U) | (first ? 0U : 1U) | 4U;
    }
  }
  system_param_save_with_protect(static_cast<uint16_t>(paramSector()), parameter, sysParamSize);
  vPortFree(parameter, sourceFile, 0x497);
  system_restart();
}

bool system_deep_sleep_instant(uint64_t microseconds) {
  if(!setSleepCycles(microseconds, tooLongInstantText)) { return false; }
  return enterDeepSleep();
}

bool system_deep_sleep(uint64_t microseconds) {
  const uint8_t mode = wifi_get_opmode();
  if(!setSleepCycles(microseconds, tooLongText)) { return false; }
  deep_sleep_flag = 1U;
  stopInterfaces(mode);
  ets_timer_disarm(&sta_con_timer);
  ets_timer_setfn(&sta_con_timer, enterDeepSleepFromTimer, nullptr);
  ets_timer_arm_new(&sta_con_timer, 100, 0, 1);
  return true;
}

bool system_deep_sleep_set_option(uint8_t option) {
  if(option != 0U && option != 1U && option != 2U && option != 4U) { return false; }
  deepSleepOption = option;
  return true;
}

uint8_t system_phy_temperature_alert() { return phy_get_check_flag(0); }

void system_phy_set_max_tpw(uint8_t power) { phy_set_most_tpw(power); }

void system_phy_set_tpw_via_vdd33(uint16_t vdd33) { phy_vdd33_set_tpw(vdd33); }

void system_set_os_print(uint8_t onoff) { osPrint = (onoff != 0U) ? 1U : 0U; }

uint8_t IRAM_ATTR system_get_os_print() { return osPrint; }

// A format string in flash is copied to RAM first, since ets_vprintf reads it a byte at a time;
// with too little heap for it, a 64-byte prefix on the stack is printed instead.
int IRAM_ATTR os_printf_plus(const char* format, ...) {
  if(system_get_os_print() != 1U) { return 0; }
  va_list arguments;
  va_start(arguments, format);
  int printed = 0;
  if((reinterpret_cast<uint32_t>(format) & flashCodeBase) != flashCodeBase) {
    printed = ets_vprintf(ets_write_char, format, arguments);
  } else {
    uint16_t length = wordLength(static_cast<uint32_t>(ets_strlen(format)) & 0xffffU);
    alignas(4) char stackCopy[68];  // NOLINT(cppcoreguidelines-pro-type-member-init): filled below
    char* copy = stackCopy;
    const bool onHeap = system_get_free_heap_size() >= xPortWantedSizeAlign(length + 1U);
    if(onHeap) {
      copy = static_cast<char*>(pvPortMalloc(length + 1U, sourceFile, 111));
    } else if(length > 64U) {
      length = 64U;
    }
    ets_memcpy(copy, format, length);
    copy[length] = '\0';
    printed = ets_vprintf(ets_write_char, copy, arguments);
    if(onHeap) { vPortFree(copy, sourceFile, 126); }
  }
  va_end(arguments);
  return printed;
}

void IRAM_ATTR system_restart_core() {
  Wait_SPI_Idle(flashchip);
  Cache_Read_Disable();
  reg(0x3ff00024U) &= ~0x18U;
  reinterpret_cast<void (*)()>(0x40000080U)();
}

// The last step into deep sleep, from IRAM with the cache off: flushes the SPI unit, pulses
// GPIO11, marks the RTC memory as asleep and stops the CPU.
void IRAM_ATTR system_deep_sleep_local_2() {
  ets_intr_lock();
  Wait_SPI_Idle(flashchip);
  Cache_Read_Disable();
  reg(0x60000200U) = 0x200000U;
  // cppcheck-suppress knownConditionTrueFalse ; a hardware register the chip clears
  while(reg(0x60000200U) != 0U) {}
  reg(rtc + 0x230U) = (reg(rtc + 0x230U) & ~0x130U) | 0x30U;
  gpio_output_set(0x800U, 0U, 0x800U, 0U);
  ets_delay_us(20U);
  gpio_output_set(0U, 0U, 0U, 0x800U);
  uint32_t marker[7];  // NOLINT(cppcoreguidelines-pro-type-member-init): cleared by ets_memset
  ets_memset(marker, 0, sizeof(marker));
  reg(rtc + 0x130U) = 5U;
  marker[0] = 5U;
  system_rtc_mem_write(0U, marker, sizeof(marker));
  reg(rtc + 0x108U) = 0x100000U;
}

uint32_t IRAM_ATTR system_get_time() { return reg(0x3ff20c00U) + WdevTimOffSet; }

uint32_t IRAM_ATTR system_get_free_heap_size() { return xPortGetFreeHeapSize(); }

bool IRAM_ATTR system_os_post(uint8_t prio, os_signal_t sig, os_param_t par) {
  if(prio >= userTaskPriorities) {
    sdkPrintf(postPriorityText, userTaskPriorities);
    return false;
  }
  return etsPost(static_cast<uint8_t>(prio + 2U), sig, par) == 0U;
}

bool system_os_task(os_task_t task, uint8_t prio, os_event_t* queue, uint8_t qlen) {
  if(prio >= userTaskPriorities) {
    sdkPrintf(taskPriorityText, userTaskPriorities);
    return false;
  }
  if(queue == nullptr || qlen == 0U) {
    sdkPrintf(taskQueueText);
    return false;
  }
  ets_task(task, static_cast<uint8_t>(prio + 2U), queue, qlen);
  return true;
}

// Copies whole words between RAM and the 768-byte RTC user memory, word address src_addr on.
bool IRAM_ATTR system_rtc_mem_write(uint8_t des_addr, const void* src_addr, uint16_t save_size) {
  if(des_addr >= rtcUserWords || src_addr == nullptr || (reinterpret_cast<uint32_t>(src_addr) & 3U) != 0U ||
     static_cast<int32_t>(save_size) > static_cast<int32_t>((rtcUserWords - des_addr) * 4U)) {
    return false;
  }
  const uint32_t words = ((save_size & 3U) != 0U) ? (static_cast<uint32_t>(save_size >> 2U) + 1U) : (save_size >> 2U);
  const uint32_t* source = static_cast<const uint32_t*>(src_addr);
  for(uint32_t i = 0; i < words; ++i) { reg(rtcUserMemory + ((des_addr + i) * 4U)) = source[i]; }
  return true;
}

bool IRAM_ATTR system_rtc_mem_read(uint8_t src_addr, void* des_addr, uint16_t load_size) {
  if(src_addr >= rtcUserWords || des_addr == nullptr || (reinterpret_cast<uint32_t>(des_addr) & 3U) != 0U ||
     static_cast<int32_t>(load_size) > static_cast<int32_t>((rtcUserWords - src_addr) * 4U)) {
    return false;
  }
  const uint32_t words = ((load_size & 3U) != 0U) ? (static_cast<uint32_t>(load_size >> 2U) + 1U) : (load_size >> 2U);
  uint32_t* destination = static_cast<uint32_t*>(des_addr);
  for(uint32_t i = 0; i < words; ++i) { destination[i] = reg(rtcUserMemory + ((src_addr + i) * 4U)); }
  return true;
}

void system_phy_set_rfoption(uint8_t option) { phy_afterwake_set_rfoption(option); }

void system_phy_set_powerup_option(uint8_t option) { phy_set_powerup_option(option); }

bool system_update_cpu_freq(uint8_t freq) {
  if(freq == 80U) {
    reg(0x3ff00014U) &= ~1U;
  } else if(freq == 160U) {
    reg(0x3ff00014U) |= 1U;
  } else {
    return false;
  }
  ets_update_cpu_frequency(freq);
  return true;
}

uint8_t system_get_cpu_freq() { return static_cast<uint8_t>(ets_get_cpu_frequency()); }

bool system_overclock() {
  if(system_get_cpu_freq() != 80U) { return false; }
  cpu_overclock = 1U;
  system_update_cpu_freq(160U);
  return true;
}

bool system_restoreclock() {
  if(system_get_cpu_freq() != 160U || cpu_overclock != 1U) { return false; }
  cpu_overclock = 0U;
  system_update_cpu_freq(80U);
  return true;
}

void system_timer_reinit() {
  timer2_ms_flag = 0U;
  reg(0x60000628U) = 132U;
}

uint32_t system_relative_time(uint32_t time) { return reg(0x3ff20c00U) + WdevTimOffSet - time; }

// Called by DHCP and a static address: posts EVENT_STAMODE_GOT_IP when the address changed,
// prints it, and leaves the status LED on.
void system_station_got_ip_set(const ip_addr_t* address, const ip_addr_t* mask, const ip_addr_t* gateway) {
  uint8_t* const station = field<uint8_t*>(g_ic, 16);
  uint8_t* const netif = *reinterpret_cast<uint8_t**>(station);
  if(netif == nullptr) { return; }
  if(event_cb != nullptr &&
     (address->addr != field<uint32_t>(netif, 4) || mask->addr != field<uint32_t>(netif, 8) || gateway->addr != field<uint32_t>(netif, 12))) {
    uint32_t* const event = static_cast<uint32_t*>(pvPortZalloc(sizeof(System_Event_t), sourceFile, 0x5b9));
    if(event != nullptr) {
      event[0] = EVENT_STAMODE_GOT_IP;
      event[1] = field<uint32_t>(netif, 4);
      event[2] = field<uint32_t>(netif, 8);
      event[3] = field<uint32_t>(netif, 12);
      if(etsPost(eventTaskPriority, EVENT_STAMODE_GOT_IP, reinterpret_cast<uint32_t>(event)) != 0U) { vPortFree(event, sourceFile, 0x5c2); }
    }
  }
  sdkPrintf(gotIpText, netif[4], netif[5], netif[6], netif[7], netif[8], netif[9], netif[10], netif[11], netif[12], netif[13], netif[14], netif[15]);
  sdkPrintf(newLineText);
  uint8_t* const current = field<uint8_t*>(g_ic, 16);
  current[210] = 5U;
  current[208] = 5U;
  if(g_ic[0x215] == 1U && g_ic[0x214] == 1U) {
    ets_timer_disarm(&sta_con_timer);
    const uint8_t pin = g_ic[0x216];
    const uint32_t level = status_led_output_level;
    gpio_output_set(level << pin, static_cast<uint32_t>((level & 1U) == 0U) << pin, 1U << pin, 0U);
  }
}

void system_print_meminfo() {
  const uint32_t heapEnd = 0x3fffc000U;
  sdkPrintf(dataText, &_data_start, &_data_end, span(&_data_start, &_data_end));
  sdkPrintf(rodataText, &_rodata_start, &_rodata_end, span(&_rodata_start, &_rodata_end));
  sdkPrintf(bssText, &_bss_start, &_bss_end, span(&_bss_start, &_bss_end));
  sdkPrintf(heapText, &_heap_start, heapEnd, heapEnd - reinterpret_cast<uint32_t>(&_heap_start));
}

// From the efuse words when the OTP MAC is the chip's own, else from the configured MAC.
uint32_t system_get_chip_id() {
  if((g_ic[0x69e] & 1U) != 0U) { return ((reg(0x3ff00054U) & 0xffffU) << 8U) | (reg(0x3ff00050U) >> 24U); }
  return (static_cast<uint32_t>(g_ic[0x6a1]) << 16U) | (static_cast<uint32_t>(g_ic[0x6a2]) << 8U) | g_ic[0x6a3];
}

uint32_t system_rtc_clock_cali_proc() { return pm_rtc_clock_cali_proc(); }

uint32_t system_get_rtc_time() { return reg(rtc + 0x11cU); }

// Seconds since 1970 by the Gregorian day count, March first.
uint64_t system_mktime(uint32_t year, uint32_t mon, uint32_t day, uint32_t hour, uint32_t min, uint32_t sec) {
  mon -= 2U;
  if(static_cast<int32_t>(mon) < 1) {
    mon += 12U;
    --year;
  }
  const uint32_t days = day + ((367U * mon) / 12U) + (year / 4U) - (year / 100U) + (year / 400U);
  const uint64_t total = static_cast<uint64_t>(days) + static_cast<uint32_t>(year * 365U);
  return ((((total * 24U) + hour) * 60U + min) * 60U) + sec - 62164713600ULL;
}

void system_init_done_cb(init_done_cb_t cb) { done_cb = cb; }

rst_info* system_get_rst_info() { return &rst_if; }

// An element of a flash array, read as whole words.
uint8_t system_get_data_of_array_8(const uint8_t* array, uint32_t index) {
  const uint32_t offset = (reinterpret_cast<uint32_t>(array) & 3U) + index;
  const uint32_t* const base = reinterpret_cast<const uint32_t*>(reinterpret_cast<uint32_t>(array) & ~3U);
  return static_cast<uint8_t>(base[offset >> 2U] >> ((offset & 3U) * 8U));
}

uint16_t system_get_data_of_array_16(const uint16_t* array, uint32_t index) {
  const uint32_t offset = (reinterpret_cast<uint32_t>(array) & 3U) + (index * 2U);
  const uint32_t* const base = reinterpret_cast<const uint32_t*>(reinterpret_cast<uint32_t>(array) & ~3U);
  return static_cast<uint16_t>(base[offset >> 2U] >> ((offset & 3U) * 8U));
}

// Copies a word-aligned flash string with its terminator, if destination's size holds it.
bool system_get_string_from_flash(const char* source, char* destination, uint16_t size) {
  if((reinterpret_cast<uint32_t>(source) & 3U) != 0U) { return false; }
  const uint16_t length = static_cast<uint16_t>(ets_strlen(source));
  const uint16_t words = wordLength(length);
  if(length == words && length >= size) { return false; }
  if(length < words && size < words) { return false; }
  ets_memcpy(destination, source, words);
  destination[length] = '\0';
  return true;
}

uint8_t system_get_checksum(const uint8_t* data, uint16_t length) {
  uint8_t sum = 0xefU;
  for(uint16_t i = 0; i != length; ++i) { sum = static_cast<uint8_t>(sum ^ data[i]); }
  return sum;
}

// Erases, writes and reads back one sector until it holds the data.
void wifi_param_save_protect_with_check(uint16_t sector, uint32_t sectorSize, const void* data, uint16_t length) {
  uint32_t* const check = static_cast<uint32_t*>(pvPortZalloc(length, sourceFile, 0x7fc));
  if(check == nullptr) { return; }
  const uint32_t address = sector * sectorSize;
  while(true) {
    if(spi_flash_erase_sector(sector) != SPI_FLASH_RESULT_OK) {
      sdkPrintf(eraseFailText);
    } else if(spi_flash_write(address, static_cast<uint32_t*>(const_cast<void*>(data)), length) != SPI_FLASH_RESULT_OK) {
      sdkPrintf(writeFailText);
    } else if(spi_flash_read(address, check, length) != SPI_FLASH_RESULT_OK) {
      sdkPrintf(readFailText);
    } else if(ets_memcmp(check, data, length) == 0) {
      break;
    }
    sdkPrintf(sectorErrorText, sector);
  }
  vPortFree(check, sourceFile, 0x817);
}

// Writes param to the copy the record does not point at, then turns the record to it, so a
// power cut leaves one good copy.
bool system_param_save_with_protect(uint16_t start_sec, void* param, uint16_t len) {
  if(param == nullptr || len > flashchip->sector_size) { return false; }
  ParamRecord record;  // NOLINT(cppcoreguidelines-pro-type-member-init): read from flash
  readParamRecord(start_sec, &record);
  record.which = (record.which == 0U) ? 1U : 0U;
  wifi_param_save_protect_with_check(static_cast<uint16_t>(start_sec + record.which), flashchip->sector_size, param, len);
  if(record.first == paramRecordFirst && record.last == paramRecordLast) {
    ++record.saves;
  } else {
    record.saves = 1U;
  }
  record.first = paramRecordFirst;
  record.last = paramRecordLast;
  record.length[record.which] = paramRecordSum;
  record.checksum[record.which] = system_get_checksum(static_cast<const uint8_t*>(param), static_cast<uint16_t>(record.length[record.which]));
  wifi_param_save_protect_with_check(static_cast<uint16_t>(start_sec + 2U), flashchip->sector_size, &record, sizeof(record));
  return true;
}

void system_save_sys_param() { system_param_save_with_protect(static_cast<uint16_t>(paramSector()), &g_ic[0x20c], sysParamSize); }

bool system_param_load(uint16_t start_sec, uint16_t offset, void* param, uint16_t len) {
  if(param == nullptr || static_cast<uint32_t>(offset) + len > flashchip->sector_size) { return false; }
  ParamRecord record;  // NOLINT(cppcoreguidelines-pro-type-member-init): read from flash
  readParamRecord(start_sec, &record);
  const uint32_t which = (record.which != 0U) ? 1U : 0U;
  spi_flash_read(((start_sec + which) * flashchip->sector_size) + offset, static_cast<uint32_t*>(param), len);
  return true;
}

void system_uart_swap() {
  user_uart_wait_tx_fifo_empty(0U, uartDrainTimeout);
  user_uart_wait_tx_fifo_empty(1U, uartDrainTimeout);
  reg(0x60000808U) = (reg(0x60000808U) & ~0x130U) | 0x100U;
  reg(0x60000810U) = (reg(0x60000810U) & ~0x130U) | 0x100U;
  reg(0x3ff00028U) |= 4U;
}

void system_uart_de_swap() {
  user_uart_wait_tx_fifo_empty(0U, uartDrainTimeout);
  user_uart_wait_tx_fifo_empty(1U, uartDrainTimeout);
  reg(0x3ff00028U) &= ~4U;
}

const char* system_get_sdk_version() { return SDK_VERSION; }

}  // extern "C"

#endif
