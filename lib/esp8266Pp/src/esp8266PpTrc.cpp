#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp trc.o, in source: the rate control state of each peer and the choice of the
// rate schedule a frame goes out with. A peer walks a table of schedules, fastest first: the
// averaged share of frames that got through on their first tries moves it up when it clears the
// schedule's threshold plus an RSSI margin and the probe interval has passed, and down when it
// falls short or a run of frames needs many retries.
#ifndef NONOSDK22x_190703
#error "esp8266PpTrc replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266PpTypes.hpp"

extern "C" {
#include <ets_sys.h>

extern uint8_t g_ic[];
extern LmacConfMib lmacConfMib;

uint8_t bit_popcount(uint32_t value);
int ets_memcmp(const void* first, const void* second, size_t length);
void ets_bzero(void* destination, size_t length);

uint8_t phytype2mode(uint32_t phyType, uint32_t ht);
int32_t rc_set_rate_limit_id(uint32_t mode, uint32_t interface, uint32_t fastest, uint32_t slowest);
void rcUpdatePhyMode(Trc* trc, uint32_t margin, uint32_t ht);
void rcAttach();
Trc* rcGetTrc();
void trc_onDisconnect();
void trc_onScanStart(Trc* trc);
void trc_onScanDone(Trc* trc);
Trc* rc_enable_trc(uint32_t interface, const uint8_t* node, uint32_t index, uint32_t aid);
uint8_t rc_get_mask();
void rc_disable_trc(uint32_t interface, const uint8_t* node, uint32_t index);
void rc_disable_trc_by_interface(uint32_t interface);
Trc* rc_get_sta_trc(uint32_t interface);
Trc* rc_get_trc(uint32_t interface, const uint8_t* node);
Trc* rc_get_trc_by_index(uint32_t index);
int32_t rc_only_sta_trc();
void rcUpdateTxDone(Trc* trc, TxControl* control);
void rcUpdateRxDone(Trc* trc, const uint8_t* rssi);
void rcUpdateDataRxDone();
void rcGetSched(Trc* trc, TxControl* control);
void rcGetRate(Trc* trc, TxControl* control);
uint32_t rcReachRetryLimit(const TxControl* control);
uint32_t trc_NeedRTS(const EsfBuf* buffer);
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  constexpr size_t peers = 9U;
  constexpr size_t modes = 5U;
  constexpr size_t interfaces = 2U;
  constexpr uint32_t nodeLength = 6U;
  constexpr int8_t noRssi = 127;
  constexpr uint32_t phyCck = 0U;
  constexpr uint32_t phyOfdm = 1U;
  constexpr uint32_t initialProbeInterval = 500000U;
  constexpr uint32_t longestProbeInterval = 4000000U;
  constexpr uint32_t lowerHoldoff = 100000U;
  constexpr uint32_t updatePeriod = 100000U;
  constexpr uint32_t updateFrames = 100U;
  constexpr uint32_t retryRunLimit = 10U;
  constexpr int strongRssi = 25;

  // Trc flags.
  constexpr uint8_t flagNoRx = 1U << 0U;
  constexpr uint8_t flagNoTx = 1U << 2U;
  constexpr uint8_t flagFixedRate = 1U << 6U;

  // TxControl flags.
  constexpr uint32_t frameDefault = 1U << 0U;
  constexpr uint32_t frameInterface = 1U << 1U;
  constexpr uint32_t frameFallback = 1U << 7U;
  constexpr uint32_t frameLowest = 1U << 8U;
  constexpr uint32_t frameData = 1U << 9U;
  constexpr uint32_t frameSingle = (1U << 17U) | (1U << 27U);
  constexpr uint32_t frameRated = 1U << 18U;
  constexpr uint32_t frameOwnRate = 1U << 28U;
  constexpr uint32_t frameNoLegacy = 1U << 31U;

  enum : uint8_t { statusAcked = 1U,
                   statusFailed = 2U,
                   statusDropped = 3U,
  };

  // g_ic: the interfaces whose rate is fixed, that rate, the legacy-rate switch and the
  // interfaces whose schedules keep to rateLimits.
  constexpr uint32_t gLegacyRates = 0x1f9U;
  constexpr uint32_t gFixedRateMask = 0x1faU;
  constexpr uint32_t gFixedRate = 0x1fbU;
  constexpr uint32_t gRateLimitMask = 0x1feU;

  alignas(4) const char unknownText[] PROGMEM = "==dl\n";
  alignas(4) const char mismatchText[] PROGMEM = "add mismatch\n";
  alignas(4) const char addText[] PROGMEM = "add %d\n";
  alignas(4) const char rmText[] PROGMEM = "rm %d\n";
  alignas(4) const char rmMismatchText[] PROGMEM = "rm mis\n";

  // The fastest and slowest place in its table a schedule may take; 0 is the fastest.
  struct Limit {
    uint8_t fastest;
    uint8_t slowest;
  };

  // Per mode and interface; slowestOfMode is the slowest place each mode has.
  constexpr uint8_t slowestOfMode[modes] = { 3U, 10U, 11U, 7U, 8U };
  Limit rateLimits[modes][interfaces] = { { { 0U, 3U }, { 0U, 3U } }, { { 0U, 10U }, { 0U, 10U } }, { { 0U, 11U }, { 0U, 11U } }, { { 0U, 7U }, { 0U, 7U } }, { { 0U, 8U }, { 0U, 8U } } };

  // clang-format off
  RateSched singleSched = {{{11U, 2U}, {11U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0U, 0U, 0U};
  RateSched ofdmHtScheds[8] = {
    {{{12U, 2U}, {8U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x72U, 0U, 0U},
    {{{8U, 2U}, {13U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x65U, 0U, 0U},
    {{{13U, 2U}, {9U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x5cU, 0U, 0U},
    {{{9U, 2U}, {14U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x58U, 0U, 0U},
    {{{14U, 2U}, {10U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x52U, 0U, 0U},
    {{{10U, 2U}, {15U, 2U}, {11U, 2U}, {11U, 5U}}, 11U, 0x4bU, 0U, 0U},
    {{{15U, 2U}, {11U, 2U}, {11U, 2U}, {11U, 5U}}, 11U, 0x38U, 0U, 0U},
    {{{11U, 2U}, {11U, 2U}, {11U, 2U}, {11U, 5U}}, 11U, 0x40U, 0U, 0U},
  };
  RateSched ofdmScheds[11] = {
    {{{12U, 2U}, {8U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x72U, 0U, 0U},
    {{{8U, 2U}, {13U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x65U, 0U, 0U},
    {{{13U, 2U}, {9U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x5cU, 0U, 0U},
    {{{9U, 2U}, {14U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x58U, 0U, 0U},
    {{{14U, 2U}, {10U, 2U}, {11U, 2U}, {0U, 5U}}, 11U, 0x52U, 0U, 0U},
    {{{10U, 2U}, {11U, 2U}, {5U, 2U}, {0U, 5U}}, 11U, 0x4bU, 0U, 0U},
    {{{15U, 2U}, {11U, 2U}, {5U, 2U}, {0U, 5U}}, 11U, 0x38U, 0U, 0U},
    {{{11U, 2U}, {5U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x40U, 0U, 0U},
    {{{6U, 2U}, {5U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x39U, 0U, 0U},
    {{{5U, 2U}, {0U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x39U, 0U, 0U},
    {{{0U, 2U}, {0U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x00U, 0U, 0U},
  };
  RateSched cckScheds[4] = {
    {{{7U, 2U}, {6U, 2U}, {5U, 2U}, {0U, 5U}}, 11U, 0x40U, 0U, 0U},
    {{{6U, 2U}, {5U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x39U, 0U, 0U},
    {{{5U, 2U}, {0U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x39U, 0U, 0U},
    {{{0U, 2U}, {0U, 2U}, {0U, 2U}, {0U, 5U}}, 11U, 0x00U, 0U, 0U},
  };
  // The RSSI a rate needs before its margin counts; 0xff for the rates without one.
  const uint8_t marginFloor[32] = {
    0xffU, 10U, 11U, 14U, 0xffU, 10U, 11U, 14U, 26U, 16U, 11U, 8U, 29U, 21U, 13U, 9U,
    8U, 11U, 13U, 16U, 21U, 26U, 29U, 33U, 8U, 11U, 13U, 16U, 21U, 26U, 29U, 33U,
  };
  // clang-format on

  constexpr size_t ofdmFallback = 7U;
  constexpr size_t cckLowest = 3U;

  uint32_t updates;
  uint8_t peerMask;
  uint8_t interfacePeers[interfaces];
  Trc trcs[peers];

  inline __attribute__((always_inline)) uint32_t macClock() { return *reinterpret_cast<volatile uint32_t*>(0x3ff20c00U); }

  inline __attribute__((always_inline)) uint32_t triesOf(const TxControl* control) { return (control->info >> 4U) & 0xfU; }

  inline __attribute__((always_inline)) uint32_t since(uint32_t now, uint32_t then) { return now < then ? now - then - 1U : now - then; }

  inline __attribute__((always_inline)) const Limit& limitOf(const Trc* trc) {
    return rateLimits[phytype2mode(trc->phyType & 0xffU, trc->ht)][trc->interface];
  }

  // The average of an RSSI sample with the previous one, folded a quarter into the running
  // average; the first sample of either starts it.
  inline __attribute__((always_inline)) int8_t smoothed(int8_t average, int8_t sample) {
    if(average == noRssi) { return sample; }
    const int32_t sum = (static_cast<int32_t>(sample) + (3 * static_cast<int32_t>(average))) * 4;
    return static_cast<int8_t>(sum / 16);
  }

  uint8_t IRAM_ATTR rc11GRate2SchedIdx(uint32_t rate) {
    static const uint8_t places[16] = { 10U, 9U, 8U, 0xffU, 0xffU, 9U, 8U, 0xffU, 1U, 3U, 5U, 7U, 0U, 2U, 4U, 6U };
    return rate < 16U ? places[rate] : 0xffU;
  }

  uint8_t IRAM_ATTR rc11BRate2SchedIdx(uint32_t rate) {
    static const uint8_t places[8] = { 3U, 2U, 1U, 0U, 0xffU, 2U, 1U, 0U };
    return rate < 8U ? places[rate] : 0xffU;
  }

  void IRAM_ATTR rcClearCurSched(Trc* trc) {
    trc->current->probing = 0U;
    trc->frames = 0U;
    trc->attempts = 0U;
    trc->done = 0U;
    trc->success = 0U;
    trc->successAvg = 0U;
    trc->retryRun = 0U;
    trc->probeInterval = initialProbeInterval;
  }

  // Moves steps places slower, no further than the limit of the peer's interface or RSSI.
  void IRAM_ATTR rcLowerSched(Trc* trc, uint32_t steps) {
    rcClearCurSched(trc);
    uint32_t slowest = trc->slowestIndex;
    if(((static_cast<uint32_t>(g_ic[gRateLimitMask]) >> trc->interface) & 1U) != 0U) {
      slowest = limitOf(trc).slowest;
    } else if(trc->rxRssi > strongRssi || trc->rxRssiAvg > strongRssi) {
      slowest = trc->slowestStrongIndex;
    }
    RateSched* const current = trc->current;
    trc->current = static_cast<int32_t>(slowest) < static_cast<int32_t>(current->index + steps) ? &trc->table[slowest] : current + steps;
    trc->loweredAt = macClock();
  }

  void IRAM_ATTR rcTxUpdatePer(Trc* trc, uint32_t tries) {
    trc->frames += 1U;
    trc->attempts += tries + (tries > trc->current->steps[0].tries ? 2U : 1U);
    if(tries >= 6U) {
      trc->retryRun = static_cast<uint8_t>(trc->retryRun + 1U);
    } else if(tries < 3U) {
      trc->retryRun = 0U;
    }
    if(trc->retryRun > retryRunLimit) { rcLowerSched(trc, 1U); }
  }

  // Half the RSSI above the rate's floor, scaled by three, at most 32.
  uint32_t IRAM_ATTR rssi_margin(uint32_t rssi, uint32_t rate) {
    uint32_t margin = rssi;
    if(rate < 32U && marginFloor[rate] != 0xffU) {
      const uint32_t floor = marginFloor[rate];
      margin = (rssi <= floor || rssi == 0xffU) ? 0U : (((rssi - floor) >> 1U) * 3U) & 0xffU;
    }
    return margin > 32U ? 32U : margin;
  }

  inline __attribute__((always_inline)) uint32_t marginOf(const Trc* trc) {
    return (rssi_margin(static_cast<uint8_t>(trc->txRssiAvg), trc->current->steps[0].rate) >> 1U) & 0xffU;
  }

  // Whether the averaged success clears what the current schedule needs to move up.
  bool IRAM_ATTR canRaise(const Trc* trc) {
    const uint32_t average = trc->successAvg;
    const uint32_t margin = marginOf(trc);
    const uint32_t threshold = trc->current->threshold;
    if(threshold == 0U) { return 90U - margin < average; }
    if(threshold <= 64U) { return 100U - margin < average; }
    return 110U - margin < average && threshold - margin + 2U < average;
  }

  void IRAM_ATTR raise(Trc* trc) {
    rcClearCurSched(trc);
    const uint32_t fastest = ((static_cast<uint32_t>(g_ic[gRateLimitMask]) >> trc->interface) & 1U) != 0U ? limitOf(trc).fastest : trc->fastestIndex;
    const RateSched* const current = trc->current;
    if(fastest < current->index) {
      RateSched* const next = trc->current - 1;
      trc->current = next;
      next->probing |= 1U;
      trc->raisedAt = macClock();
    }
  }

  // index, moved inside limit; rc_set_rate_limit_id keeps a limit inside its mode's table.
  inline __attribute__((always_inline)) uint32_t clamp(uint32_t index, const Limit& limit) {
    if(index < limit.fastest) { return limit.fastest; }
    if(limit.slowest < index) { return limit.slowest; }
    return index;
  }

  // A step up once the probe interval passed, else, while probing or every fourth update, a step
  // down when the success average falls short of the schedule's threshold.
  inline __attribute__((always_inline)) void step(Trc* trc, uint32_t now) {
    const uint32_t sinceRaise = since(now, trc->raisedAt);
    RateSched* const current = trc->current;
    if(canRaise(trc) && trc->probeInterval < sinceRaise) {
      raise(trc);
    } else if((current->probing & 1U) != 0U || (updates & 3U) == 0U) {
      const int32_t needed = static_cast<int32_t>(current->threshold) - static_cast<int32_t>(marginOf(trc));
      if(static_cast<int32_t>(trc->successAvg) < needed) {
        if((current->probing & 1U) != 0U && trc->probeInterval <= longestProbeInterval) { trc->probeInterval <<= 1U; }
        if(since(now, trc->loweredAt) > lowerHoldoff) { rcLowerSched(trc, 1U); }
      } else if((current->probing & 1U) != 0U) {
        current->probing &= 0xfeU;
        trc->probeInterval = initialProbeInterval;
      }
    }
  }

  // Every 100 frames or 100 ms: the success share since the last update, then a step up, a step
  // down or none, and the schedule kept inside the interface's limits.
  void IRAM_ATTR rcUpdateRate(Trc* trc) {
    const uint32_t now = macClock();
    const uint32_t elapsed = since(now, trc->updatedAt);
    if(trc->attempts == 0U || (trc->done < updateFrames && elapsed < updatePeriod)) { return; }
    trc->updatedAt = now;
    ++updates;
    const uint32_t success = static_cast<uint8_t>((trc->frames << 7U) / trc->attempts);
    trc->success = static_cast<uint8_t>(success);
    if(trc->successAvg == 0U) {
      const uint32_t start = ((trc->current->threshold * 3U + 128U) >> 2U) & 0xffU;
      trc->successAvg = static_cast<uint8_t>(start < success ? (success + start) >> 1U : start);
    } else {
      trc->successAvg = static_cast<uint8_t>((success + trc->successAvg) >> 1U);
      step(trc, now);
    }
    trc->frames = 0U;
    trc->attempts = 0U;
    trc->done = 0U;
    trc->current = &trc->table[clamp(trc->current->index, limitOf(trc))];
  }

  void indexTable(RateSched* table, size_t count) {
    for(size_t i = 0U; i < count; ++i) { table[i].index = static_cast<uint8_t>(i); }
  }

  // The place a new peer starts at: further down the table the weaker its margin.
  uint32_t startIndex(uint32_t margin, uint32_t ht) {
    const int32_t signedMargin = static_cast<int32_t>(margin);
    uint32_t index = 0U;
    if(signedMargin < 12) {
      index = 10U;
    } else if(signedMargin <= 16) {
      index = 5U;
    } else if(signedMargin <= 21) {
      index = 3U;
    } else if(signedMargin < 30) {
      index = 2U;
    }
    if(ht != 0U && index >= 8U) { index = 7U; }
    return index;
  }

}  // namespace

extern "C" {

uint8_t phytype2mode(uint32_t phyType, uint32_t ht) {
  uint8_t mode = static_cast<uint8_t>(phyType < 3U ? phyType : 2U);
  if(ht != 0U && phyType != 0U) { mode = static_cast<uint8_t>(mode + 2U); }
  return mode;
}

// Sets the fastest and slowest place an interface's schedules may take in mode; 0xff for both
// restores the whole table. -1 for a bad interface or range, -2 for a bad mode.
int32_t rc_set_rate_limit_id(uint32_t mode, uint32_t interface, uint32_t fastest, uint32_t slowest) {
  if(interface >= interfaces) { return -1; }
  if(mode >= modes) { return -2; }
  Limit& limit = rateLimits[mode][interface];
  if(fastest == 0xffU && slowest == 0xffU) {
    limit = { 0U, slowestOfMode[mode] };
    return 0;
  }
  if(slowest < fastest || slowest > slowestOfMode[mode]) { return -1; }
  limit = { static_cast<uint8_t>(fastest), static_cast<uint8_t>(slowest) };
  return 0;
}

// Picks the peer's table for its PHY type, ht and RSSI margin, and starts it over.
void rcUpdatePhyMode(Trc* trc, uint32_t margin, uint32_t ht) {
  trc->margin = static_cast<uint8_t>(margin);
  RateSched* fallback = &cckScheds[cckLowest];
  if(trc->phyType == phyOfdm) {
    trc->fastestIndex = 0U;
    trc->slowestStrongIndex = 7U;
    trc->rateToIndex = rc11GRate2SchedIdx;
    trc->slowestIndex = ht != 0U ? 7U : 10U;
    trc->table = ht != 0U ? ofdmHtScheds : ofdmScheds;
    trc->current = &trc->table[clamp(startIndex(margin, ht), rateLimits[phytype2mode(trc->phyType, ht)][trc->interface])];  // NOLINT(clang-analyzer-security.ArrayBound): rc_set_rate_limit_id keeps a limit inside its table
    fallback = ht != 0U ? &ofdmHtScheds[ofdmFallback] : &ofdmScheds[ofdmFallback];
  } else {
    uint32_t index = cckLowest;
    if(trc->phyType == phyCck) {
      const Limit& limit = rateLimits[phytype2mode(phyCck, 0U)][trc->interface];
      if(limit.fastest >= 4U) {
        index = limit.fastest;
      } else if(limit.slowest < cckLowest) {
        index = limit.slowest;
      }
    }
    trc->fastestIndex = 0U;
    trc->slowestIndex = cckLowest;
    trc->slowestStrongIndex = cckLowest;
    trc->rateToIndex = rc11BRate2SchedIdx;
    trc->table = cckScheds;
    trc->current = &cckScheds[index];  // NOLINT(clang-analyzer-security.ArrayBound): rc_set_rate_limit_id keeps a limit inside its table
  }
  trc->ht = static_cast<uint8_t>(ht);
  trc->fallback = fallback;
  rcClearCurSched(trc);
  trc->txRssi = noRssi;
  trc->txRssiAvg = noRssi;
  trc->rxRssi = noRssi;
  trc->rxRssiAvg = noRssi;
}

void rcAttach() {
  peerMask = 0U;
  ets_bzero(interfacePeers, sizeof(interfacePeers));
  indexTable(ofdmScheds, sizeof(ofdmScheds) / sizeof(ofdmScheds[0]));
  indexTable(ofdmHtScheds, sizeof(ofdmHtScheds) / sizeof(ofdmHtScheds[0]));
  indexTable(cckScheds, sizeof(cckScheds) / sizeof(cckScheds[0]));
}

Trc* rcGetTrc() { return trcs; }

void trc_onDisconnect() {}

void trc_onScanStart(Trc* trc) {
  if(trc != nullptr) { trc->flags = static_cast<uint8_t>(static_cast<uint32_t>(trc->flags) | flagNoRx | flagNoTx); }
}

void trc_onScanDone(Trc* trc) {
  if(trc != nullptr) { trc->flags = static_cast<uint8_t>(static_cast<uint32_t>(trc->flags) & ~static_cast<uint32_t>(flagNoRx | flagNoTx)); }
}

// Takes slot index for the peer node on interface; a slot already taken must hold the same peer
// on the same interface.
Trc* rc_enable_trc(uint32_t interface, const uint8_t* node, uint32_t index, uint32_t aid) {
  uint8_t& owned = interfacePeers[interface];
  Trc* const trc = &trcs[index];
  if(((static_cast<uint32_t>(peerMask) >> index) & 1U) != 0U && (((static_cast<uint32_t>(owned) >> index) & 1U) == 0U || ets_memcmp(trc->node, node, nodeLength) != 0)) {
    sdkPrintf(mismatchText);
    return nullptr;
  }
  const uint8_t bit = static_cast<uint8_t>(1U << index);
  owned |= bit;
  peerMask |= bit;
  ets_bzero(trc, sizeof(Trc));
  trc->interface = static_cast<uint8_t>(interface);
  trc->index = static_cast<uint8_t>(index);
  trc->aid = static_cast<uint16_t>(aid);
  ets_memcpy(trc->node, node, nodeLength);
  sdkPrintf(addText, index);
  return trc;
}

uint8_t rc_get_mask() { return peerMask; }

void rc_disable_trc(uint32_t interface, const uint8_t* /*node*/, uint32_t index) {
  uint8_t& owned = interfacePeers[interface];
  if(((static_cast<uint32_t>(owned) >> index) & 1U) == 0U) {
    sdkPrintf(rmMismatchText);
    return;
  }
  const uint8_t keep = static_cast<uint8_t>(~(1U << index));
  owned &= keep;
  peerMask &= keep;
  sdkPrintf(rmText, index);
}

void rc_disable_trc_by_interface(uint32_t interface) {
  peerMask ^= interfacePeers[interface];
  interfacePeers[interface] = 0U;
}

// The interface's one peer, or nullptr when it has none or several.
Trc* rc_get_sta_trc(uint32_t interface) {
  const uint32_t owned = interfacePeers[interface];
  if(bit_popcount(owned) != 1U) { return nullptr; }
  return &trcs[__builtin_ctz(owned)];
}

Trc* rc_get_trc(uint32_t interface, const uint8_t* node) {
  uint32_t owned = interfacePeers[interface];
  while(owned != 0U) {
    const uint32_t index = static_cast<uint32_t>(__builtin_ctz(owned));
    if(ets_memcmp(trcs[index].node, node, nodeLength) == 0) { return &trcs[index]; }
    owned &= ~(1U << index);
  }
  return nullptr;
}

Trc* rc_get_trc_by_index(uint32_t index) { return ((static_cast<uint32_t>(peerMask) >> (index & 31U)) & 1U) != 0U ? &trcs[index] : nullptr; }

// The interface of the one peer there is, or -1 when there are none or several.
int32_t rc_only_sta_trc() {
  if(bit_popcount(peerMask) != 1U) { return -1; }
  return interfacePeers[0] == 0U ? 1 : 0;
}

// Counts a sent frame of the current schedule, and an acknowledged one's ACK RSSI.
// cppcheck-suppress constParameterPointer ; the SDK's prototype
void IRAM_ATTR rcUpdateTxDone(Trc* trc, TxControl* control) {
  if(trc == nullptr || trc->current == nullptr || control->sched != trc->current) { return; }
  trc->done += 1U;
  if(control->status == statusAcked) {
    const int8_t sample = static_cast<int8_t>(control->ackRssi);
    if((trc->flags & flagNoTx) == 0U && sample != noRssi) {
      const int8_t previous = trc->txRssi;
      trc->txRssi = sample;
      const int8_t paired = previous == noRssi ? 0 : static_cast<int8_t>((static_cast<int32_t>(sample) + previous) >> 1);  // NOLINT(bugprone-signed-bitwise): the SDK's arithmetic shift, rounding down
      trc->txRssiAvg = smoothed(trc->txRssiAvg, paired);
    }
    rcTxUpdatePer(trc, triesOf(control));
  } else if(control->status == statusFailed || control->status == statusDropped) {
    rcTxUpdatePer(trc, trc->current->failTries);
  }
}

void IRAM_ATTR rcUpdateRxDone(Trc* trc, const uint8_t* rssi) {
  const int8_t sample = static_cast<int8_t>(rssi[0]);
  if(trc == nullptr || (trc->flags & flagNoRx) != 0U) { return; }
  const int8_t previous = trc->rxRssi;
  trc->rxRssi = sample;
  int8_t paired = 0;
  int8_t first = sample;
  if(previous != noRssi) {
    paired = static_cast<int8_t>((static_cast<int32_t>(sample) + previous) >> 1);  // NOLINT(bugprone-signed-bitwise): the SDK's arithmetic shift, rounding down
    first = paired;
  }
  trc->rxRssiAvg = trc->rxRssiAvg == noRssi ? first : smoothed(trc->rxRssiAvg, paired);
}

void IRAM_ATTR rcUpdateDataRxDone() {}

// Chooses the schedule a frame goes out with, and its first rate.
void IRAM_ATTR rcGetSched(Trc* trc, TxControl* control) {
  RateSched* sched = &cckScheds[cckLowest];
  if(trc != nullptr && trc->current != nullptr) {
    const uint32_t flags = control->flags;
    if((flags & frameLowest) != 0U) {
      sched = &cckScheds[cckLowest];  // cppcheck-suppress redundantAssignment ; one of the choices, as the others
    } else if((flags & frameFallback) != 0U) {
      sched = trc->fallback;
    } else if((flags & frameData) != 0U) {
      rcUpdateRate(trc);
      sched = trc->current;
      control->flags |= frameRated;
    } else if((flags & frameSingle) != 0U && trc->phyType != phyCck) {
      sched = &singleSched;
    } else {
      sched = trc->fallback;
    }
  } else {
    const uint32_t flags = control->flags;
    if((flags & frameDefault) != 0U) {
      sched = &ofdmHtScheds[ofdmFallback];
    } else if(g_ic[gLegacyRates] == 1U && (flags & (frameFallback | frameNoLegacy)) == 0U && (trc == nullptr || trc->phyType != phyCck)) {
      sched = &ofdmScheds[ofdmFallback];
    }
  }
  control->sched = sched;
  if(sched == nullptr) { sdkPrintf(unknownText); }
  const uint32_t flags = control->flags;
  if(trc != nullptr && (trc->flags & flagFixedRate) != 0U && (flags & frameData) != 0U) {
    control->rate = trc->fixedRate;
  } else if(((static_cast<uint32_t>(g_ic[gFixedRateMask]) >> ((flags & frameInterface) != 0U ? 1U : 0U)) & 1U) != 0U) {
    control->rate = g_ic[gFixedRate];
  } else if(sched != nullptr) {
    control->rate = sched->steps[0].rate;
  }
}

// The rate for the frame's next try: the step its tries so far have reached.
// cppcheck-suppress constParameterPointer ; the SDK's prototype
void IRAM_ATTR rcGetRate(Trc* trc, TxControl* control) {
  const uint32_t flags = control->flags;
  if((flags & frameOwnRate) != 0U) { return; }
  const int32_t tries = static_cast<int32_t>(triesOf(control));
  const RateSched* const sched = control->sched;
  const bool fixed = ((static_cast<uint32_t>(g_ic[gFixedRateMask]) >> ((flags & frameInterface) != 0U ? 1U : 0U)) & 1U) != 0U;
  uint8_t spent = 0U;
  for(const RateStep& step : sched->steps) {
    spent = static_cast<uint8_t>(spent + step.tries);
    if(tries < spent) {
      if(trc != nullptr && (trc->flags & flagFixedRate) != 0U && (flags & frameData) != 0U) {
        control->rate = trc->fixedRate;
      } else if(fixed) {
        control->rate = g_ic[gFixedRate];
      } else {
        control->rate = tries < static_cast<int32_t>(lmacConfMib.longRetryLimit) - 2 ? step.rate : sched->steps[3].rate;
      }
      return;
    }
  }
  control->rate = fixed ? g_ic[gFixedRate] : sched->steps[3].rate;
}

uint32_t IRAM_ATTR rcReachRetryLimit(const TxControl* control) { return triesOf(control) >= lmacConfMib.longRetryLimit ? 1U : 0U; }

// Whether a frame of this length needs RTS at its rate.
uint32_t IRAM_ATTR trc_NeedRTS(const EsfBuf* buffer) {
  const uint32_t length = static_cast<uint32_t>(buffer->headerLength) + buffer->length;
  uint32_t threshold = 0U;
  switch(reinterpret_cast<const TxControl*>(buffer->control)->rate) {
    case 0U:
      threshold = 625U;
      break;
    case 1U:
    case 5U:
      threshold = 1000U;
      break;
    case 10U:
    case 17U:
    case 25U:
      threshold = 1120U;
      break;
    case 11U:
    case 16U:
    case 24U:
      threshold = 700U;
      break;
    case 15U:
      threshold = 1050U;
      break;
    default:
      threshold = lmacConfMib.rtsThreshold;
      break;
  }
  return static_cast<int32_t>(threshold) < static_cast<int32_t>(length) ? 1U : 0U;
}

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
