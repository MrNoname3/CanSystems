#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libmain spi_flash.o, in source: every global it defines is defined here, so the linker
// never pulls that member in. Flash read, write and erase through the boot ROM with the cache off,
// the status registers of the chips the SDK knows (GD25Q32C/Q128C, ISSI, MXIC), their write
// protection cleared before a write, and the switch to QIO. All of it but the read hook's setter
// runs with the cache off, so it is IRAM_ATTR, as in the SDK.
#ifndef NONOSDK22x_190703
#error "esp8266MainFlash replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266MainSdk.hpp"
#include "esp8266MainApi.hpp"
#include "esp8266PpApi.hpp"

extern "C" {
#include <ets_sys.h>
#include <spi_flash.h>

user_spi_flash_read flash_read;

void Cache_Read_Disable_2();
void Cache_Read_Enable_2();
uint32_t spi_flash_get_unique_id(uint8_t* id);
SpiFlashOpResult spi_flash_read_status(uint32_t* status);
SpiFlashOpResult spi_flash_write_status(uint32_t status);
uint32_t flash_gd25q32c_read_status(uint32_t index);
void flash_gd25q32c_write_status(uint32_t index, uint32_t value);
void spi_flash_check_wr_protect();
SpiFlashOpResult spi_flash_enable_qmode();
uint32_t spi_flash_issi_enable_QIO_mode();
uint32_t flash_gd25q32c_enable_QIO_mode();
// The core has one that does nothing, and its takes precedence.
// NOLINTNEXTLINE(readability-redundant-declaration): this one adds the attribute
void user_spi_flash_dio_to_qio_pre_init() __attribute__((weak));

SpiFlashOpResult Wait_SPI_Idle(SpiFlashChip* chip);
SpiFlashOpResult SPI_read_status(SpiFlashChip* chip, uint32_t* status);
SpiFlashOpResult SPI_write_status(SpiFlashChip* chip, uint32_t status);
SpiFlashOpResult SPI_write_enable(SpiFlashChip* chip);
SpiFlashOpResult Enable_QMode(SpiFlashChip* chip);
SpiFlashOpResult SPIRead(uint32_t address, uint32_t* destination, uint32_t size);
SpiFlashOpResult SPIWrite(uint32_t address, const uint32_t* source, uint32_t size);
SpiFlashOpResult SPIEraseSector(uint32_t sector);
}

namespace {

  // SPI0, the flash controller, by register offset; the IO_MUX control word and the DPORT word
  // whose bit 8 enables the flash cache.
  volatile uint32_t* const spi0 = reinterpret_cast<volatile uint32_t*>(0x60000200U);
  volatile uint32_t* const ioMux = reinterpret_cast<volatile uint32_t*>(0x60000800U);
  volatile uint32_t* const cacheControl = reinterpret_cast<volatile uint32_t*>(0x3ff0000cU);
  constexpr uint32_t command = 0x00U / 4U;
  constexpr uint32_t address = 0x04U / 4U;
  constexpr uint32_t control = 0x08U / 4U;
  constexpr uint32_t clock = 0x18U / 4U;
  constexpr uint32_t user = 0x1cU / 4U;
  constexpr uint32_t user1 = 0x20U / 4U;
  constexpr uint32_t user2 = 0x24U / 4U;
  constexpr uint32_t data0 = 0x40U / 4U;
  constexpr uint32_t data1 = 0x44U / 4U;
  constexpr uint32_t cacheBusy = 0xf8U / 4U;

  constexpr uint32_t userCommand = 0x40000U;
  constexpr uint32_t cacheEnable = 0x100U;
  constexpr uint32_t cacheRead = 0x20000U;
  constexpr uint32_t ioMuxSpiClock = 0x100U;
  constexpr uint32_t controlQio = 0x01002000U;
  constexpr uint32_t controlModes = 0xfe6f9fffU;
  constexpr uint8_t issi = 0x9dU;
  constexpr uint8_t mxic = 0xc2U;
  constexpr uint32_t gd25q32c = 0x1640c8U;
  constexpr uint32_t gd25q128c = 0x1840c8U;
  constexpr uint32_t issiQuadEnable = 0x40U;
  constexpr uint32_t gdQuadEnable = 2U;

  alignas(4) const char unknownReadIndexText[] PROGMEM = "[ERR]Not konw GD25Q32C status idx %d\n ";
  alignas(4) const char unknownWriteIndexText[] PROGMEM = "[ERR]Not konw GD25Q32C status idx %d\n ";
  alignas(4) const char alreadyQioText[] PROGMEM = "Flash is already QIO!\n";
  alignas(4) const char qioOkText[] PROGMEM = "QIO INIT OK!\n";
  alignas(4) const char qioErrorText[] PROGMEM = "QIO INIT ERR!!\n";
  alignas(4) const char readStatusErrorText[] PROGMEM = "spi_flash_read_status err\n";
  alignas(4) const char gdAlreadyQioText[] PROGMEM = "GD25Q32C Alrady Qio Mode\n";
  alignas(4) const char gdReadText[] PROGMEM = "RD DATA:0X%X\n";
  alignas(4) const char gdQioOkText[] PROGMEM = "GD25Q32C Config Qio Mode OK\n";
  alignas(4) const char gdQioFailText[] PROGMEM = "GD25Q32C Config Qio Mode Fail\n";

  // The controller state a user command overwrites, read and put back in the SDK's order.
  struct Saved {
    uint32_t ioMux;
    uint32_t clock;
    uint32_t control;
    uint32_t user;
  };

  inline __attribute__((always_inline)) Saved save() {
    Saved saved{};
    saved.ioMux = *ioMux;
    saved.clock = spi0[clock];
    saved.control = spi0[control];
    saved.user = spi0[user];
    return saved;
  }

  inline __attribute__((always_inline)) void restore(const Saved& saved) {
    *ioMux = saved.ioMux;
    spi0[control] = saved.control;
    spi0[clock] = saved.clock;
    spi0[user] = saved.user;
  }

  // A single-wire user command at the given clock divider, no address.
  inline __attribute__((always_inline)) void prepare(uint32_t divider) {
    *ioMux &= ~ioMuxSpiClock;
    spi0[user] |= 0x88000030U;
    spi0[user] &= ~4U;
    spi0[control] &= 0xfe6fbfffU;
    spi0[clock] = divider;
    spi0[address] = 0U;
  }

  inline __attribute__((always_inline)) void run() {
    spi0[command] |= userCommand;
    while((spi0[command] & userCommand) != 0U) {}
  }

  // Status register 1, 2 or 3 of a GD25Q32C by index, as its read and write commands.
  inline __attribute__((always_inline)) uint32_t gdCommand(uint32_t index, uint32_t first, uint32_t second, uint32_t third) {
    if(index == 0U) { return first; }
    if(index == 1U) { return second; }
    if(index == 2U) { return third; }
    return UINT32_MAX;
  }

} // namespace

void spi_flash_set_read_func(user_spi_flash_read read) { flash_read = read; }

void IRAM_ATTR Cache_Read_Disable_2() {
  *cacheControl &= ~cacheEnable;
  while(spi0[cacheBusy] != 0U) {}
  spi0[control] &= ~cacheRead;
}

void IRAM_ATTR Cache_Read_Enable_2() {
  spi0[control] |= cacheRead;
  *cacheControl |= cacheEnable;
}

// The 64-bit unique id (command 0x4b), its bytes as the controller's data words hold them.
uint32_t IRAM_ATTR spi_flash_get_unique_id(uint8_t* id) {
  Cache_Read_Disable_2();
  Wait_SPI_Idle(flashchip);
  const Saved saved = save();
  prepare(0x3043U);
  spi0[user2] = 0x7000004bU;
  spi0[user] &= 0xf7ffffffU;
  spi0[user] |= 0x10000000U;
  spi0[user] |= 0x20000000U;
  spi0[user] &= 0xbfffffffU;
  spi0[user1] = 0x3f1fU;
  spi0[data0] = 0U;
  spi0[data1] = 0U;
  run();
  const uint32_t low = spi0[data0];
  const uint32_t high = spi0[data1];
  for(uint32_t i = 0U; i < 4U; ++i) {
    id[i] = static_cast<uint8_t>(low >> (8U * i));
    id[4U + i] = static_cast<uint8_t>(high >> (8U * i));
  }
  restore(saved);
  Wait_SPI_Idle(flashchip);
  Cache_Read_Enable_2();
  return 1U;
}

uint32_t IRAM_ATTR spi_flash_get_id() {
  Cache_Read_Disable();
  Wait_SPI_Idle(flashchip);
  spi0[data0] = 0U;
  spi0[command] = 0x10000000U;
  while(spi0[command] != 0U) {}
  const uint32_t id = spi0[data0] & 0xffffffU;
  Cache_Read_Enable_New();
  return id;
}

SpiFlashOpResult IRAM_ATTR spi_flash_read_status(uint32_t* status) {
  Cache_Read_Disable_2();
  const SpiFlashOpResult result = SPI_read_status(flashchip, status);
  Cache_Read_Enable_2();
  return result;
}

// The SDK's copy returns its error with the cache still off; here the cache comes back on either way.
SpiFlashOpResult IRAM_ATTR spi_flash_write_status(uint32_t status) {
  pp_soft_wdt_feed();
  Cache_Read_Disable_2();
  Wait_SPI_Idle(flashchip);
  if(SPI_write_enable(flashchip) != SPI_FLASH_RESULT_OK || SPI_write_status(flashchip, status) != SPI_FLASH_RESULT_OK) {
    Cache_Read_Enable_2();
    return SPI_FLASH_RESULT_ERR;
  }
  Wait_SPI_Idle(flashchip);
  Cache_Read_Enable_2();
  return SPI_FLASH_RESULT_OK;
}

uint32_t IRAM_ATTR flash_gd25q32c_read_status(uint32_t index) {
  Cache_Read_Disable_2();
  Wait_SPI_Idle(flashchip);
  const Saved saved = save();
  spi0[user] |= 0x80000000U;
  SPI_write_enable(flashchip);
  prepare(0x70c7U);
  uint32_t code = gdCommand(index, 0x05U, 0x35U, 0x15U);
  if(code == UINT32_MAX) {
    sdkPrintf(unknownReadIndexText, index);
    code = 0U;
  }
  spi0[user2] = code | 0x70000000U;
  spi0[user] &= 0xf7ffffffU;
  spi0[user] |= 0x10000000U;
  spi0[user] &= 0xdfffffffU;
  spi0[user] &= 0xbfffffffU;
  spi0[user1] = 0x700U;
  run();
  const uint32_t value = spi0[data0] & 0xffU;
  restore(saved);
  Wait_SPI_Idle(flashchip);
  Cache_Read_Enable_2();
  return value;
}

// An unknown index is reported as index 0, as the SDK does.
void IRAM_ATTR flash_gd25q32c_write_status(uint32_t index, uint32_t value) {
  Cache_Read_Disable_2();
  Wait_SPI_Idle(flashchip);
  const Saved saved = save();
  spi0[user] |= 0x80000000U;
  SPI_write_enable(flashchip);
  prepare(0x3043U);
  uint32_t code = gdCommand(index, 0x01U, 0x31U, 0x11U);
  if(code == UINT32_MAX) {
    sdkPrintf(unknownWriteIndexText, 0);
    code = 0U;
  }
  spi0[user2] = code | 0x70000000U;
  spi0[user] |= 0x08000000U;
  spi0[user] &= 0xefffffffU;
  spi0[user] &= 0xdfffffffU;
  spi0[user] &= 0xbfffffffU;
  spi0[user1] = 0xe0000U;
  spi0[data0] = value;
  run();
  restore(saved);
  Wait_SPI_Idle(flashchip);
  Cache_Read_Enable_2();
}

// Clears the block protection bits of the chip's status, each family by its own layout.
void IRAM_ATTR spi_flash_check_wr_protect() {
  const uint32_t id = spi_flash_get_id();
  const uint8_t manufacturer = static_cast<uint8_t>(id);
  uint32_t status = 0U;
  if(manufacturer == issi || manufacturer == mxic) {
    if(spi_flash_read_status(&status) == SPI_FLASH_RESULT_OK && (status & 0x3cU) != 0U) { flash_gd25q32c_write_status(0U, status & 0xc3U); }
  } else if(id == gd25q32c || id == gd25q128c) {
    if(spi_flash_read_status(&status) == SPI_FLASH_RESULT_OK && (status & 0x7cU) != 0U) { flash_gd25q32c_write_status(0U, status & 0x83U); }
  } else if(spi_flash_read_status(&status) == SPI_FLASH_RESULT_OK) {
    status |= flash_gd25q32c_read_status(1U) << 8U;
    if((status & 0x407cU) != 0U) { spi_flash_write_status(status & 0xbf83U); }
  }
}

SpiFlashOpResult IRAM_ATTR spi_flash_erase_sector(uint16_t sec) {
  if(protect_flag == 1U && !spi_flash_erase_sector_check(sec)) { return SPI_FLASH_RESULT_ERR; }
  spi_flash_check_wr_protect();
  pp_soft_wdt_feed();
  Cache_Read_Disable_2();
  const SpiFlashOpResult result = SPIEraseSector(sec);
  Cache_Read_Enable_2();
  return result;
}

SpiFlashOpResult IRAM_ATTR spi_flash_enable_qmode() {
  Cache_Read_Disable_2();
  const SpiFlashOpResult result = Enable_QMode(flashchip);
  Wait_SPI_Idle(flashchip);
  Cache_Read_Enable_2();
  return result;
}

// The size is rounded up to whole words.
// cppcheck-suppress constParameterPointer ; the SDK's prototype in spi_flash.h
SpiFlashOpResult IRAM_ATTR spi_flash_write(uint32_t des_addr, uint32_t* src_addr, uint32_t size) {
  if(src_addr == nullptr) { return SPI_FLASH_RESULT_ERR; }
  spi_flash_check_wr_protect();
  if((size & 3U) != 0U) { size = (size >> 2U) * 4U + 4U; }
  pp_soft_wdt_feed();
  Cache_Read_Disable_2();
  const SpiFlashOpResult result = SPIWrite(des_addr, src_addr, size);
  Cache_Read_Enable_2();
  return result;
}

// A read hook set with spi_flash_set_read_func takes the read over, cache handling included.
SpiFlashOpResult IRAM_ATTR spi_flash_read(uint32_t src_addr, uint32_t* des_addr, uint32_t size) {
  if(des_addr == nullptr) { return SPI_FLASH_RESULT_ERR; }
  if(flash_read != nullptr) { return flash_read(flashchip, src_addr, des_addr, size); }
  Cache_Read_Disable_2();
  const SpiFlashOpResult result = SPIRead(src_addr, des_addr, size);
  Cache_Read_Enable_2();
  return result;
}

// Sets the quad-enable bit of an ISSI or MXIC chip (status bit 6) and reads it back.
uint32_t IRAM_ATTR spi_flash_issi_enable_QIO_mode() {
  uint32_t status = 0U;
  if(spi_flash_read_status(&status) == SPI_FLASH_RESULT_OK && (status & issiQuadEnable) != 0U) {
    sdkPrintf(alreadyQioText);
    return 1U;
  }
  Cache_Read_Disable_2();
  Wait_SPI_Idle(flashchip);
  const Saved saved = save();
  SPI_write_enable(flashchip);
  prepare(0x3043U);
  spi0[user2] = 0x70000001U;
  spi0[user] |= 0x08000000U;
  spi0[user] &= 0xefffffffU;
  spi0[user] &= 0xdfffffffU;
  spi0[user] &= 0xbfffffffU;
  spi0[user1] = 0xe0000U;
  spi0[data0] = issiQuadEnable;
  run();
  restore(saved);
  Wait_SPI_Idle(flashchip);
  Cache_Read_Enable_2();
  if(spi_flash_read_status(&status) != SPI_FLASH_RESULT_OK) {
    sdkPrintf(readStatusErrorText);
    return 0U;
  }
  if((status & issiQuadEnable) != 0U) {
    sdkPrintf(qioOkText);
    return 1U;
  }
  sdkPrintf(qioErrorText);
  return 0U;
}

// Sets the quad-enable bit of a GD25Q32C (status register 2, bit 1) and reads it back.
uint32_t IRAM_ATTR flash_gd25q32c_enable_QIO_mode() {
  const uint32_t status = flash_gd25q32c_read_status(1U);
  if((status & gdQuadEnable) != 0U) {
    sdkPrintf(gdAlreadyQioText);
    return 1U;
  }
  sdkPrintf(gdReadText, status);
  flash_gd25q32c_write_status(1U, gdQuadEnable);
  if((flash_gd25q32c_read_status(1U) & gdQuadEnable) != 0U) {
    sdkPrintf(gdQioOkText);
    return 1U;
  }
  sdkPrintf(gdQioFailText);
  return 0U;
}

// Switches the chip to QIO, then the controller once the chip took it.
void IRAM_ATTR user_spi_flash_dio_to_qio_pre_init() {
  const uint32_t id = spi_flash_get_id();
  const uint8_t manufacturer = static_cast<uint8_t>(id);
  bool switched = false;
  if(manufacturer == issi || manufacturer == mxic) {
    switched = spi_flash_issi_enable_QIO_mode() == 1U;
  } else if((id & 0xffffffU) == gd25q32c || (id & 0xffffffU) == gd25q128c) {
    switched = flash_gd25q32c_enable_QIO_mode() == 1U;
  } else {
    switched = spi_flash_enable_qmode() == SPI_FLASH_RESULT_OK;
  }
  if(switched) {
    spi0[control] &= controlModes;
    spi0[control] |= controlQio;
  }
}

#endif
