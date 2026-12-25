#pragma once

// The ESP8266 SDK's timer calls, for the libraries that include its <ets_sys.h>. A test that links
// one of them defines the functions.
#include <stdint.h>

typedef void ETSTimerFunc(void* argument);

struct ETSTimer {
  ETSTimer* timer_next;
  uint32_t timer_expire;
  uint32_t timer_period;
  ETSTimerFunc* timer_func;
  void* timer_arg;
};

void ets_timer_arm_new(ETSTimer* timer, int time, int repeat, int isMilliseconds);
void ets_timer_setfn(ETSTimer* timer, ETSTimerFunc* function, void* argument);
void ets_timer_disarm(ETSTimer* timer);
