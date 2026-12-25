#pragma once

// What esp8266MainSystem.cpp and esp8266MainWifi.cpp, the two halves of the SDK's
// user_interface.o, share: the SDK headers whose declarations their definitions must match, the
// SDK's own internals they call, and the requests system_func1 defers from one to the other.
#ifdef ARDUINO_ARCH_ESP8266

#include <stddef.h>
#include <stdint.h>

#include "esp8266MainSdk.hpp"
#include "esp8266Net80211Api.hpp"

extern "C" {
#include <ets_sys.h>
#include <spi_flash.h>
#include <user_interface.h>
// lwIP 2's gluedebug.h, which user_interface.h reaches, maps os_printf_plus to printf; this library
// defines the SDK's own.
#undef os_printf_plus

int32_t system_func1(uint32_t request);
}

// ets_post answers 0 when the event is queued; the header's bool would hide the other bits.
uint8_t etsPost(uint8_t priority, uint32_t signal, uint32_t parameter) asm("ets_post");

namespace esp8266MainInterface {

  using Esp8266Main::field;

  // The size of the system parameters, kept live at g_ic + 0x20c and in the last three sectors.
  constexpr uint32_t sysParamSize = 0x49cU;
  // The file name the SDK passes the heap calls of user_interface.c.
  extern const char sourceFile[];

  // The first of the three sectors that hold the system parameters.
  inline uint16_t paramSector() { return static_cast<uint16_t>((flashchip->chip_size / flashchip->sector_size) - 3U); }

  // The arguments of a request system_func1 holds: whether its configuration is to be saved.
  struct DeferredStation {
    station_config config;
    bool save = false;
  };
  struct DeferredAccessPoint {
    softap_config config;
    bool save = false;
  };
  struct DeferredOpmode {
    uint8_t mode;
    bool save;
  };
  extern DeferredStation deferredStation;
  extern DeferredAccessPoint deferredAccessPoint;
  extern DeferredOpmode deferredOpmode;

  // The deferred requests themselves, run by system_func1's timer.
  bool applyStationConfig(station_config* config, bool save);
  bool applyAccessPointConfig(softap_config* config, bool save);
  bool applyOpmode(uint8_t mode, bool save);

}  // namespace esp8266MainInterface

#endif
