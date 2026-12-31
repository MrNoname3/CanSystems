#pragma once
// The hardware watchdog's setting, for code outside the stack.

#include <stdint.h>

/// @brief Sets the hardware watchdog's timeout and feeds it.
/// @param ms Milliseconds, kept to the limits in esp8266PpWdtRules.hpp; 0 for the time the chip starts with.
extern "C" void system_hw_wdt_set_timeout(uint32_t ms);
