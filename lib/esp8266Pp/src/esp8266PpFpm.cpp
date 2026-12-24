#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp pm_for_bcn_only_mode.o, in source: forced sleep with the radio off (the
// wifi_fpm_* API). Opened, it waits until wifi_fpm_do_sleep arms the idle callback; the idle
// callback then sleeps for what is left of the asked time once nothing is to be sent, as modem
// sleep (a timer wakes it) or light sleep (the RTC wakes it), and wakes the RF and PHY again.
// A sleep of 0xfffffff microseconds lasts until wifi_fpm_do_wakeup or an external wakeup.
#ifndef NONOSDK22x_190703
#error "esp8266PpFpm replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>
#include <spi_flash.h>

extern ETSTimer check_timeouts_timer;
extern ETSTimer* timer_list;
extern uint8_t timer2_ms_flag;
extern uint32_t WdevTimOffSet;
extern uint32_t rf_cal_sec;
extern uint8_t phy_rx_gain_dc_flag;
extern uint8_t* phy_rx_gain_dc_table;
extern uint8_t pend_flag_periodic_cal;
extern uint8_t pend_flag_noise_check;

void ets_set_idle_cb(void (*callback)(void* argument), void* argument);
void* pvPortZalloc(size_t size, const char* file, int line);
uint8_t wifi_get_opmode();
void reset_noise_timer(uint16_t interval);
void pp_disable_noise_timer();
void periodic_cal_top(int a);
void noise_check_loop(int a, int b);
void clockgate_watchdog(int enable);
void pp_soft_wdt_restart();
void pp_soft_wdt_stop();
void ppProcessWaitQ();
int ppCheckTxIdle(int interface);
int pm_is_open();
void pm_shutdown();
void pm_wakeup_init(uint32_t mode, uint32_t again);
uint8_t pm_goto_sleep(uint32_t mode);
void pm_wait4wakeup(uint32_t mode);
void pm_wakeup_opt(uint32_t options, uint32_t level);
void pm_set_sleep_mode(uint32_t mode);
void pm_set_sleep_cycles(uint32_t low, uint32_t high);
uint32_t pm_rtc2usec(uint32_t ticks, uint32_t period);
uint64_t pm_usec2rtc_64(uint64_t microseconds, uint32_t calibration);
uint32_t pm_get_ck170_period();
uint32_t pm_rtc_clock_cali_proc();

void fpm_set_type_from_upper(uint8_t type);
uint8_t fpm_get_slp_type();
uint32_t fpm_rf_is_closed();
uint32_t fpm_is_open();
uint8_t fpm_allow_tx();
void fpm_close();
void fpm_open();
void fpm_attach();
void fpm_set_wakeup_cb(void (*callback)());
void fpm_do_wakeup();
int8_t fpm_do_sleep(uint32_t microseconds);
void fpm_auto_sleep_set_in_null_mode(uint8_t enable);
uint8_t get_fpm_auto_sleep_flag();
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  enum : uint8_t { typeNone = 0U,
                   typeLight = 1U,
                   typeModem = 2U,
  };

  // The state in flags: idle, asked to sleep, asleep, open and ready.
  enum : uint8_t { stateIdle = 0U,
                   stateAsked = 1U,
                   stateAsleep = 2U,
                   stateReady = 3U,
  };

  // Light sleep sets its length in RTC cycles unless it lasts until woken.
  constexpr uint32_t flagCycles = 1U << 0U;
  constexpr uint32_t stateShift = 9U;
  constexpr uint32_t stateMask = 7U << stateShift;
  constexpr uint32_t flagForever = 1U << 12U;
  constexpr uint32_t flagOpen = 1U << 13U;
  // pm_wakeup_opt: wake on the cycles set, and on the RTC timer, at level 1.
  constexpr uint32_t wakeCycles = 8U;
  constexpr uint32_t wakeTimer = 4U;
  constexpr uint32_t wakeLevel = 1U;

  constexpr uint32_t forever = 0xfffffffU;
  constexpr uint32_t wakeMargin = 3000U;
  constexpr uint32_t shortestLight = 11600U;
  constexpr uint32_t gainTableLength = 0x2f4U;
  constexpr uint32_t gainTableRead = 0x274U;
  constexpr uint32_t checkTimeoutsMs = 25U;
  constexpr uint32_t checkTimeoutsSleepMs = 3000U;

  // The RTC counter, the RTC wake cause, the MAC clock, the CPU clock and FRC2's load, count and
  // alarm.
  constexpr uint32_t rtcCounter = 0x6000071cU;
  constexpr uint32_t rtcCause = 0x60000728U;
  constexpr uint32_t macClock = 0x3ff20c00U;
  constexpr uint32_t cpuClock = 0x3ff00014U;
  constexpr uint32_t frc2Load = 0x60000620U;
  constexpr uint32_t frc2Count = 0x60000624U;
  constexpr uint32_t frc2Alarm = 0x60000630U;

  alignas(4) const char sourceFile[] PROGMEM = "pm_for_bcn_only_mode.c";
  alignas(4) const char disableText[] PROGMEM = "force slp disable";
  alignas(4) const char enableText[] PROGMEM = "force slp enable";
  alignas(4) const char typeText[] PROGMEM = ",type: %d";
  alignas(4) const char newlineText[] PROGMEM = "\n";
  alignas(4) const char closeText[] PROGMEM = "fpm close %d \n";
  alignas(4) const char allocText[] PROGMEM = "fpm_err,flash_tmp alloc fail\n";
  alignas(4) const char openText[] PROGMEM = "fpm open,type:%d %d\n";
  alignas(4) const char listText[] PROGMEM = "list_null\n";
  alignas(4) const char autoText[] PROGMEM = "nul mode, fpm auto sleep set:";
  alignas(4) const char autoOffText[] PROGMEM = "disalbe\n";
  alignas(4) const char autoOnText[] PROGMEM = "enalbe\n";
  // ets_printf reads these from RAM.
  const char assertFormat[] = "%s %u\n";
  const char assertName[] = "fpm";

  // No member initialisers: it lives in .bss, zeroed before any code runs.
  // cppcheck-suppress-begin uninitMemberVarNoCtor
  struct Fpm {
    uint32_t period;
    uint32_t rtcAtSleep;
    uint32_t clockAtSleep;
    uint32_t frc2AtSleep;
    uint32_t flags;
    uint32_t sleepUs;
    ETSTimer wakeTimer;
    uint8_t sleepResult;
    uint8_t cpu160;
    uint8_t type;
    uint8_t autoSleep;
    uint8_t* gainTable;
    void (*wakeupCallback)();
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor

  Fpm fpm;
  uint8_t sleepMode = typeModem;

  volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  uint32_t state() { return (fpm.flags & stateMask) >> stateShift; }

  void setState(uint32_t next) { fpm.flags = (fpm.flags & ~stateMask) | (next << stateShift); }

  [[noreturn]] void halt(uint32_t line) {
    ets_printf(assertFormat, assertName, line);
    while(true) {}
  }

  void armCheckTimeouts(uint32_t ms) {
    ets_timer_disarm(&check_timeouts_timer);
    ets_timer_arm_new(&check_timeouts_timer, static_cast<int>(ms), 1, 1);
  }

  // The FRC2 ticks of microseconds: 5 per microsecond, or 5/16 with the millisecond timer.
  uint32_t frc2Ticks(uint32_t microseconds) {
    const uint32_t ticks = microseconds * 5U;
    return timer2_ms_flag != 0U ? (ticks * 2U) >> 5U : ticks;
  }

  // The PHY's RX gain and DC table back from the RF calibration sector.
  void readGainTable() {
    if(fpm.gainTable == nullptr) { halt(0x10cU); }
    spi_flash_read(rf_cal_sec * flashchip->sector_size, reinterpret_cast<uint32_t*>(fpm.gainTable + 128), gainTableRead);
  }

  // The RF and PHY woken from either sleep, and the calibrations that fell due meanwhile run.
  void wakeRadio() {
    readGainTable();
    phy_rx_gain_dc_flag = 0U;
    phy_rx_gain_dc_table = fpm.gainTable + 256;
    if(sleepMode == typeLight) {
      if(fpm.sleepResult < 2U) {
        pm_wakeup_init(2U, 0U);
        fpm.sleepResult = 2U;
      } else {
        pm_wakeup_init(2U, 1U);
      }
      ets_intr_unlock();
      clockgate_watchdog(0);
      pp_soft_wdt_restart();
      if(fpm.cpu160 == 1U) {
        reg(cpuClock) = reg(cpuClock) | 1U;
        ets_update_cpu_frequency(160);
      }
    } else if(sleepMode == typeModem) {
      clockgate_watchdog(1);
      pm_wakeup_init(8U, 0U);
      clockgate_watchdog(0);
    }
    if(phy_rx_gain_dc_flag == 1U && fpm.gainTable == nullptr) { halt(0x134U); }
    if(pend_flag_periodic_cal == 1U) {
      pend_flag_periodic_cal = 0U;
      periodic_cal_top(0);
    }
    if(pend_flag_noise_check == 1U) {
      pend_flag_noise_check = 0U;
      noise_check_loop(1, 1);
    }
  }

  // Awake again: ready for the next sleep while still open, and the frames held back sent.
  void woken() {
    wakeRadio();
    setState((fpm.flags & flagOpen) != 0U ? stateReady : stateIdle);
    ppProcessWaitQ();
  }

  void notify() {
    if(fpm.wakeupCallback != nullptr) { fpm.wakeupCallback(); }
  }

  // Light sleep over: the clocks moved on by the time slept.
  void lightSleepWoken() {
    if(fpm.sleepResult == 0U) {
      const uint32_t slept = pm_rtc2usec(reg(rtcCounter) - fpm.rtcAtSleep, fpm.period);
      const uint32_t advance = slept + fpm.clockAtSleep - reg(macClock);
      WdevTimOffSet += advance;
      reg(frc2Load) = fpm.frc2AtSleep + frc2Ticks(advance);
    }
    if((reg(rtcCause) & 3U) == 0U) { halt(0x179U); }
    if(state() != stateAsleep) { halt(0x184U); }
    woken();
    armCheckTimeouts(checkTimeoutsSleepMs);
    reset_noise_timer(checkTimeoutsSleepMs);
    notify();
  }

  void modemSleepTimer(void* /*argument*/) {
    if(state() != stateAsleep) { halt(0x194U); }
    woken();
    notify();
  }

  void enterLightSleep(uint32_t cycles) {
    uint32_t options = wakeTimer;
    if((fpm.flags & flagCycles) != 0U) {
      pm_set_sleep_cycles(cycles, 0U);
      options |= wakeCycles;
    }
    pm_wakeup_opt(options, wakeLevel);
    if(state() != stateAsked) { halt(0x1d5U); }
    setState(stateAsleep);
    fpm.rtcAtSleep = reg(rtcCounter);
    fpm.clockAtSleep = reg(macClock);
    fpm.frc2AtSleep = reg(frc2Count);
    fpm.sleepResult = 2U;
    fpm.sleepResult = pm_goto_sleep(2U);
    if(fpm.sleepResult == 0U) { pm_wait4wakeup(2U); }
  }

  uint32_t rtcTicks(uint32_t microseconds) { return static_cast<uint32_t>(pm_usec2rtc_64(microseconds, fpm.period)); }

  // Light sleep for microseconds less the wakeup margin; 1 when that is too short to be worth it.
  int8_t lightSleep(uint32_t microseconds) {
    fpm.period = pm_get_ck170_period();
    const uint32_t asked = microseconds - wakeMargin;
    const uint32_t shortest = rtcTicks(asked);
    const uint32_t start = reg(macClock);
    if(shortest <= 300U) { return 1; }
    fpm.cpu160 = (reg(cpuClock) & 1U) != 0U ? 1U : 0U;
    if(fpm.cpu160 == 1U) {
      reg(cpuClock) = reg(cpuClock) & ~1U;
      ets_update_cpu_frequency(80);
    }
    pp_soft_wdt_stop();
    clockgate_watchdog(1);
    pm_set_sleep_mode(2U);
    fpm.period = pm_rtc_clock_cali_proc();
    const uint32_t ticks = rtcTicks(asked);
    const uint32_t spent = rtcTicks(reg(macClock) - start);
    if(fpm.gainTable == nullptr) { halt(0x208U); }
    spi_flash_read(rf_cal_sec * flashchip->sector_size, reinterpret_cast<uint32_t*>(fpm.gainTable + 128), gainTableRead);
    ets_intr_lock();
    if(spent + 1000U >= ticks - 300U) {
      wakeRadio();
      return 1;
    }
    if((fpm.flags & flagForever) != 0U) {
      fpm.flags &= ~flagCycles;
    } else {
      fpm.flags |= flagCycles;
    }
    enterLightSleep(ticks - spent - 300U);
    return 0;
  }

  // Modem sleep with the RF off; a timer wakes it unless it lasts until woken.
  int8_t modemSleep(uint32_t microseconds) {
    const uint32_t start = reg(macClock);
    if(microseconds - wakeMargin <= 50U) { return 1; }
    clockgate_watchdog(1);
    pm_set_sleep_mode(8U);
    clockgate_watchdog(0);
    const uint32_t spent = reg(macClock) - start;
    if(spent + 6100U >= microseconds - 3050U) {
      wakeRadio();
      return 1;
    }
    if((fpm.flags & flagForever) == 0U) {
      ets_timer_disarm(&fpm.wakeTimer);
      ets_timer_arm_new(&fpm.wakeTimer, static_cast<int>((microseconds - spent - 3050U) / 1000U), 0, 1);
    }
    if(state() != stateAsked) { halt(0x243U); }
    setState(stateAsleep);
    return 0;
  }

  // Light sleep keeps on only while no software timer falls due before it would end.
  uint8_t chooseMode(uint32_t remaining) {
    if((fpm.flags & flagForever) != 0U) { return typeLight; }
    if(timer_list == nullptr) {
      sdkPrintf(listText);
      return typeLight;
    }
    const uint32_t end = reg(frc2Count) + frc2Ticks(remaining);
    return timer_list->timer_expire < end ? typeModem : typeLight;
  }

  // The sleep mode for a sleep of microseconds: light when the type and the time allow, with
  // the noise and check timers stopped for it, else modem.
  void chooseSleep(uint32_t microseconds) {
    if(fpm.type != typeLight) {
      sleepMode = typeModem;
      return;
    }
    pp_disable_noise_timer();
    ets_timer_disarm(&check_timeouts_timer);
    sleepMode = chooseMode(microseconds);
    if(sleepMode == typeModem) {
      reset_noise_timer(checkTimeoutsSleepMs);
      armCheckTimeouts(checkTimeoutsSleepMs);
    }
  }

  // Sleeps for microseconds, or until woken when that is forever; a sleep that cannot start
  // leaves the state ready or idle, the timers running again and the upper layer told.
  void sleepFor(uint32_t microseconds) {
    fpm.flags &= ~flagForever;
    if(microseconds == forever) { fpm.flags |= flagForever; }
    chooseSleep(microseconds);
    int8_t failed = 0;
    if(sleepMode == typeLight) {
      failed = lightSleep(microseconds);
    } else if(sleepMode == typeModem) {
      failed = modemSleep(microseconds);
    }
    if(failed != 0) {
      setState((fpm.flags & flagOpen) != 0U ? stateReady : stateIdle);
      if(sleepMode == typeLight) {
        reset_noise_timer(checkTimeoutsSleepMs);
        armCheckTimeouts(checkTimeoutsSleepMs);
      }
      ets_set_idle_cb(nullptr, nullptr);
      notify();
    } else {
      ets_set_idle_cb(nullptr, nullptr);
      if(sleepMode == typeLight) { lightSleepWoken(); }
    }
  }

  // Idle callback: sleeps for what is left of the asked time once nothing is to be sent.
  void idle(void* /*argument*/) {
    ets_intr_unlock();
    if((fpm.flags & flagOpen) == 0U || state() != stateAsked) { halt(0x25dU); }
    if(pm_is_open() != 0) { halt(0x25eU); }
    if(ppCheckTxIdle(1) != 1) {
      const uint32_t asked = fpm.sleepUs;
      uint32_t remaining = 0U;
      if(asked > forever - 1U) {
        remaining = forever;
      } else if(reg(macClock) - fpm.clockAtSleep + 100U < asked) {
        remaining = asked + fpm.clockAtSleep - reg(macClock);
      }
      if(remaining <= shortestLight) {
        setState((fpm.flags & flagOpen) != 0U ? stateReady : stateIdle);
        ets_set_idle_cb(nullptr, nullptr);
        notify();
      } else {
        sleepFor(remaining);
      }
    }
    ets_intr_lock();
    reg(frc2Alarm) = reg(frc2Count) + (timer2_ms_flag != 0U ? 80U : 0x500U);
  }

}  // namespace

extern "C" {

void fpm_set_type_from_upper(uint8_t type) {
  if(type == typeNone) {
    armCheckTimeouts(checkTimeoutsMs);
    fpm.type = typeNone;
    sdkPrintf(disableText);
  } else {
    sdkPrintf(enableText);
    if(type == typeLight || type == typeModem) {
      if(type != fpm.type) {
        if(type == typeLight) {
          armCheckTimeouts(checkTimeoutsSleepMs);
          reset_noise_timer(checkTimeoutsSleepMs);
        } else {
          armCheckTimeouts(checkTimeoutsMs);
          reset_noise_timer(100U);
        }
        fpm.type = type;
      }
      sdkPrintf(typeText, type);
    }
  }
  sdkPrintf(newlineText);
}

uint8_t fpm_get_slp_type() { return fpm.type; }

uint32_t fpm_rf_is_closed() { return state() == stateAsleep ? 1U : 0U; }

uint32_t fpm_is_open() { return (fpm.flags & flagOpen) != 0U ? 1U : 0U; }

uint8_t fpm_allow_tx() { return (state() == stateIdle || state() == stateReady) ? 1U : 0U; }

void fpm_close() {
  if((fpm.flags & flagOpen) == 0U) { return; }
  ets_set_idle_cb(nullptr, nullptr);
  if(sleepMode == typeModem && fpm_rf_is_closed() != 0U) {
    ets_timer_disarm(&fpm.wakeTimer);
    woken();
  }
  sdkPrintf(closeText, state());
  fpm.clockAtSleep = 0U;
  fpm.flags &= ~flagOpen;
  if(state() != stateIdle) { setState(stateIdle); }
  if(fpm.gainTable != nullptr) {
    vPortFree(fpm.gainTable, sourceFile, 201);
    fpm.gainTable = nullptr;
  }
}

void fpm_open() {
  if((fpm.flags & flagOpen) != 0U) { return; }
  if(pm_is_open() != 0) { pm_shutdown(); }
  if(fpm.gainTable == nullptr) {
    fpm.gainTable = static_cast<uint8_t*>(pvPortZalloc(gainTableLength, sourceFile, 219));
    if(fpm.gainTable == nullptr) {
      sdkPrintf(allocText);
      return;
    }
  }
  fpm.flags |= flagOpen;
  ets_set_idle_cb(nullptr, nullptr);
  sdkPrintf(openText, fpm.type, state());
  if(state() == stateIdle) { setState(stateReady); }
}

void fpm_attach() {
  fpm.sleepResult = 2U;
  ets_timer_setfn(&fpm.wakeTimer, modemSleepTimer, nullptr);
  fpm.type = typeModem;
  fpm.cpu160 = 0U;
  fpm.flags &= ~flagOpen;
}

void fpm_set_wakeup_cb(void (*callback)()) { fpm.wakeupCallback = callback; }

void fpm_do_wakeup() {
  if((fpm.flags & flagOpen) == 0U || pm_is_open() != 0 || sleepMode != typeModem || state() != stateAsleep) { return; }
  ets_set_idle_cb(nullptr, nullptr);
  ets_timer_disarm(&fpm.wakeTimer);
  woken();
}

// Arms the idle callback to sleep for microseconds: -2 when not open, -1 when not ready.
int8_t fpm_do_sleep(uint32_t microseconds) {
  if(wifi_get_opmode() != 0U) { halt(0x2f6U); }
  if(pm_is_open() != 0) { halt(0x2f7U); }
  if((fpm.flags & flagOpen) == 0U) { return -2; }
  if(state() != stateReady) { return -1; }
  if(fpm.type != typeNone) {
    fpm.clockAtSleep = reg(macClock);
    fpm.sleepUs = microseconds;
    ets_set_idle_cb(idle, nullptr);
    setState(stateAsked);
  }
  return 0;
}

void fpm_auto_sleep_set_in_null_mode(uint8_t enable) {
  sdkPrintf(autoText);
  fpm.autoSleep = enable != 0U ? 1U : 0U;
  sdkPrintf(enable != 0U ? autoOnText : autoOffText);
}

uint8_t get_fpm_auto_sleep_flag() { return fpm.autoSleep; }

void wifi_fpm_set_sleep_type(uint8_t type) __attribute__((alias("fpm_set_type_from_upper")));
uint8_t wifi_fpm_get_sleep_type() __attribute__((alias("fpm_get_slp_type")));
void wifi_fpm_close() __attribute__((alias("fpm_close")));
void wifi_fpm_open() __attribute__((alias("fpm_open")));
void wifi_fpm_set_wakeup_cb(void (*callback)()) __attribute__((alias("fpm_set_wakeup_cb")));
void wifi_fpm_do_wakeup() __attribute__((alias("fpm_do_wakeup")));
int8_t wifi_fpm_do_sleep(uint32_t microseconds) __attribute__((alias("fpm_do_sleep")));
void wifi_fpm_auto_sleep_set_in_null_mode(uint8_t enable) __attribute__((alias("fpm_auto_sleep_set_in_null_mode")));

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
