#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <pgmspace.h>
extern "C" {
#include <ets_sys.h>
#include <osapi.h>
#include <user_interface.h>
unsigned long millis();
unsigned long micros();
void delayMicroseconds(unsigned int us);
uint32_t fuzzRandom();
inline uint32_t esp_get_cycle_count() { return fuzzRandom(); }
}
#define RANDOM_REG32 fuzzRandom()
