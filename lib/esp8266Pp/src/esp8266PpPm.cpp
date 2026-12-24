#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp pm.o, in source: the station's power save. Open while associated, it tells the
// access point with a null frame that the station sleeps, closes the RF until shortly before the
// next beacon (modem sleep, a timer wakes it) or the next DTIM (light sleep, the RTC wakes it),
// reads the beacon's TIM and stays awake with a second null frame while frames are buffered.
#ifndef NONOSDK22x_190703
#error "esp8266PpPm replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp8266PpTypes.hpp"

extern "C" {
#include <ets_sys.h>
#include <spi_flash.h>

extern ETSTimer check_timeouts_timer;
extern ETSTimer* timer_list;
extern uint8_t timer2_ms_flag;
extern uint32_t WdevTimOffSet;
extern uint32_t rf_cal_sec;
extern uint8_t* phy_rx_gain_dc_table;
extern uint8_t pend_flag_periodic_cal;
extern uint8_t pend_flag_noise_check;
extern uint16_t lwip_timer_interval;
extern uint8_t idle_timer_reopen_flag;
extern uint16_t sleep_start_wait_time;
extern uint8_t g_ic[];
extern void (**g_phyFuns)(uint32_t block, uint32_t host, uint32_t reg, uint32_t value);

void ets_set_idle_cb(void (*callback)(void* argument), void* argument);
int ets_memcmp(const void* left, const void* right, size_t length);
void ets_bzero(void* pointer, size_t length);
void* pvPortZalloc(size_t size, const char* file, int line);
uint32_t gpio_input_get();
void reset_noise_timer(uint16_t interval);
void periodic_cal_top(int a);
void noise_check_loop(int a, int b);
void clockgate_watchdog(int enable);
void pp_soft_wdt_restart();
void pp_soft_wdt_stop();
void pp_disable_idle_timer();
void pp_enable_idle_timer();
void pp_try_enable_idle_timer();
void ppProcessWaitQ();
int ppCheckTxIdle(int interface);
int ppTxPkt(EsfBuf* buffer);
int ppRegisterTxCallback(void (*callback)(EsfBuf* buffer), int id);
void* ieee80211_getmgtframe(uint8_t** body, int headroom, int length);
void ieee80211_send_setup(uint8_t* vif, EsfBuf* buffer, uint8_t type, int tid, const uint8_t* sa, const uint8_t* da, const uint8_t* bssid);
uint8_t* ic_get_addr(int interface);
Trc* rc_get_trc(uint32_t interface, const uint8_t* node);
Trc* rc_get_sta_trc(uint32_t interface);
uint8_t rc_get_mask();
uint32_t fpm_is_open();
void fpm_close();
void pm_wakeup_init(uint32_t mode, uint32_t again);
uint8_t pm_goto_sleep(uint32_t mode);
void pm_wait4wakeup(uint32_t mode);
void pm_wakeup_opt(uint32_t options, uint32_t level);
void pm_set_sleep_mode(uint32_t mode);
void pm_set_sleep_cycles(uint32_t low, uint32_t high);
void pm_rtc_clock_cali(void* state);
uint32_t pm_rtc2usec(uint32_t ticks, uint32_t period);
uint64_t pm_usec2rtc_64(uint64_t microseconds, uint32_t calibration);

void pm_set_gpio_wakeup_pin(uint32_t pin, uint32_t type);
void pm_clear_gpio_wakeup_pin();
uint32_t pm_is_gpio_int_trig(uint32_t input, uint32_t pins, uint32_t levels);
uint32_t pm_rtc_clock_cali_proc();
uint32_t pm_get_ck170_period();
void pm_set_sleep_time(uint32_t microseconds);
uint32_t pm_rf_is_closed();
void pm_set_sleep_type_from_upper(uint8_t type);
uint8_t pm_get_sleep_type();
void uart_tx_flush();
void pm_suspend();
void pm_shutdown();
void pm_reset_idle_sleep();
void pm_idle_sleep(void* argument);
void pm_open(int32_t interface);
void pm_onBcnRx(EsfBuf* buffer, const uint8_t* body, const uint8_t* end);
void StopLightSleepSetFunc(int (*callback)());
void LightSleepWakedCbSetFunc(void (*callback)());
void pm_incr_active_cnt();
void pm_disable_active_timer();
void pm_enable_active_timer();
void pm_keep_active_disable();
void pm_keep_active_enable();
void pm_enable_gpio_wakeup();
void pm_attach();
void pm_send_nullfunc(uint32_t sleeping, uint32_t watched);
int pm_is_waked();
int pm_is_open();
void pm_scan_lock();
void pm_try_scan_unlock();
void pm_force_scan_unlock();
uint32_t pm_scan_unlocked();
uint8_t pm_allow_tx(uint32_t interface);
int pm_assoc_parse(const uint8_t* response);
void pm_set_addr(uint32_t interface, const uint8_t* node);
uint8_t pm_sleep_for(const uint8_t* node);
void pm_post(int event);
uint32_t pm_get_idle_wait_time();
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

// The power save state. The SDK's layout, as pm_rtc_clock_cali keeps its calibration at 4. No
// member initialisers: it lives in .bss, zeroed before any code runs.
// cppcheck-suppress-begin uninitMemberVarNoCtor
struct Pmc {
  uint32_t reserved;
  uint32_t period;
  uint32_t openedAt;
  uint32_t slept;
  uint32_t nextTbtt;
  uint32_t nextDtim;
  uint32_t lastTbtt;
  uint32_t rtcAtSleep;
  uint32_t clockAtSleep;
  uint32_t frc2AtSleep;
  uint16_t beaconLead;
  uint8_t multicast;
  uint8_t unicast;
  uint32_t interval;
  uint32_t flags;
  uint8_t idleSleep;
  uint8_t attached;
  uint8_t nullOut;
  uint8_t sleepNullOut;
  uint8_t wakeNullOut;
  uint8_t nullDeferred;
  uint8_t keepActive;
  uint8_t reserved3;
  uint32_t activeCount;
  uint8_t dtimPeriod;
  uint8_t quietBeacons;
  uint8_t interface;
  uint8_t bssid[6];
  uint8_t reserved4;
  uint16_t aid;
  uint32_t wakeMargin;
  uint32_t beaconWait;
  ETSTimer beaconTimer;
  ETSTimer wakingTimer;
  ETSTimer nullTimer;
  ETSTimer reserved5;
  ETSTimer idleTimer;
  ETSTimer activeTimer;
  ETSTimer modemTimer;
  uint8_t sleepResult;
  uint8_t cpu160;
  uint8_t type;
  uint8_t upperType;
  uint8_t enabled;
  uint8_t reserved6;
  uint16_t waits;
  uint16_t beacons;
  uint8_t reserved7[14];
  uint32_t gpioLevels;
  uint32_t gpioPins;
  uint8_t* gainTable;
  uint8_t unicastSeen;
  uint8_t idleChecked;
  uint8_t reserved8[2];
  int (*stopLightSleep)();
  void (*lightSleepWoken)();
  ETSEvent queue[3];
  uint8_t reserved9[8];
  uint8_t posted[3];
  uint8_t reserved10;
  uint8_t calibrated;
  uint8_t beaconRun;
  uint8_t unicastRun;
  uint8_t waitRun;
  uint8_t sleepNullTries;
  uint8_t wakeNullTries;
};
// cppcheck-suppress-end uninitMemberVarNoCtor

static_assert(offsetof(Pmc, flags) == 48U && offsetof(Pmc, interface) == 66U && offsetof(Pmc, aid) == 74U, "the SDK's pmc layout");
static_assert(offsetof(Pmc, beaconTimer) == 84U && offsetof(Pmc, modemTimer) == 204U && offsetof(Pmc, sleepResult) == 224U, "the SDK's pmc layout");
static_assert(offsetof(Pmc, gpioLevels) == 248U && offsetof(Pmc, stopLightSleep) == 264U && offsetof(Pmc, queue) == 272U, "the SDK's pmc layout");
static_assert(offsetof(Pmc, posted) == 304U && offsetof(Pmc, wakeNullTries) == 313U, "the SDK's pmc layout");

extern "C" {
Pmc pmc;
}

namespace {

  enum : uint8_t { typeNone = 0U,
                   typeLight = 1U,
                   typeModem = 2U,
  };

  // The state in flags: idle, the sleep null frame out, the idle callback armed, the RF closed,
  // waiting for the beacon, woken, the wake null frame out and awake.
  enum : uint8_t { stateIdle = 0U,
                   stateSleepNull = 1U,
                   stateArmed = 2U,
                   stateAsleep = 3U,
                   stateBeacon = 4U,
                   stateWoken = 5U,
                   stateWakeNull = 6U,
                   stateAwake = 7U,
  };

  // The wake causes woke() takes: the RF opened again, a GPIO, the modem sleep timer and the RTC.
  enum : uint8_t { causeRf = 2U,
                   causeGpio = 4U,
                   causeTimer = 8U,
                   causeRtc = 16U,
  };

  // Sleeps follow the beacons; three wake options for pm_wakeup_opt; GPIO wakeup is enabled.
  constexpr uint32_t flagBeacons = 1U << 0U;
  constexpr uint32_t flagWakeOption16 = 1U << 1U;
  constexpr uint32_t flagWakeTimer = 1U << 2U;
  constexpr uint32_t flagWakeLevel = 1U << 3U;
  constexpr uint32_t flagGpioWakeup = 1U << 5U;
  constexpr uint32_t flagsReserved = 7U << 6U;
  constexpr uint32_t stateShift = 9U;
  constexpr uint32_t stateMask = 7U << stateShift;
  // The access point acknowledged the sleep null frame; open; waking after an RTC wake; scanning.
  constexpr uint32_t flagPowerSave = 1U << 12U;
  constexpr uint32_t flagOpen = 1U << 13U;
  constexpr uint32_t flagWaking = 1U << 14U;
  constexpr uint32_t flagScanning = 1U << 15U;
  // Two bytes of flags: a beacon was seen since opening, and the last wake cause.
  constexpr uint32_t seenShift = 16U;
  constexpr uint32_t causeShift = 24U;

  constexpr uint32_t defaultMargin = 3000U;
  constexpr uint32_t defaultBeaconWait = 9000U;
  constexpr uint16_t defaultBeaconLead = 2500U;
  constexpr uint32_t defaultInterval = 102400U;
  constexpr uint32_t gainTableLength = 500U;
  constexpr uint32_t gainTableOffset = 128U;
  constexpr uint32_t checkTimeoutsMs = 25U;
  constexpr uint32_t checkTimeoutsSleepMs = 3000U;
  constexpr uint32_t nullTimeoutMs = 55U;
  constexpr uint32_t activeMs = 10000U;
  constexpr uint32_t idleSleepMs = 500U;
  // A null frame leaves on access category 0 with the queue's PHY setting, and its transmit
  // callbacks are 5 and 6.
  constexpr uint32_t infoAcMask = 7U << 20U;
  constexpr uint32_t infoPhyMask = 0xfU;
  constexpr uint32_t infoPhy = 6U;
  constexpr uint32_t frameData = 1U << 9U;
  constexpr uint32_t frameInterface = 1U << 1U;
  constexpr int sleepNullCallback = 5;
  constexpr int wakeNullCallback = 6;
  constexpr uint8_t typeNullData = 0x48U;
  constexpr uint8_t fcPowerManagement = 0x10U;
  constexpr uint8_t timElement = 5U;
  constexpr uint8_t pmTaskPriority = 20U;

  // The RTC counter, the RTC wake cause and GPIO cause, the MAC clock, the CPU clock and FRC2's
  // load, count and alarm.
  constexpr uint32_t rtcCounter = 0x6000071cU;
  constexpr uint32_t rtcCause = 0x60000728U;
  constexpr uint32_t rtcGpioCause = 0x60000718U;
  constexpr uint32_t macClock = 0x3ff20c00U;
  constexpr uint32_t cpuClock = 0x3ff00014U;
  constexpr uint32_t frc2Load = 0x60000620U;
  constexpr uint32_t frc2Count = 0x60000624U;
  constexpr uint32_t frc2Alarm = 0x60000630U;

  alignas(4) const char sourceFile[] PROGMEM = "pm.c";
  alignas(4) const char disableText[] PROGMEM = "sleep disable";
  alignas(4) const char enableText[] PROGMEM = "sleep enable";
  alignas(4) const char typeText[] PROGMEM = ",type: %d";
  alignas(4) const char newlineText[] PROGMEM = "\n";
  alignas(4) const char wakeupText[] PROGMEM = "pm wakeup st: %d, cause: %d\n";
  alignas(4) const char sleepClosedText[] PROGMEM = "rf close,nulldata_ture";
  alignas(4) const char wakeClosedText[] PROGMEM = "rf close,nulldata_false";
  alignas(4) const char closeText[] PROGMEM = "pm close %d\n";
  alignas(4) const char allocText[] PROGMEM = "pm_err,flash_tmp alloc fail\n";
  alignas(4) const char readText[] PROGMEM = "pm_flash_read err\n";
  alignas(4) const char openText[] PROGMEM = "pm open,type:%d %d\n";
  alignas(4) const char noTimText[] PROGMEM = "noTIM!!\n";
  alignas(4) const char listText[] PROGMEM = "list_null\n";
  alignas(4) const char lockText[] PROGMEM = "sl\n";
  alignas(4) const char unlockText[] PROGMEM = "usl\n";
  // ets_printf reads these from RAM.
  const char assertFormat[] = "%s %u\n";
  const char assertName[] = "pm";

  // Light sleep or modem sleep, as the idle callback chose.
  uint8_t sleepMode = typeModem;

  volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  uint32_t state() { return (pmc.flags & stateMask) >> stateShift; }

  void setState(uint32_t next) { pmc.flags = (pmc.flags & ~stateMask) | (next << stateShift); }

  uint32_t seenBeacon() { return (pmc.flags >> seenShift) & 0xffU; }

  void setSeenBeacon(uint32_t seen) { pmc.flags = (pmc.flags & ~(0xffU << seenShift)) | (seen << seenShift); }

  uint32_t lastCause() { return pmc.flags >> causeShift; }

  // Awake again, or idle once closed.
  void setAwake() { setState((pmc.flags & flagOpen) != 0U ? stateAwake : stateIdle); }

  [[noreturn]] void halt(uint32_t line) {
    ets_printf(assertFormat, assertName, line);
    while(true) {}
  }

  void rearm(ETSTimer* timer, uint32_t ms) {
    ets_timer_disarm(timer);
    ets_timer_arm_new(timer, static_cast<int>(ms), 0, 1);
  }

  void armCheckTimeouts(uint32_t ms) {
    ets_timer_disarm(&check_timeouts_timer);
    lwip_timer_interval = static_cast<uint16_t>(ms);
    ets_timer_arm_new(&check_timeouts_timer, static_cast<int>(ms), 1, 1);
  }

  // The FRC2 ticks of microseconds: 5 per microsecond, or 5/16 with the millisecond timer.
  uint32_t frc2Ticks(uint32_t microseconds) {
    const uint32_t ticks = microseconds * 5U;
    return timer2_ms_flag != 0U ? (ticks * 2U) >> 5U : ticks;
  }

  uint32_t rtcTicks(uint32_t microseconds) { return static_cast<uint32_t>(pm_usec2rtc_64(microseconds, pmc.period)); }

  // The RTC wake options of the flags, and the sleep's length in RTC cycles when it follows the
  // beacons.
  void setWakeOptions(uint32_t cycles) {
    uint32_t options = 0U;
    if((pmc.flags & flagBeacons) != 0U) {
      pm_set_sleep_cycles(cycles, 0U);
      options = 8U;
    }
    const uint32_t flags = pmc.flags;
    if((flags & flagWakeOption16) != 0U) { options |= 16U; }
    if((flags & flagWakeTimer) != 0U) { options |= 4U; }
    pm_wakeup_opt(options, (flags & flagWakeLevel) != 0U ? 1U : 0U);
  }

  // The RF and PHY woken from either sleep, and the calibrations that fell due meanwhile run.
  void wakeRadio() {
    if(phy_rx_gain_dc_table == nullptr) { halt(314U); }
    if(sleepMode == typeLight) {
      if(pmc.sleepResult < 2U) {
        pm_wakeup_init(2U, 0U);
        pmc.sleepResult = 2U;
      } else {
        pm_wakeup_init(2U, 1U);
      }
      ets_intr_unlock();
      clockgate_watchdog(0);
      pp_soft_wdt_restart();
      if(pmc.cpu160 == 1U) {
        reg(cpuClock) = reg(cpuClock) | 1U;
        ets_update_cpu_frequency(160);
      }
    } else if(sleepMode == typeModem) {
      clockgate_watchdog(1);
      pm_wakeup_init(8U, 0U);
      clockgate_watchdog(0);
    }
    if(pend_flag_periodic_cal == 1U) {
      pend_flag_periodic_cal = 0U;
      periodic_cal_top(0);
    }
    if(pend_flag_noise_check == 1U) {
      pend_flag_noise_check = 0U;
      noise_check_loop(1, 1);
    }
  }

  // The time to the next DTIM while it is due within a DTIM period and further than the margin
  // and the beacon lead; 0 otherwise, or before the first beacon.
  uint32_t untilDtim() {
    if(seenBeacon() == 0U) { return 0U; }
    const uint32_t ahead = pmc.nextDtim - reg(macClock);
    if(pmc.interval * pmc.dtimPeriod < ahead) { return 0U; }
    if(pmc.beaconLead + pmc.wakeMargin >= ahead) { return 0U; }
    return ahead;
  }

  // Light sleep for microseconds less the wake margin, interrupts locked; 1 when that is too
  // short to be worth it.
  uint32_t lightSleep(uint32_t microseconds) {
    pm_get_ck170_period();
    const uint32_t shortest = rtcTicks(microseconds - pmc.wakeMargin);
    const uint32_t start = reg(macClock);
    if(shortest <= 300U) {
      ets_intr_unlock();
      return 1U;
    }
    pmc.cpu160 = (reg(cpuClock) & 1U) != 0U ? 1U : 0U;
    if(pmc.cpu160 == 1U) {
      reg(cpuClock) = reg(cpuClock) & ~1U;
      ets_update_cpu_frequency(80);
    }
    pp_soft_wdt_stop();
    clockgate_watchdog(1);
    pm_set_sleep_mode(2U);
    pm_rtc_clock_cali_proc();
    const uint32_t ticks = rtcTicks(microseconds - pmc.wakeMargin);
    const uint32_t spent = rtcTicks(reg(macClock) - start);
    ets_intr_lock();
    if(spent + 1000U >= ticks - 300U) {
      wakeRadio();
      return 1U;
    }
    setWakeOptions(ticks - spent - 300U);
    if(state() != stateArmed && (pmc.flags & flagBeacons) != 0U) { halt(288U); }
    pmc.flags = ((pmc.flags & ~stateMask) | (static_cast<uint32_t>(stateAsleep) << stateShift)) & ~flagsReserved;
    pmc.rtcAtSleep = reg(rtcCounter);
    pmc.clockAtSleep = reg(macClock);
    pmc.frc2AtSleep = reg(frc2Count);
    pmc.sleepResult = 2U;
    pmc.sleepResult = pm_goto_sleep(2U);
    if(pmc.sleepResult == 0U) { pm_wait4wakeup(2U); }
    return 0U;
  }

  // Modem sleep with the RF off until a timer wakes it; 1 when too short to be worth it.
  uint32_t modemSleep(uint32_t microseconds) {
    const uint32_t asked = microseconds - pmc.wakeMargin;
    const uint32_t start = reg(macClock);
    if(asked <= 50U) { return 1U; }
    clockgate_watchdog(1);
    pm_set_sleep_mode(8U);
    clockgate_watchdog(0);
    const uint32_t spent = reg(macClock) - start;
    if(spent + 6100U >= asked - 50U) {
      wakeRadio();
      return 1U;
    }
    rearm(&pmc.modemTimer, (asked - spent - 50U) / 1000U);
    if(state() != stateArmed && (pmc.flags & flagBeacons) != 0U) { halt(576U); }
    setState(stateAsleep);
    return 0U;
  }

  // Woken by cause: the timers that follow it armed, then woken or idle once closed.
  void woke(uint32_t cause, uint32_t line, bool report) {
    wakeRadio();
    if(cause == causeTimer) {
      rearm(&pmc.beaconTimer, pmc.beaconWait / 1000U);
    } else if(cause == causeRtc && (pmc.flags & flagOpen) != 0U) {
      ets_timer_disarm(&pmc.wakingTimer);
      pmc.flags |= flagWaking;
      ets_timer_arm_new(&pmc.wakingTimer, 10, 0, 1);
    }
    if(state() != stateAsleep) {
      if(report) { sdkPrintf(wakeupText, state(), cause); }
      if(state() != stateAsleep) { halt(line); }
    }
    pmc.flags = (pmc.flags & ~stateMask) | ((pmc.flags & flagOpen) != 0U ? static_cast<uint32_t>(stateWoken) << stateShift : 0U);
    pmc.flags = (pmc.flags & ~(0xffU << causeShift)) | (cause << causeShift);
  }

  void wokeFromModemSleep(uint32_t cause) { woke(cause, 629U, true); }

  void modemTimerFired(void* /*argument*/) {
    if(sleepMode == typeModem) { wokeFromModemSleep(causeTimer); }
  }

  void idle(void* argument);

  void armIdle() {
    ets_set_idle_cb(idle, &pmc);
    setState(stateArmed);
  }

  // Waits for the next beacon: the TBTTs that passed skipped, and the beacon timer armed to fire
  // the wait ahead of it less the margin; 105 ms before the first beacon.
  void awaitBeacon() {
    const uint32_t now = reg(macClock);
    setState(stateBeacon);
    if(seenBeacon() == 0U) {
      ets_timer_disarm(&pmc.wakingTimer);
      rearm(&pmc.beaconTimer, 105U);
      return;
    }
    uint32_t interval = pmc.interval;
    uint32_t next = pmc.nextTbtt;
    uint32_t dtimAt = pmc.nextDtim;
    if(next - now > interval) {
      uint32_t dtim = pmc.dtimPeriod;
      uint32_t passed = 0U;
      uint32_t ahead = 0U;
      do {
        passed++;
        pmc.lastTbtt = next;
        const uint32_t span = dtim * interval;
        next += interval;
        pmc.nextTbtt = next;
        if(span < dtimAt - next) {
          dtimAt += span;
          pmc.nextDtim = dtimAt;
        }
        ahead = next - now;
        if(passed == 100U) {
          if(interval == 0U) { interval = defaultInterval; }
          pmc.interval = interval;
          if(dtim == 0U) { dtim = 1U; }
          pmc.dtimPeriod = static_cast<uint8_t>(dtim);
        }
      } while(interval < ahead);
    }
    ets_timer_disarm(&pmc.wakingTimer);
    rearm(&pmc.beaconTimer, (pmc.beaconWait + (pmc.nextTbtt - now) - pmc.wakeMargin) / 1000U);
  }

  // The null frame that tells the access point the station sleeps, unless the RF is closed.
  void sendSleepNull() {
    if(pm_rf_is_closed() != 0U) {
      sdkPrintf(sleepClosedText);
      return;
    }
    pm_send_nullfunc(1U, 1U);
    setState(stateSleepNull);
  }

  // The null frame that tells the access point the station is awake, unless the RF is closed.
  void sendWakeNull() {
    if(pm_rf_is_closed() != 0U) {
      sdkPrintf(wakeClosedText);
      return;
    }
    pm_send_nullfunc(0U, 1U);
    setState(stateWakeNull);
  }

  // Stops sleeping: awake again, after the wake null frame when the access point holds frames.
  void stopSleeping() {
    ets_set_idle_cb(nullptr, nullptr);
    pmc.flags &= ~flagWaking;
    ets_timer_disarm(&pmc.beaconTimer);
    ets_timer_disarm(&pmc.wakingTimer);
    if((pmc.flags & flagPowerSave) != 0U || pmc.sleepNullOut != 0U) {
      sendWakeNull();
      return;
    }
    pmc.nullDeferred = 0U;
    setAwake();
    ppProcessWaitQ();
  }

  // The clocks moved on by microseconds slept.
  void advanceClocks(uint32_t microseconds) {
    WdevTimOffSet += microseconds;
    pmc.slept += microseconds;
    pmc.nextTbtt -= microseconds;
    pmc.nextDtim -= microseconds;
    pmc.lastTbtt -= microseconds;
    pmc.openedAt -= microseconds;
  }

  void wokeFromLightSleep(uint32_t cause) { woke(cause, 1280U, false); }

  // The wake cause the RTC reports after light sleep.
  uint32_t lightSleepCause() {
    const uint32_t raw = reg(rtcCause);
    if((raw & 3U) == 0U) { halt(1431U); }
    uint32_t cause = 0U;
    if((raw & 1U) != 0U) {
      cause = (reg(rtcGpioCause) >> 8U) & 0x3fU;
    } else if((raw & 2U) != 0U) {
      cause = causeRf;
    }
    if((cause & causeGpio) != 0U) { cause = causeGpio; }
    if((cause & (cause - 1U)) != 0U) { cause = causeRtc; }
    if(pmc.sleepResult == 1U) { cause = causeRf; }
    return cause;
  }

  // Light sleep keeps on only while no software timer falls due before it would end and no
  // wakeup GPIO is at its level.
  uint8_t chooseMode(uint32_t microseconds) {
    uint8_t mode = typeModem;
    if(timer_list == nullptr) {
      sdkPrintf(listText);
      mode = typeLight;
    } else if(timer_list->timer_expire >= reg(frc2Count) + frc2Ticks(microseconds)) {
      mode = typeLight;
    }
    sleepMode = mode;
    if(pm_is_gpio_int_trig(gpio_input_get(), pmc.gpioPins, pmc.gpioLevels) == 1U) { sleepMode = typeModem; }
    return sleepMode;
  }

  // Back from a light sleep: the clocks moved on by the time slept, unless the sleep was cut
  // short, and the wake handled.
  void lightSleepEnded() {
    if(pmc.sleepResult == 0U) {
      const uint32_t slept = pm_rtc2usec(reg(rtcCounter) - pmc.rtcAtSleep, pmc.period);
      const uint32_t advance = slept + pmc.clockAtSleep - reg(macClock);
      advanceClocks(advance);
      reg(frc2Load) = pmc.frc2AtSleep + frc2Ticks(advance);
    }
    wokeFromLightSleep(lightSleepCause());
    if(pmc.lightSleepWoken != nullptr) { pmc.lightSleepWoken(); }
  }

  // Sleeps light or modem, as the type and the application allow; waits for the beacon instead
  // when the sleep cannot start.
  void sleepFor(uint32_t microseconds) {
    if(pmc.type == typeLight) {
      chooseMode(microseconds);
    } else {
      sleepMode = typeModem;
    }
    if(pmc.stopLightSleep != nullptr && pmc.stopLightSleep() == 1) { sleepMode = typeModem; }
    uint32_t failed = 0U;
    if(sleepMode == typeLight) {
      failed = lightSleep(microseconds);
    } else if(sleepMode == typeModem) {
      failed = modemSleep(microseconds);
    }
    if(failed != 0U) {
      awaitBeacon();
    } else if(sleepMode == typeLight) {
      lightSleepEnded();
    }
  }

  // Idle callback: sleeps until the next DTIM, or for a second, once nothing is to be sent.
  void idle(void* /*argument*/) {
    ets_intr_unlock();
    const uint32_t flags = pmc.flags;
    const bool ready = state() == stateArmed && (flags & flagPowerSave) != 0U && pmc.nullOut == 0U;
    if(!ready && (flags & flagOpen) != 0U) { halt(1310U); }
    if((flags & (flagWaking | flagScanning)) == 0U && ppCheckTxIdle(1) != 1) {
      uint32_t microseconds = (pmc.flags & flagBeacons) != 0U ? 0U : 1000000U;
      bool sleep = true;
      if((pmc.flags & flagBeacons) != 0U) {
        microseconds = untilDtim();
        sleep = microseconds != 0U;
      }
      if(!sleep) {
        awaitBeacon();
      } else {
        sleepFor(microseconds);
      }
      ets_set_idle_cb(nullptr, nullptr);
    }
    ets_intr_lock();
    reg(frc2Alarm) = reg(frc2Count) + (timer2_ms_flag != 0U ? 80U : 0x500U);
  }

  // The wake null frame done: awake again, or idle once closed.
  void wakeNullDone() {
    if(state() != stateWakeNull) { return; }
    setAwake();
    ppProcessWaitQ();
  }

  // The sleep null frame acknowledged: sleep until the next DTIM, or wait for the beacon.
  void sleepNullDone() {
    if(state() != stateSleepNull) { halt(1522U); }
    if((pmc.flags & flagOpen) == 0U) { halt(1513U); }
    if(untilDtim() != 0U) {
      armIdle();
    } else {
      ets_set_idle_cb(nullptr, nullptr);
      awaitBeacon();
    }
  }

  // Transmit callback of the sleep null frame: acknowledged, sleep; lost, send it again while the
  // DTIM is far enough.
  void sleepNullSent(EsfBuf* buffer) {  // cppcheck-suppress constParameterCallback ; the transmit callback type's
    ets_timer_disarm(&pmc.nullTimer);
    if(state() == stateIdle) { return; }
    pmc.sleepNullOut = 0U;
    pmc.nullOut = 0U;
    if(reinterpret_cast<const TxControl*>(buffer->control)->status == 1U) {
      pmc.sleepNullTries = 0U;
      pmc.flags |= flagPowerSave;
      const uint8_t deferred = pmc.nullDeferred;
      pmc.nullDeferred = 0U;
      if(deferred == 2U) {
        sendWakeNull();
      } else {
        sleepNullDone();
      }
      return;
    }
    if(pmc.nullDeferred == 2U) {
      pmc.nullDeferred = 0U;
      sendWakeNull();
      return;
    }
    if((pmc.flags & flagOpen) == 0U) {
      pmc.nullDeferred = 0U;
    } else if((pmc.flags & flagScanning) != 0U) {
      pmc.nullDeferred = 1U;
    } else if(untilDtim() < 14000U) {
      pmc.nullDeferred = 0U;
      awaitBeacon();
    } else {
      const uint8_t tries = pmc.sleepNullTries;
      pmc.sleepNullTries = tries > 14U ? 14U : static_cast<uint8_t>(tries + 1U);
      pm_send_nullfunc(1U, 1U);
    }
  }

  // Transmit callback of the wake null frame: acknowledged, or given up after 16 tries, awake;
  // lost, send it again while the access point is still known.
  void wakeNullSent(EsfBuf* buffer) {
    ets_timer_disarm(&pmc.nullTimer);
    if(state() == stateIdle) { return; }
    pmc.wakeNullOut = 0U;
    pmc.nullOut = 0U;
    TxControl* const control = reinterpret_cast<TxControl*>(buffer->control);
    if(pmc.wakeNullTries >= 16U) { control->status = 1U; }
    if(control->status == 1U) {
      pmc.wakeNullTries = 0U;
      pmc.flags &= ~flagPowerSave;
      const bool sleepDeferred = pmc.nullDeferred == 1U && (pmc.flags & flagOpen) != 0U;
      pmc.nullDeferred = 0U;
      if(!sleepDeferred) { wakeNullDone(); }
      return;
    }
    if(pmc.nullDeferred == 1U) {
      pmc.nullDeferred = 0U;
      return;
    }
    if((pmc.flags & flagScanning) != 0U) {
      pmc.nullDeferred = 2U;
      return;
    }
    if(rc_get_trc(pmc.interface, pmc.bssid) == nullptr) {
      pmc.nullDeferred = 0U;
      wakeNullDone();
      return;
    }
    pmc.wakeNullTries++;
    pm_send_nullfunc(0U, 1U);
  }

  // A beacon awaited: the wait margins follow how many beacons each wait catches, then sleep
  // again or stop when beacons are being missed.
  void beaconAwaited(uint32_t closing) {
    const uint16_t waits = static_cast<uint16_t>(pmc.waits + 1U);
    pmc.waits = waits;
    if(waits != 0U) {  // cppcheck-suppress knownConditionTrueFalse ; zero once the count wraps
      const uint32_t caught = static_cast<uint16_t>(pmc.beacons / waits);
      if(caught <= 10U) {
        if(pmc.wakeMargin <= 3900U) { pmc.wakeMargin += 100U; }
        if(pmc.beaconWait <= 11700U) { pmc.beaconWait += 300U; }
      }
      if(caught > 29U) {
        if(pmc.wakeMargin > 3099U) { pmc.wakeMargin -= 100U; }
        if(pmc.beaconWait > 4299U) { pmc.beaconWait -= 300U; }
      }
    }
    pmc.beacons = 0U;
    if(waits < 2U) {
      awaitBeacon();
    } else if(closing != 0U) {
      stopSleeping();
    }
  }

  // The beacon timer: no beacon came while waiting for one.
  void beaconTimerFired(void* /*argument*/) {
    const uint32_t current = state();
    const bool woken = current == stateWoken && lastCause() == causeTimer;
    if(!woken && current != stateBeacon) { return; }
    beaconAwaited(1U);
  }

  // The waking timer: woken by the RTC, sleep again once in power save.
  void wakingTimerFired(void* /*argument*/) {
    pmc.flags &= ~flagWaking;
    if(sleepMode == typeModem) { sendWakeNull(); }
    if(sleepMode != typeLight) { return; }
    if(state() != stateWoken) { halt(1743U); }
    if((pmc.flags & flagPowerSave) == 0U) { return; }
    if(pmc.nullOut != 0U) { halt(1765U); }
    if(untilDtim() != 0U) {
      armIdle();
    } else {
      ets_set_idle_cb(nullptr, nullptr);
      awaitBeacon();
    }
  }

  void nullTimerFired(void* /*argument*/) { rearm(&pmc.nullTimer, nullTimeoutMs); }

  // The keep-active timer: while kept active, sleep again once nothing marked activity.
  void activeTimerFired(void* /*argument*/) {
    if(pmc.keepActive != 1U) { return; }
    pm_disable_active_timer();
    if(pmc.activeCount != 0U) {
      pmc.activeCount = 0U;
    } else if((pmc.flags & flagOpen) != 0U && pmc.type != typeNone) {
      pm_post(1);
    } else {
      pm_send_nullfunc(0U, 0U);
    }
    if(pmc.keepActive == 1U) { pm_enable_active_timer(); }
  }

  void unlockScan() {
    pmc.flags &= ~flagScanning;
    if((pmc.flags & flagOpen) == 0U || pmc.nullOut != 0U) { return; }
    const uint8_t deferred = pmc.nullDeferred;
    if(deferred == 1U) {
      pmc.nullDeferred = 0U;
      if(state() != stateSleepNull) { halt(2091U); }
      pm_send_nullfunc(1U, 1U);
    } else if(deferred == 2U) {
      pmc.nullDeferred = 0U;
      if(state() != stateWakeNull) { halt(2098U); }
      pm_send_nullfunc(0U, 1U);
    } else if(pm_is_waked() != 0) {
      pp_disable_idle_timer();
      pp_enable_idle_timer();
    }
  }

  // The power save task: 0 sleep once idle, 1 stop sleeping, 2 restart the idle sleep timer.
  void task(ETSEvent* event) {  // cppcheck-suppress constParameterCallback ; the task type's
    const uint32_t signal = event->sig;
    if(signal == 0U) {
      pmc.posted[signal]--;
      if(ppCheckTxIdle(1) != 0 || pm_is_waked() == 0 || pmc.enabled != 1U) { return; }
      pmc.idleChecked = 1U;
      sendSleepNull();
    } else if(signal == 1U) {
      pmc.posted[signal]--;
      if((pmc.flags & flagOpen) == 0U || state() == stateAwake || state() == stateWakeNull) { return; }
      if(sleepMode == typeModem) {
        ets_timer_disarm(&pmc.modemTimer);
        if(pm_rf_is_closed() != 0U) { wokeFromModemSleep(causeRf); }
      }
      stopSleeping();
    } else if(signal == 2U) {
      ets_intr_lock();
      pmc.posted[signal]--;
      ets_intr_unlock();
      pm_reset_idle_sleep();
    }
  }

  // The beacon's TIM element, nullptr without one; false when an element runs past the end.
  bool findTim(const uint8_t* body, const uint8_t* end, const uint8_t*& tim) {
    tim = nullptr;
    for(const uint8_t* element = body + 12; end - element >= 2; element += element[1] + 2) {
      if(end - element < element[1] + 2) { return false; }
      if(element[0] == timElement) { tim = element; }
    }
    return true;
  }

  // Whether the TIM announces group frames or frames for the station's AID; the latter is noted
  // when it comes between arming the idle callback and the wake null frame.
  bool timBuffered(const uint8_t* tim) {
    const uint32_t aid = pmc.aid & 0x3fffU;
    const uint32_t first = tim[4] & 0xfeU;
    const uint32_t last = (tim[1] + first - 4U) & 0xffU;
    const uint8_t multicast = tim[4] & 1U;
    uint8_t unicast = 1U;
    if(aid != 0U) {
      const uint32_t byte = (aid >> 3U) & 0x7ffU;
      if(byte < first || last < byte || ((static_cast<uint32_t>(tim[5 + byte - first]) >> (aid & 7U)) & 1U) == 0U) { unicast = 0U; }
    }
    pmc.multicast = multicast;
    pmc.unicast = unicast;
    if(unicast != 0U && state() >= stateArmed && state() < stateWakeNull) { pmc.unicastSeen = 1U; }
    return multicast != 0U || unicast != 0U;
  }

  // Counts beacons in runs of up to 15 (fewer for a short DTIM period). At a run's end, unicast
  // traffic in two runs in a row sets the idle wait to 1300, else an idle check in the run sets
  // it to pm_get_idle_wait_time().
  void countBeaconRuns(uint8_t dtimPeriod) {
    const uint8_t limit = dtimPeriod < 4U && dtimPeriod != 0U ? static_cast<uint8_t>(15 / dtimPeriod) : 15U;
    const uint8_t run = static_cast<uint8_t>(pmc.beaconRun + 1U);
    if(run < limit) {
      pmc.beaconRun = run;
    } else {
      pmc.beaconRun = 0U;
      if(pmc.unicastSeen != 0U) {
        const uint8_t unicastRun = static_cast<uint8_t>(pmc.unicastRun + 1U);
        if(unicastRun < 2U) {
          pmc.unicastRun = unicastRun;
        } else {
          pmc.unicastRun = 0U;
          sleep_start_wait_time = 1300U;
        }
      } else {
        pmc.unicastRun = 0U;
        pmc.waitRun = 0U;
        if(pmc.idleChecked != 0U) { sleep_start_wait_time = static_cast<uint16_t>(pm_get_idle_wait_time()); }
      }
      pmc.unicastSeen = 0U;
      pmc.idleChecked = 0U;
    }
  }

  // Counts the beacons in a row without anything buffered, starting over past 16 DTIM periods.
  void countQuietBeacons(bool buffered, uint8_t dtimPeriod) {
    if(buffered) {
      pmc.quietBeacons = 0U;
    } else {
      uint8_t quiet = pmc.quietBeacons;
      if(static_cast<int16_t>(quiet * dtimPeriod) >= 16) {
        quiet = 0U;
        pmc.quietBeacons = 0U;
      }
      pmc.quietBeacons = static_cast<uint8_t>(quiet + 1U);
    }
  }

  // Woken by the timer or a GPIO: stays awake for buffered frames, else sleeps again.
  void beaconWhileWoken(bool buffered) {
    if(buffered) {
      ets_timer_disarm(&pmc.wakingTimer);
      if((pmc.flags & flagPowerSave) != 0U) { sendWakeNull(); }
    } else if(lastCause() == causeTimer || lastCause() == causeGpio) {
      armIdle();
    }
  }

  // What a beacon does in each state: wake up for buffered frames, else go on to sleep.
  void actOnBeacon(bool buffered) {
    switch(state()) {
      case stateIdle:
      case stateAsleep:
        if(buffered) { pm_post(1); }
        break;
      case stateSleepNull:
        if(buffered && ((pmc.flags & flagPowerSave) != 0U || pmc.sleepNullOut != 0U)) { sendWakeNull(); }
        break;
      case stateArmed:
        if(buffered) {
          ets_set_idle_cb(nullptr, nullptr);
          if((pmc.flags & flagPowerSave) != 0U) { sendWakeNull(); }
        }
        break;
      case stateBeacon:
        if(buffered) {
          sendWakeNull();
        } else if((pmc.flags & flagPowerSave) != 0U) {
          armIdle();
        } else {
          sendSleepNull();
        }
        break;
      case stateWoken: beaconWhileWoken(buffered); break;
      case stateAwake:
        if(!buffered && pm_scan_unlocked() != 0U) { pp_try_enable_idle_timer(); }
        break;
      default:
        break;
    }
  }

}  // namespace

extern "C" {

void pm_set_gpio_wakeup_pin(uint32_t pin, uint32_t type) {
  const uint32_t bit = 1U << pin;
  pmc.gpioPins |= bit;
  if(type == 4U) {
    pmc.gpioLevels |= bit;
  } else if(type == 5U) {
    pmc.gpioLevels &= ~bit;
  }
}

void pm_clear_gpio_wakeup_pin() {
  pmc.gpioPins = 0U;
  pmc.gpioLevels = 0U;
}

uint32_t pm_is_gpio_int_trig(uint32_t input, uint32_t pins, uint32_t levels) { return (pins & (input ^ levels)) != 0U ? 1U : 0U; }

uint32_t pm_rtc_clock_cali_proc() {
  pmc.period = 0U;
  g_phyFuns[38](106U, 2U, 8U, 0U);
  pm_rtc_clock_cali(&pmc);
  return pmc.period;
}

uint32_t pm_get_ck170_period() {
  if(pmc.calibrated == 0U) {
    pm_rtc_clock_cali_proc();
    pmc.calibrated = 1U;
  }
  return pmc.period;
}

void pm_set_sleep_time(uint32_t microseconds) { pm_set_sleep_cycles(static_cast<uint32_t>(pm_usec2rtc_64(microseconds, pmc.period)), 0U); }

uint32_t pm_rf_is_closed() { return state() == stateAsleep ? 1U : 0U; }

void pm_set_sleep_type_from_upper(uint8_t type) {
  if(type == typeNone) {
    armCheckTimeouts(checkTimeoutsMs);
    pmc.type = typeNone;
    pmc.enabled = 0U;
    sdkPrintf(disableText);
  } else {
    if(pmc.enabled == 0U) { idle_timer_reopen_flag = 1U; }
    pmc.enabled = 1U;
    sdkPrintf(enableText);
    if(type == typeLight || type == typeModem) {
      if(type != pmc.type) {
        if(type == typeLight) {
          armCheckTimeouts(checkTimeoutsSleepMs);
          reset_noise_timer(checkTimeoutsSleepMs);
        } else {
          armCheckTimeouts(checkTimeoutsMs);
          reset_noise_timer(100U);
        }
        pmc.type = type;
      }
      sdkPrintf(typeText, type);
    } else {
      pmc.upperType = type;
    }
  }
  sdkPrintf(newlineText);
}

uint8_t pm_get_sleep_type() { return pmc.enabled == 1U ? pmc.type : static_cast<uint8_t>(typeNone); }

void uart_tx_flush() {}

void pm_suspend() {}

void pm_shutdown() {
  if((pmc.flags & flagOpen) == 0U) { return; }
  ets_timer_disarm(&pmc.beaconTimer);
  ets_timer_disarm(&pmc.wakingTimer);
  pmc.nullOut = 0U;
  pmc.sleepNullOut = 0U;
  pmc.flags &= ~flagPowerSave;
  if(sleepMode == typeModem && pm_rf_is_closed() != 0U) {
    ets_timer_disarm(&pmc.modemTimer);
    wokeFromModemSleep(causeRf);
  }
  if(state() != stateAwake && state() != stateIdle) { stopSleeping(); }
  sdkPrintf(closeText, state());
  pmc.wakeMargin = defaultMargin;
  pmc.interval = 0U;
  pmc.dtimPeriod = 0U;
  pmc.lastTbtt = 0U;
  pmc.nextTbtt = 0U;
  pmc.nextDtim = 0U;
  pmc.clockAtSleep = 0U;
  pmc.beaconWait = defaultBeaconWait;
  pmc.flags &= ~flagOpen;
  setSeenBeacon(0U);
  pmc.flags &= ~flagsReserved & ~flagBeacons;
  if(state() != stateIdle) {
    setState(stateIdle);
    ppProcessWaitQ();
  }
  if(pmc.gainTable != nullptr) {
    vPortFree(pmc.gainTable, sourceFile, 833);
    pmc.gainTable = nullptr;
    phy_rx_gain_dc_table = nullptr;
  }
}

void pm_reset_idle_sleep() {
  pmc.idleSleep = 0U;
  ets_timer_disarm(&pmc.idleTimer);
  if((pmc.flags & flagOpen) == 0U && rc_get_mask() == 0U) { ets_timer_arm_new(&pmc.idleTimer, static_cast<int>(idleSleepMs), 0, 1); }
}

void pm_idle_sleep(void* /*argument*/) {}

void pm_open(int32_t interface) {
  if((pmc.flags & flagOpen) != 0U) { return; }
  if(fpm_is_open() != 0U) { fpm_close(); }
  if(pmc.gainTable == nullptr) {
    pmc.gainTable = static_cast<uint8_t*>(pvPortZalloc(gainTableLength, sourceFile, 865));
    if(pmc.gainTable == nullptr) {
      sdkPrintf(allocText);
      return;
    }
    if(spi_flash_read(rf_cal_sec * flashchip->sector_size + gainTableOffset, reinterpret_cast<uint32_t*>(pmc.gainTable), gainTableLength) != SPI_FLASH_RESULT_OK) { sdkPrintf(readText); }
    phy_rx_gain_dc_table = pmc.gainTable;
  }
  const Trc* const trc = rc_get_sta_trc(static_cast<uint32_t>(interface));
  if(trc == nullptr) { return; }
  pmc.flags |= flagOpen;
  ets_timer_disarm(&pmc.idleTimer);
  sdkPrintf(openText, pmc.type, state());
  if(state() == stateIdle) {
    pmc.flags |= stateMask;
  } else if(state() != stateWakeNull && (pmc.flags & flagBeacons) != 0U) {
    halt(899U);
  }
  ets_set_idle_cb(nullptr, nullptr);
  pmc.interface = static_cast<uint8_t>(interface);
  pmc.aid = trc->aid;
  memcpy(pmc.bssid, trc->node, sizeof(pmc.bssid));
  pmc.flags |= flagBeacons;
  pmc.openedAt = reg(macClock);
  pmc.slept = 0U;
  pp_disable_idle_timer();
  pp_enable_idle_timer();
}

// A beacon of the access point: the beacon timing taken from it, and from its TIM whether frames
// wait for the station, which decides whether to sleep or stay awake.
// cppcheck-suppress constParameterPointer ; the SDK's prototype
void pm_onBcnRx(EsfBuf* buffer, const uint8_t* body, const uint8_t* end) {
  if(end - body < 12) { return; }
  uint16_t beaconInterval = 0U;
  memcpy(&beaconInterval, body + 8, sizeof(beaconInterval));
  pmc.interval = static_cast<uint32_t>(beaconInterval) << 10U;
  if(pmc.interval == 0U) { halt(982U); }
  const uint8_t* tim = nullptr;
  if(!findTim(body, end, tim)) { return; }
  if(tim == nullptr) {
    sdkPrintf(noTimText);
    return;
  }
  ets_timer_disarm(&pmc.beaconTimer);
  pmc.waits = 0U;
  pmc.beacons++;
  const uint32_t interval = pmc.interval;
  const uint32_t dtimSpan = tim[2] == 0U ? interval * tim[3] : tim[2] * interval;
  uint64_t timestamp = 0U;
  memcpy(&timestamp, body, sizeof(timestamp));
  const uint32_t sinceTbtt = static_cast<uint32_t>(timestamp % interval);
  const uint32_t lastTbtt = buffer->control[1] - sinceTbtt;
  pmc.lastTbtt = lastTbtt;
  pmc.nextDtim = dtimSpan + lastTbtt;
  pmc.nextTbtt = lastTbtt + interval;

  if(seenBeacon() == 0U) { pmc.dtimPeriod = tim[3]; }
  setSeenBeacon(1U);
  const bool buffered = timBuffered(tim);

  countBeaconRuns(tim[3]);
  countQuietBeacons(buffered, tim[3]);

  actOnBeacon(buffered);
}

void StopLightSleepSetFunc(int (*callback)()) { pmc.stopLightSleep = callback; }

void LightSleepWakedCbSetFunc(void (*callback)()) { pmc.lightSleepWoken = callback; }

void pm_incr_active_cnt() {
  const uint32_t count = pmc.activeCount + 1U;
  pmc.activeCount = count != 0U ? count : count + 1U;  // cppcheck-suppress knownConditionTrueFalse ; zero once the count wraps
}

void pm_disable_active_timer() { ets_timer_disarm(&pmc.activeTimer); }

void pm_enable_active_timer() { ets_timer_arm_new(&pmc.activeTimer, static_cast<int>(activeMs), 0, 1); }

void pm_keep_active_disable() {
  pmc.keepActive = 0U;
  pm_disable_active_timer();
  pmc.activeCount = 0U;
}

void pm_keep_active_enable() {
  pmc.keepActive = 1U;
  pm_disable_active_timer();
  pm_enable_active_timer();
}

void pm_enable_gpio_wakeup() { pmc.flags |= flagGpioWakeup; }

void pm_attach() {
  pmc.sleepResult = 2U;
  pmc.flags = ((((pmc.flags | flagWakeTimer) & ~flagBeacons) & ~flagWakeOption16) | flagWakeLevel);
  ets_timer_setfn(&pmc.modemTimer, modemTimerFired, nullptr);
  pmc.type = typeModem;
  pmc.cpu160 = 0U;
  pmc.upperType = 0U;
  pmc.enabled = 1U;
  pmc.activeCount = 0U;
  pmc.keepActive = 0U;
  pmc.beaconLead = defaultBeaconLead;
  pmc.wakeMargin = defaultMargin;
  pmc.beaconWait = defaultBeaconWait;
  pmc.flags &= ~flagGpioWakeup & ~flagOpen;
  setSeenBeacon(0U);
  ppRegisterTxCallback(sleepNullSent, sleepNullCallback);
  ppRegisterTxCallback(wakeNullSent, wakeNullCallback);
  ets_timer_setfn(&pmc.beaconTimer, beaconTimerFired, nullptr);
  ets_timer_setfn(&pmc.wakingTimer, wakingTimerFired, nullptr);
  ets_timer_setfn(&pmc.nullTimer, nullTimerFired, nullptr);
  ets_timer_setfn(&pmc.idleTimer, pm_idle_sleep, nullptr);
  ets_timer_setfn(&pmc.activeTimer, activeTimerFired, nullptr);
  ets_task(task, pmTaskPriority, pmc.queue, 3);
  pm_clear_gpio_wakeup_pin();
  pmc.attached = 1U;
  pm_reset_idle_sleep();
}

// A null frame to the access point, with the power management bit when sleeping. Watched, it is
// held back while scanning or while the other one is out, and its transmit callback reports it.
void pm_send_nullfunc(uint32_t sleeping, uint32_t watched) {
  if(watched != 0U) {
    if(pmc.sleepNullOut != 0U) {
      pmc.nullDeferred = sleeping != 0U ? 0U : 2U;
      return;
    }
    if(pmc.wakeNullOut != 0U) {
      pmc.nullDeferred = sleeping != 0U ? 1U : 0U;
      return;
    }
    if((pmc.flags & flagScanning) != 0U) {
      pmc.nullDeferred = sleeping != 0U ? 1U : 2U;
      return;
    }
    pmc.nullOut = 1U;
    if(sleeping != 0U) {
      pmc.sleepNullOut = 1U;
    } else {
      pmc.wakeNullOut = 1U;
    }
  }
  uint8_t* body = nullptr;
  EsfBuf* const buffer = static_cast<EsfBuf*>(ieee80211_getmgtframe(&body, 24, 0));
  if(buffer == nullptr) { halt(1990U); }
  uint8_t* const frame = buffer->first->buffer;
  ets_bzero(frame, 24U);
  buffer->length = 0U;
  buffer->headerLength = 24U;
  volatile uint32_t& descriptor = buffer->first->control;
  descriptor = (descriptor & 0x7fffffffU) | 0x80000000U;
  descriptor = (descriptor & 0xbfffffffU) | 0x40000000U;
  descriptor = descriptor & 0xdfffffffU;
  descriptor = (descriptor & 0xff000fffU) | 0x18000U;
  ieee80211_send_setup(*reinterpret_cast<uint8_t**>(g_ic + 16), buffer, typeNullData, 0, ic_get_addr(0), pmc.bssid, pmc.bssid);
  TxControl* const control = reinterpret_cast<TxControl*>(buffer->control);
  control->info &= ~infoAcMask;
  control->queuedAt = reg(macClock);
  control->info = (control->info & ~infoPhyMask) | infoPhy;
  control->flags &= ~frameData;
  control->flags = (control->flags & ~frameInterface) | ((pmc.interface & 1U) << 1U);
  buffer->trc = nullptr;
  if(watched != 0U) {
    if(sleeping != 0U) {
      frame[1] |= fcPowerManagement;
      control->callbacks = 1U << static_cast<uint32_t>(sleepNullCallback);
    } else {
      control->callbacks = 1U << static_cast<uint32_t>(wakeNullCallback);
    }
    rearm(&pmc.nullTimer, nullTimeoutMs);
  }
  ppTxPkt(buffer);
}

int pm_is_waked() { return state() == stateAwake && (pmc.flags & flagOpen) != 0U ? 1 : 0; }

int pm_is_open() { return (pmc.flags & flagOpen) != 0U ? 1 : 0; }

void pm_scan_lock() {
  sdkPrintf(lockText);
  pmc.flags |= flagScanning;
  pp_disable_idle_timer();
}

void pm_try_scan_unlock() { unlockScan(); }

void pm_force_scan_unlock() {
  sdkPrintf(unlockText);
  unlockScan();
}

uint32_t pm_scan_unlocked() { return (pmc.flags & flagScanning) == 0U ? 1U : 0U; }

uint8_t pm_allow_tx(uint32_t interface) {
  const uint32_t current = state();
  return (current == stateAwake || current == stateIdle || pmc.interface != interface) ? 1U : 0U;
}

int pm_assoc_parse(const uint8_t* response) {
  uint16_t status = 0U;
  memcpy(&status, response + 2, sizeof(status));
  if(status != 0U) { return -1; }
  memcpy(&pmc.aid, response + 4, sizeof(pmc.aid));
  return 0;
}

void pm_set_addr(uint32_t interface, const uint8_t* node) {
  pmc.interface = static_cast<uint8_t>(interface);
  memcpy(pmc.bssid, node, sizeof(pmc.bssid));
}

uint8_t pm_sleep_for(const uint8_t* node) { return ((pmc.flags & flagOpen) != 0U && ets_memcmp(node, pmc.bssid, sizeof(pmc.bssid)) == 0) ? 1U : 0U; }

// Posts event to the power save task unless one is pending already.
void pm_post(int event) {
  if(pmc.attached == 0U) { return; }
  ets_intr_lock();
  uint8_t& posted = pmc.posted[event];
  if(posted != 0U) {
    ets_intr_unlock();
    return;
  }
  posted++;
  ets_intr_unlock();
  ets_post(pmTaskPriority, static_cast<ETSSignal>(event), 0);
}

// How long the station waits idle before it sleeps, in milliseconds: shorter the stronger the
// access point is heard.
uint32_t pm_get_idle_wait_time() {
  const Trc* const trc = rc_get_sta_trc(pmc.interface);
  if(trc == nullptr) { return 240U; }
  const int8_t rssi = trc->txRssiAvg;
  if(rssi > 26) { return 80U; }
  if(rssi > 16) { return 160U; }
  return 240U;
}

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
