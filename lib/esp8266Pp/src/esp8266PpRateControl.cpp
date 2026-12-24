#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp rate_control.o, in source: the per-rate table the lower MAC times its frames by.
// An entry holds the rate's airtime per bit (2^18 / Mbit/s, so a microsecond count is a shift away)
// and the rates the RTS and the ACK of a frame at that rate go out at. The getters run from the
// MAC's interrupt-time paths, so they are IRAM_ATTR as the SDK's are; the table is in DRAM.
#ifndef NONOSDK22x_190703
#error "esp8266PpRateControl replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include <c_types.h>

extern "C" {
uint32_t RC_SetBasicRate(uint32_t basicRates, uint32_t mode);
uint8_t RC_GetAckRate(uint32_t rate);
uint8_t RC_GetRtsRate(uint32_t rate);
uint16_t RC_GetAckTime(uint32_t rate);
uint16_t RC_GetCtsTime(uint32_t rate, uint32_t length, uint32_t extra);
uint16_t RC_GetBlockAckTime(uint32_t rate);
}

namespace {

  struct RateEntry {
    uint32_t airtime;
    uint8_t rtsRate;
    uint8_t ackRate;
    uint8_t lowRate;                            // cppcheck-suppress unusedStructMember ; the SDK's layout
    uint8_t reserved;                           // cppcheck-suppress unusedStructMember ; the SDK's layout
  };

  constexpr uint32_t rateCount = 32U;
  constexpr uint32_t allBasicRates = 0x15fU;

  // Rates 0 to 3 are 1, 2, 5.5 and 11 Mbit/s with a long preamble, 4 to 7 the same with a short
  // one, 8 to 15 OFDM in PLCP rate code order (48, 24, 12, 6, 54, 36, 18, 9), 16 to 31 HT MCS 0 to
  // 7 with a long, then a short guard interval.
  const RateEntry defaultRates[rateCount] PROGMEM = {
    { 0x40000U, 0U, 0U, 0U, 0U },
    { 0x20000U, 1U, 1U, 1U, 0U },
    { 0xba2eU, 2U, 2U, 2U, 0U },
    { 0x5d17U, 3U, 3U, 3U, 0U },
    { 0x40000U, 4U, 4U, 0U, 0U },
    { 0x20000U, 5U, 5U, 1U, 0U },
    { 0xba2eU, 6U, 6U, 2U, 0U },
    { 0x5d17U, 7U, 7U, 3U, 0U },
    { 0x1555U, 9U, 9U, 7U, 0U },
    { 0x2aaaU, 9U, 9U, 6U, 0U },
    { 0x5555U, 10U, 10U, 5U, 0U },
    { 0xaaaaU, 11U, 11U, 4U, 0U },
    { 0x12f6U, 9U, 9U, 7U, 0U },
    { 0x1c71U, 9U, 9U, 6U, 0U },
    { 0x38e3U, 10U, 10U, 5U, 0U },
    { 0x71c7U, 11U, 11U, 4U, 0U },
    { 0x9d89U, 11U, 11U, 4U, 0U },
    { 0x4ec4U, 10U, 10U, 5U, 0U },
    { 0x3483U, 10U, 10U, 5U, 0U },
    { 0x2762U, 9U, 9U, 6U, 0U },
    { 0x1a41U, 9U, 9U, 6U, 0U },
    { 0x13b1U, 9U, 9U, 6U, 0U },
    { 0x1181U, 9U, 9U, 6U, 0U },
    { 0xfc0U, 9U, 9U, 6U, 0U },
    { 0x8dc8U, 11U, 11U, 4U, 0U },
    { 0x46e4U, 10U, 10U, 5U, 0U },
    { 0x2f42U, 10U, 10U, 5U, 0U },
    { 0x2372U, 9U, 9U, 6U, 0U },
    { 0x17a1U, 9U, 9U, 6U, 0U },
    { 0x11b9U, 9U, 9U, 6U, 0U },
    { 0xfc0U, 9U, 9U, 6U, 0U },
    { 0xe2dU, 9U, 9U, 6U, 0U },
  };

  // The ACK duration, in microseconds, of a frame at each rate.
  const uint16_t ackTimes[rateCount] = {
    0x13aU,
    0x102U,
    0xdfU,
    0xd5U,
    0x13aU,
    0xa2U,
    0x7fU,
    0x75U,
    0x2cU,
    0x2cU,
    0x30U,
    0x3cU,
    0x2cU,
    0x2cU,
    0x30U,
    0x3cU,
    0x3cU,
    0x30U,
    0x30U,
    0x2cU,
    0x2cU,
    0x2cU,
    0x2cU,
    0x2cU,
    0x3cU,
    0x30U,
    0x30U,
    0x2cU,
    0x2cU,
    0x2cU,
    0x2cU,
    0x2cU,
  };

  RateEntry rates[rateCount];

  inline __attribute__((always_inline)) bool isOfdm(uint32_t rate) { return rate >= 8U; }

  // The PLCP preamble and header, in microseconds: long or short DSSS, OFDM, HT mixed.
  uint32_t IRAM_ATTR preamble(uint32_t rate) {
    if(rate < 5U) { return 192U; }
    if(rate < 8U) { return 96U; }
    return (rate < 16U) ? 20U : 36U;
  }

  // The airtime of length bytes at rate, in microseconds; OFDM adds the service and tail bits and
  // rounds up to whole 4 us symbols.
  uint16_t IRAM_ATTR duration(uint32_t rate, uint32_t length) {
    uint32_t bits = (length << 3U) & 0xffffU;
    if(isOfdm(rate)) { bits = (bits + 22U) & 0xffffU; }
    uint32_t time = ((rates[rate].airtime * bits) + 0x3ffffU) >> 18U;
    if(isOfdm(rate)) { time = (time + 3U) & ~3U; }
    return static_cast<uint16_t>(time);
  }

  inline __attribute__((always_inline)) uint32_t sifs(uint32_t rate) { return isOfdm(rate) ? 16U : 10U; }

}  // namespace

extern "C" {

// A basic rate set holding all of allBasicRates resets the table. Otherwise the OFDM rates send
// their RTS at a DSSS rate instead: 6, 9 and 12 Mbit/s at 2, the faster ones at 11 Mbit/s,
// with a short preamble in mode 1.
uint32_t RC_SetBasicRate(uint32_t basicRates, uint32_t mode) {
  if((basicRates & allBasicRates) == allBasicRates) {
    memcpy_P(rates, defaultRates, sizeof(rates));
    return 0U;
  }
  const bool shortPreamble = mode == 1U;
  const uint8_t slow = shortPreamble ? 5U : 1U;
  const uint8_t quick = shortPreamble ? 7U : 3U;
  rates[11].rtsRate = slow;
  rates[15].rtsRate = slow;
  rates[10].rtsRate = slow;
  rates[14].rtsRate = quick;
  rates[9].rtsRate = quick;
  rates[13].rtsRate = quick;
  rates[8].rtsRate = quick;
  rates[12].rtsRate = quick;
  return 0U;
}

uint8_t IRAM_ATTR RC_GetAckRate(uint32_t rate) { return rates[rate].ackRate; }

uint8_t IRAM_ATTR RC_GetRtsRate(uint32_t rate) { return rates[rate].rtsRate; }

uint16_t IRAM_ATTR RC_GetAckTime(uint32_t rate) { return ackTimes[rates[rate].ackRate]; }

// A frame's preamble, its length bytes, SIFS and extra microseconds at rate.
uint16_t IRAM_ATTR RC_GetCtsTime(uint32_t rate, uint32_t length, uint32_t extra) {
  return static_cast<uint16_t>(extra + duration(rate, length) + preamble(rate) + sifs(rate));
}

// A 32-byte block ACK at the ACK rate of rate, with its preamble and SIFS.
uint16_t IRAM_ATTR RC_GetBlockAckTime(uint32_t rate) {
  const uint32_t ackRate = rates[rate].ackRate;
  return static_cast<uint16_t>(duration(ackRate, 32U) + sifs(ackRate) + preamble(ackRate));
}

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
