#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libphy phy.o, in source: the PHY's operations, called through the table the chip's
// driver registers.
#ifndef NONOSDK22x_190703
#error "esp8266PhyOps replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stdint.h>

#include "esp8266PhyApi.hpp"

struct PhyOperations {
  void (*initRf)(int8_t channel, uint32_t argument);
  int (*changeChannel)(uint32_t frequency, int calibrate, int unused);
  void (*selectChannel)(int8_t channel);
  int (*deleteChannel)();
  void (*enableAgc)();
  void (*disableAgc)();
  void (*initBaseband)(uint32_t argument);
  void (*setSense)();
};

namespace {

  const PhyOperations* operations;

  constexpr uintptr_t macTime = 0x3ff20c00U;

}  // namespace

extern "C" {

void phy_init(int8_t channel, uint32_t argument) {
  operations->initRf(channel, argument);
  operations->initBaseband(argument);
}

// Takes the table and brings the RF and the baseband up on channel 1.
void register_phy_ops(const PhyOperations* table) {
  operations = table;
  phy_init(1, 0U);
}

// Takes the table alone, for a PHY that is up already.
void register_get_phy_addr(const PhyOperations* table) { operations = table; }

int phy_change_channel(uint32_t frequency, int calibrate, int unused) {
  (void)operations->changeChannel(frequency, calibrate, unused);
  return 0;
}

uint32_t phy_get_mactime() { return *reinterpret_cast<volatile uint32_t*>(macTime); }

void rf_init(int8_t channel, uint32_t argument) { operations->initRf(channel, argument); }

void bb_init(uint32_t argument) { operations->initBaseband(argument); }

void phy_initialize_bb(uint32_t argument) { operations->initBaseband(argument); }

void RFChannelSel(int8_t channel) { operations->selectChannel(channel); }

int phy_delete_channel() { return operations->deleteChannel(); }

void phy_enable_agc() { operations->enableAgc(); }

void phy_disable_agc() { operations->disableAgc(); }

void phy_set_sense() { operations->setSense(); }

}  // extern "C"

#endif
