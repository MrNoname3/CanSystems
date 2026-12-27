#pragma once

// What the WiFi stack calls outside itself: the ROM, lwIP under the names its symbols have, and
// the heap; and how it reaches the hardware's registers and the SDK's structures, whose fields are
// known by offset.

#include <stddef.h>
#include <stdint.h>

extern "C" {
int32_t ets_memcmp(const void* left, const void* right, size_t length);
void ets_bzero(void* destination, size_t length);
// NOLINTBEGIN(readability-redundant-declaration): esp8266_undocumented.h, which some of the core's headers reach, has these
void ets_delay_us(uint32_t us);
void Cache_Read_Disable();
// NOLINTEND(readability-redundant-declaration)

void* pvPortZalloc(size_t size, const char* file, int32_t line);
}

// lwIP 2's gluedebug.h turns os_printf_plus into newlib's printf, which would link all of stdio.
int32_t sdkPrintf(const char* format, ...) asm("os_printf_plus");

void* sdkPbufAlloc(int32_t layer, uint16_t length, int32_t type) asm("pbuf_alloc");
uint8_t sdkPbufFree(void* p) asm("pbuf_free");
void sdkNetifSetDefault(void* netif) asm("netif_set_default");
void sdkNetifSetUp(void* netif) asm("netif_set_up");
void sdkNetifSetDown(void* netif) asm("netif_set_down");
int32_t sdkDhcpStart(void* netif) asm("dhcp_start");
void sdkDhcpStop(void* netif) asm("dhcp_stop");
void sdkDhcpCleanup(void* netif) asm("dhcp_cleanup");

namespace Esp8266Main {

  template<typename T>
  T& field(void* base, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
  }

  template<typename T>
  const T& field(const void* base, size_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
  }

  // Inlined always: a function in IRAM must not call one in flash.
  __attribute__((always_inline)) inline volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

}  // namespace Esp8266Main
