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
  uint8_t probing;
};

// The control block of a frame buffer as rate control reads it: the frame's flags, the tries
// spent (high nibble), the rate chosen, the ACK's RSSI, the transmit status and the schedule.
struct TxControl {
  uint32_t flags;
  uint8_t tries;
  uint8_t reserved[3];
  uint8_t rate;
  uint8_t ackRssi;
  uint8_t reserved2[5];
  uint8_t status;
  uint8_t reserved3[12];
  RateSched* sched;
};

struct EsfBuf {
  void* pbuf;
  DmaDescriptor* first;
  DmaDescriptor* last;
  uint16_t descriptors;
  uint16_t reserved;
  uint8_t* data;
  uint16_t headerLength;
  uint16_t length;
  uint8_t reserved2[8];
  EsfBuf* next;
  uint32_t* control;
};

// The rate control state of one peer. phyType is 0 for an 11b peer and 1 for any other. RSSI
// values are 127 until the first sample. The three bounds are places in table, 0 the fastest:
// fastestIndex the fastest a raise may reach, slowestIndex the slowest a lowering may reach,
// slowestStrongIndex the slowest while the peer is heard strongly.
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
  uint8_t reserved2[2];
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

static_assert(sizeof(RateSched) == 12U, "the SDK's schedule is 12 bytes");
static_assert(offsetof(TxControl, status) == 15U && offsetof(TxControl, sched) == 28U, "the SDK's control block layout");
static_assert(sizeof(EsfBuf) == 40U && offsetof(EsfBuf, control) == 36U, "the SDK's buffer layout");
static_assert(offsetof(Trc, flags) == 20U && offsetof(Trc, node) == 26U && offsetof(Trc, aid) == 32U, "the SDK's trc layout");
static_assert(offsetof(Trc, probeInterval) == 88U && offsetof(Trc, rateToIndex) == 108U, "the SDK's trc layout");
static_assert(offsetof(Trc, index) == 118U && sizeof(Trc) == 124U, "the SDK's trc layout");

#endif  // ARDUINO_ARCH_ESP8266
