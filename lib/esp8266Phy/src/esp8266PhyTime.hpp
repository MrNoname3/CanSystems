#pragma once

#include <stdint.h>

#include "esp8266PhyApi.hpp"

// Microseconds and cycles of the RTC clock. A calibration is the clock's period in microseconds
// with 12 fractional bits; to pm_usec2rtc and pm_usec2rtc_64, 0 stands for 5 microseconds.
extern "C" {
uint32_t pm_usec2rtc(uint32_t microseconds, uint32_t calibration);
/// @brief The microseconds `ticks` cycles take, right up to the 71 minutes the result can hold.
}
