#pragma once

// The structures the SDK's libpp objects share: frame buffers, their transmit control block and
// the rate control state of a peer. The layouts are the SDK's, so the offsets are asserted.
#ifdef ARDUINO_ARCH_ESP8266

#include <stddef.h>
#include <stdint.h>

// The MAC's DMA descriptor: size and flags, the buffer, the next descriptor.
struct DmaDescriptor {
  uint32_t control;
  uint8_t* buffer;
  DmaDescriptor* next;
};

// One step of a rate schedule: a rate index and the tries spent on it.
struct RateStep {
  uint8_t rate;
  uint8_t tries;
};

// A rate schedule: four steps tried in order, the tries a failed frame counts, the averaged
// success the schedule needs to be kept, its place in its table and whether it is being probed.
struct RateSched {
  RateStep steps[4];
  uint8_t failTries;
  uint8_t threshold;
  uint8_t index;
  uint8_t reserved;
};

// The control block of a frame buffer: the frame's flags; in info the tries spent (bits 4..7), the
// short and long retries (8..13, 14..19), the access category (20..22) and the NAV (23..31); the
// rate chosen, the ACK's RSSI, the airtime, the hardware key entry (bit 7: the soft AP's), the
// cipher (bits 0..3), the version of the key its packet number belongs to, the transmit status, a
// bit for each transmit callback to call, a group frame held for the next DTIM (bit 0 of psFlags),
// when the frame was queued and its rate schedule.
struct TxControl {
  uint32_t flags;
  uint32_t info;
  uint8_t rate;
  uint8_t ackRssi;
  uint16_t airtime;
  uint8_t keyEntry;
  uint8_t cipher;
  uint8_t keyVersion;
  uint8_t status;
  uint32_t callbacks;
  uint32_t psFlags;
  uint32_t queuedAt;
  RateSched* sched;
};

struct Trc;

// A frame buffer: its pbuf, DMA descriptors and data, the lengths of its header and frame, the
// frequency offset a received frame came with, its peer's rate control, the next buffer of a list
// and its control block.
struct EsfBuf {
  void* pbuf;
  DmaDescriptor* first;
  DmaDescriptor* last;
  uint16_t descriptors;
  uint16_t reserved;
  uint8_t* data;
  uint16_t headerLength;
  uint16_t length;
  int16_t freqOffset;
  uint8_t reserved2[2];
  Trc* trc;
  EsfBuf* next;
  uint32_t* control;
};

inline __attribute__((always_inline)) TxControl* controlOf(const EsfBuf* buffer) { return reinterpret_cast<TxControl*>(buffer->control); }

// The rate control state of one peer. phyType is 0 for an 11b peer and 1 for any other. RSSI
// values are 127 until the first sample. The three bounds are places in table, 0 the fastest:
// fastestIndex the fastest a raise may reach, slowestIndex the slowest a lowering may reach,
// slowestStrongIndex the slowest while the peer is heard strongly. settling is set from the
// peer's start, and from every move up, until a place carries its frames.
struct Trc {
  int8_t txRssi;
  int8_t txRssiAvg;
  int8_t rxRssi;
  int8_t rxRssiAvg;
  uint8_t fastestIndex;
  uint8_t slowestIndex;
  uint8_t retryRun;
  uint8_t fixedRate;
  uint8_t reserved[12];
  uint8_t flags;
  uint8_t margin;
  uint8_t success;
  uint8_t successAvg;
  uint8_t settling;
  uint8_t reserved2;
  uint8_t node[6];
  uint16_t aid;
  uint8_t reserved3[2];
  uint32_t attempts;
  uint32_t frames;
  uint32_t loweredAt;
  uint32_t raisedAt;
  uint32_t updatedAt;
  uint32_t done;
  uint8_t reserved4[28];
  uint32_t probeInterval;
  uint32_t phyType;
  RateSched* current;
  RateSched* fallback;
  RateSched* table;
  uint8_t (*rateToIndex)(uint32_t rate);
  uint8_t reserved5[6];
  uint8_t index;
  uint8_t interface;
  uint8_t slowestStrongIndex;
  uint8_t ht;
  uint8_t reserved6[2];
};

// lmac's configuration: the MSDU lifetime in TU, the long and short retry limits, the RTS and
// fragmentation thresholds and the basic rates.
struct LmacConfMib {
  uint32_t lifetime;
  uint32_t reserved;
  uint8_t longRetryLimit;
  uint8_t shortRetryLimit;
  uint16_t rtsThreshold;
  uint16_t fragThreshold;
  uint8_t reserved2[2];
  uint16_t slot;
  uint8_t reserved3[6];
  uint16_t basicRates;
  uint16_t rateMask;
  uint8_t reserved4[4];
};

static_assert(sizeof(RateSched) == 12U, "the SDK's schedule is 12 bytes");
static_assert(offsetof(TxControl, airtime) == 10U && offsetof(TxControl, status) == 15U && offsetof(TxControl, callbacks) == 16U && offsetof(TxControl, psFlags) == 20U, "the SDK's control block layout");
static_assert(offsetof(TxControl, queuedAt) == 24U && offsetof(TxControl, sched) == 28U, "the SDK's control block layout");
static_assert(sizeof(EsfBuf) == 40U && offsetof(EsfBuf, freqOffset) == 24U && offsetof(EsfBuf, trc) == 28U && offsetof(EsfBuf, control) == 36U, "the SDK's buffer layout");
static_assert(sizeof(LmacConfMib) == 32U && offsetof(LmacConfMib, rtsThreshold) == 10U, "the SDK's lmacConfMib layout");
static_assert(offsetof(LmacConfMib, slot) == 16U && offsetof(LmacConfMib, basicRates) == 24U, "the SDK's lmacConfMib layout");
static_assert(offsetof(Trc, flags) == 20U && offsetof(Trc, node) == 26U && offsetof(Trc, aid) == 32U, "the SDK's trc layout");
static_assert(offsetof(Trc, probeInterval) == 88U && offsetof(Trc, rateToIndex) == 108U, "the SDK's trc layout");
static_assert(offsetof(Trc, index) == 118U && sizeof(Trc) == 124U, "the SDK's trc layout");

#endif  // ARDUINO_ARCH_ESP8266
