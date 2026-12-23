#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libmain ets_timer.o, in source: every global it defines is defined here, so the linker
// never pulls that member in. The software timers: a list sorted by expiry in FRC2 ticks, the FRC2
// alarm set to its head, and the alarm interrupt posting a task that runs every timer due. What the
// SDK keeps in IRAM (arming, disarming, the list and the alarm) is IRAM_ATTR here too.
#ifndef NONOSDK22x_190703
#error "esp8266MainTimer replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>

extern uint8_t timer2_ms_flag;

uint8_t dbg_timer_flag;
ETSTimer* timer_list;
ETSTimer* debug_timer;
ETSTimerFunc* debug_timerfn;

void ets_timer_done(ETSTimer* timer);
void ets_timer_handler_isr();
void ets_timer_init();
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  // FRC2 counts at 5 MHz, or 312.5 kHz when timer2_ms_flag is set; the MAC's clock counts in
  // microseconds.
  volatile uint32_t* const frc2Load = reinterpret_cast<volatile uint32_t*>(0x60000620U);
  volatile uint32_t* const frc2Count = reinterpret_cast<volatile uint32_t*>(0x60000624U);
  volatile uint32_t* const frc2Control = reinterpret_cast<volatile uint32_t*>(0x60000628U);
  volatile uint32_t* const frc2Alarm = reinterpret_cast<volatile uint32_t*>(0x60000630U);
  volatile uint32_t* const edgeInterruptEnable = reinterpret_cast<volatile uint32_t*>(0x3ff00004U);
  volatile uint32_t* const macClock = reinterpret_cast<volatile uint32_t*>(0x3ff20c00U);

  constexpr int frc2Interrupt = 10;
  constexpr uint32_t frc2EdgeInterrupt = 4U;
  constexpr uint32_t frc2Enable = 0x88U;
  constexpr uint8_t timerTaskPriority = 31U;
  constexpr uint32_t catchUpLimitUs = 15000U;
  constexpr uint32_t maxMs = 428496U;
  constexpr uint32_t maxUs = 428496729U;
  constexpr uint32_t maxMsSlow = 6870947U;
  ETSTimer* const unarmed = reinterpret_cast<ETSTimer*>(UINTPTR_MAX);

  ETSEvent timerQueue[4];

  alignas(4) const char time8Text[] PROGMEM = "time8:%08X\n";
  alignas(4) const char time9Text[] PROGMEM = "time9:%08X\n";
  alignas(4) const char time7Text[] PROGMEM = "time7:%08X\n";
  alignas(4) const char time5xText[] PROGMEM = "time5x:%08X,%08X\n";
  alignas(4) const char time5yText[] PROGMEM = "time5y:%p,%p\n";
  alignas(4) const char time5Text[] PROGMEM = "time5:%08X\n";
  alignas(4) const char time6Text[] PROGMEM = "time6:%08X\n";
  alignas(4) const char nullCallbackText[] PROGMEM = "timer:%p cb is null\n";
  alignas(4) const char tooLongMsText[] PROGMEM = "err1,exceed max time value\n";
  alignas(4) const char tooLongUsText[] PROGMEM = "err2,exceed max time value\n";
  alignas(4) const char time0Text[] PROGMEM = "time0:%08X\n";
  alignas(4) const char tooLongSlowText[] PROGMEM = "err3,exceed max time value\n";
  alignas(4) const char time1Text[] PROGMEM = "time1:%08X\n";
  alignas(4) const char time2Text[] PROGMEM = "time2:%08X\n";
  alignas(4) const char time3Text[] PROGMEM = "time3:%08X\n";
  alignas(4) const char time4Text[] PROGMEM = "time4:%08X\n";
  // The boot ROM's printf reads these byte by byte, so they stay in RAM.
  const char assertText[] = "%s %u\n";
  const char assertFile[] = "tim";

  // Inlined, so the IRAM callers never reach into flash for it.
  inline __attribute__((always_inline)) bool due(uint32_t expire, uint32_t now) { return static_cast<int32_t>(expire - now) < 1; }

  // FRC2 ticks (5 per microsecond) of a time in ms or us; false, reported, when it is out of range.
  inline __attribute__((always_inline)) bool fastTicks(uint32_t value, bool milliseconds, uint32_t& ticks) {
    if(milliseconds) {
      if(value > maxMs) {
        sdkPrintf(tooLongMsText);
        return false;
      }
      value *= 1000U;
    } else if(value > maxUs) {
      sdkPrintf(tooLongUsText);
      return false;
    }
    if(dbg_timer_flag != 0U) { sdkPrintf(time0Text, value); }
    if(value == 0U) {
      ticks = 0U;
    } else if(value <= 0x35aU) {
      ticks = value * 5000000U / 1000000U;
    } else {
      ticks = (value >> 2U) * 20U + (value & 3U) * 5U;
    }
    return true;
  }

  // FRC2 ticks (312.5 per millisecond) of a time in ms; false, reported, when it is out of range.
  inline __attribute__((always_inline)) bool slowTicks(uint32_t value, uint32_t& ticks) {
    if(value > maxMsSlow) {
      sdkPrintf(tooLongSlowText);
      return false;
    }
    if(dbg_timer_flag != 0U) { sdkPrintf(time1Text, value); }
    if(value == 0U) {
      ticks = 0U;
    } else if(value > 0x35afU) {
      ticks = (value & 3U) * 0x138U + (value >> 2U) * 0x4e2U;
    } else {
      ticks = value * 312500U / 1000U;
    }
    if(dbg_timer_flag != 0U) { sdkPrintf(time2Text, ticks); }
    return true;
  }

  // An alarm already due is set 80 ticks ahead instead, so the compare is not missed.
  void IRAM_ATTR ets_rtc_timer_arm(uint32_t expire) {
    if(dbg_timer_flag != 0U) { sdkPrintf(time8Text, expire); }
    if(due(expire, *frc2Count)) {
      expire = *frc2Count + 80U;
      if(dbg_timer_flag != 0U) { sdkPrintf(time9Text, expire); }
    }
    *frc2Alarm = expire;
  }

  // An expiry inside the margin from now is pushed out past it.
  void IRAM_ATTR ets_timer_intr_set(uint32_t expire) {
    const uint32_t now = *frc2Count;
    const uint32_t margin = (timer2_ms_flag != 0U) ? 80U : 0x500U;
    if(dbg_timer_flag != 0U) { sdkPrintf(time7Text, expire); }
    if(!due(expire, now + margin)) {
      ets_rtc_timer_arm(expire);
    } else if(!due(expire, now)) {
      ets_rtc_timer_arm(expire + margin + 64U);
    } else {
      ets_rtc_timer_arm(now + margin);
    }
  }

  // Inserts the timer ahead of the first one that expires no earlier; a new head sets the alarm.
  void IRAM_ATTR timer_insert(uint32_t expire, ETSTimer* timer) {
    ETSTimer* previous = nullptr;
    ETSTimer* current = timer_list;
    while(current != nullptr) {
      if(dbg_timer_flag != 0U) { sdkPrintf(time5xText, expire, current->timer_expire); }
      if(due(expire, current->timer_expire)) { break; }
      previous = current;
      current = current->timer_next;
    }
    if(dbg_timer_flag != 0U) {
      sdkPrintf(time5yText, previous, current);
      if(dbg_timer_flag != 0U) { sdkPrintf(time5Text, expire); }
    }
    timer->timer_next = current;
    timer->timer_expire = expire;
    if(previous != nullptr) {
      previous->timer_next = timer;
    } else {
      timer_list = timer;
      if(dbg_timer_flag != 0U) { sdkPrintf(time6Text, expire); }
      ets_timer_intr_set(expire);
    }
    if(timer->timer_next == timer) {
      ets_printf(assertText, assertFile, 222U);
      for(;;) {}
    }
  }

  void IRAM_ATTR ets_timer_handler_dsr(void* /*argument*/, void* /*frame*/) { ets_post(timerTaskPriority, 0U, 0U); }

  // cppcheck-suppress constParameterCallback ; ets_task's callback type
  void timerTask(ETSEvent* event) {
    if(event->sig == 0U) { ets_timer_handler_isr(); }
  }

} // namespace

void IRAM_ATTR ets_timer_setfn(ETSTimer* timer, ETSTimerFunc* fn, void* arg) {
  timer->timer_func = fn;
  timer->timer_arg = arg;
  timer->timer_expire = 0U;
  timer->timer_period = 0U;
  timer->timer_next = unarmed;
}

void IRAM_ATTR ets_timer_disarm(ETSTimer* timer) {
  ets_intr_lock();
  ETSTimer* previous = nullptr;
  ETSTimer* current = timer_list;
  while(current != nullptr && current != timer) {
    previous = current;
    current = current->timer_next;
  }
  if(current != nullptr) {
    ETSTimer* const next = current->timer_next;
    if(previous != nullptr) {
      previous->timer_next = next;
    } else {
      timer_list = next;
      if(next != nullptr) { ets_timer_intr_set(next->timer_expire); }
    }
  }
  timer->timer_next = unarmed;
  timer->timer_period = 0U;
  ets_intr_unlock();
}

// A time out of range or a timer without a callback is reported and left unarmed.
void IRAM_ATTR ets_timer_arm_new(ETSTimer* timer, int time, int repeat, int isMstimer) {
  if(timer->timer_next != unarmed) { ets_timer_disarm(timer); }
  if(timer->timer_func == nullptr) {
    sdkPrintf(nullCallbackText, timer);
    return;
  }
  uint32_t ticks = 0U;
  const bool inRange = (timer2_ms_flag == 0U) ? fastTicks(static_cast<uint32_t>(time), isMstimer == 1, ticks) : slowTicks(static_cast<uint32_t>(time), ticks);
  if(!inRange) { return; }
  if(repeat != 0) { timer->timer_period = ticks; }
  ets_intr_lock();
  const uint32_t now = *frc2Count;
  if(dbg_timer_flag != 0U) { sdkPrintf(time3Text, now); }
  ticks += now;
  if(dbg_timer_flag != 0U) { sdkPrintf(time4Text, ticks); }
  timer_insert(ticks, timer);
  ets_intr_unlock();
}

void ets_timer_done(ETSTimer* timer) {
  if(timer->timer_next != unarmed) {
    ets_printf(assertText, assertFile, 283U);
    for(;;) {}
  }
  ets_timer_setfn(timer, nullptr, nullptr);
}

// Runs every timer due, each with interrupts enabled. A periodic timer is rescheduled from its
// own expiry, or from the time the run started once the run has taken longer than 15 ms.
void ets_timer_handler_isr() {
  ets_intr_lock();
  uint32_t now = *frc2Count;
  const uint32_t started = *macClock;
  for(ETSTimer* timer = timer_list; timer != nullptr; timer = timer_list) {
    ETSTimerFunc* const fn = timer->timer_func;
    if(!due(timer->timer_expire, now)) {
      ets_timer_intr_set(timer->timer_expire);
      break;
    }
    const uint32_t period = timer->timer_period;
    debug_timer = timer;
    debug_timerfn = fn;
    timer_list = timer->timer_next;
    timer->timer_next = unarmed;
    if(period != 0U) {
      const uint32_t base = (*macClock - started <= catchUpLimitUs) ? timer->timer_expire : now;
      timer->timer_expire = base + period;
      timer_insert(timer->timer_expire, timer);
    }
    ets_intr_unlock();
    timer->timer_func(timer->timer_arg);
    ets_intr_lock();
    now = *frc2Count;
  }
  ets_intr_unlock();
}

void ets_timer_init() {
  timer_list = nullptr;
  ets_isr_attach(frc2Interrupt, ets_timer_handler_dsr, nullptr);
  *edgeInterruptEnable |= frc2EdgeInterrupt;
  ets_isr_unmask(1U << static_cast<uint32_t>(frc2Interrupt));
  ets_task(timerTask, timerTaskPriority, timerQueue, 4U);
  *frc2Alarm = 0U;
  *frc2Control = frc2Enable;
  *frc2Load = 0U;
}

#endif
