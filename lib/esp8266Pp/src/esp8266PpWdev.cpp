#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp wdev.o, in source: the driver of the MAC. It builds the receive descriptor
// chains, hands each received frame to lmac or drops it, takes the MAC's interrupt and passes
// transmit results to lmac, and programs the MAC's addresses, BSSIDs, key table, receive filter,
// transmit queues, TSF timer and the sniffer mode, in which frames go to pp's task as headers.
#ifndef NONOSDK22x_190703
#error "esp8266PpWdev replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266MainSdk.hpp"
#include "esp8266Net80211Api.hpp"
#include "esp8266PhyApi.hpp"
#include "esp8266PpApi.hpp"
#include "esp8266PpTypes.hpp"

// wdev's state the other objects read: the descriptors the MAC may still fill, and those appended
// while one was left; the free descriptors of the A-MPDU length chain; whether the sniffer runs;
// the receive chain and the one appended to it; the descriptor that ends a chain and its buffer;
// the transmit descriptors; the A-MPDU length chain; the key entries per interface.
struct WDevCtrl {
  uint16_t rxFree;
  uint16_t rxSpare;
  uint8_t lensFree;
  uint8_t sniffer;
  uint8_t reserved[2];
  DmaDescriptor* rxHead;
  DmaDescriptor* rxTail;
  DmaDescriptor* spareHead;
  DmaDescriptor* spareTail;
  DmaDescriptor terminator;
  uint32_t terminatorBuffer;
  DmaDescriptor* txDescriptors;
  DmaDescriptor* txTail;
  DmaDescriptor* lensHead;
  DmaDescriptor* lensTail;
  uint32_t keys[2];
};

static_assert(offsetof(WDevCtrl, rxHead) == 8U && offsetof(WDevCtrl, terminator) == 24U && offsetof(WDevCtrl, txDescriptors) == 40U, "the SDK's wDevCtrl layout");
static_assert(offsetof(WDevCtrl, lensHead) == 48U && offsetof(WDevCtrl, keys) == 56U && sizeof(WDevCtrl) == 64U, "the SDK's wDevCtrl layout");

extern "C" {
#include <ets_sys.h>

extern const uint8_t ethbroadcast[];
extern WDevCtrl wDevCtrl;

void lldesc_build_chain(DmaDescriptor* descriptors, uint32_t descriptorBytes, void* buffer, uint32_t bufferBytes, uint32_t blockSize, uint32_t owner, DmaDescriptor** head,
                        DmaDescriptor** tail);
uint32_t roundup2(uint32_t value, uint32_t multiple);

void wDev_Option_Init();
void wDev_Enable_Beacon_Tsf();
void wDev_Disable_Beacon_Tsf();
void wDevForceAck6M(int32_t force);
void wDev_SetBssid(uint32_t interface, const uint8_t* bssid);
void wDev_ClearBssid(uint32_t interface);
void wdev_set_sniffer_addr(const uint8_t* mac);
void wDev_DisableTransmit(uint32_t index);
void wDev_AppendRxAmpduLensBlocks(DmaDescriptor* first, DmaDescriptor* last, uint32_t count);
}

namespace {

  // The MAC's register blocks: receive DMA, ack rates, ciphers, the MAC itself, its timers, the
  // key table and the PHY.
  constexpr uint32_t dmaBase = 0x3ff1fe00U;
  constexpr uint32_t rateBase = 0x3ff20200U;
  constexpr uint32_t cryptoBase = 0x3ff20600U;
  constexpr uint32_t macBase = 0x3ff20a00U;
  constexpr uint32_t ackTypes = 0x3ff20c98U;
  constexpr uint32_t timerBase = 0x3ff20e00U;
  constexpr uint32_t keyBase = 0x3ff21400U;
  constexpr uint32_t phyBase = 0x60009a00U;

  constexpr uint32_t keyEntries = 25U;
  constexpr uint32_t keyEntryBytes = 40U;
  constexpr uint32_t keyBytesOffset = 8U;
  constexpr uint32_t rxBlocks = 6U;
  constexpr uint32_t rxBlockBytes = 1604U;
  constexpr uint32_t rxGuardBytes = 4U;
  constexpr uint32_t txBlocks = 8U;
  constexpr uint32_t lensBlocks = 7U;
  constexpr uint32_t lensBlockBytes = 0x100U;
  constexpr uint32_t queueStride = 24U;
  constexpr uint32_t waitStride = 20U;
  constexpr uint32_t ppTaskPriority = 32U;
  constexpr uint32_t signalRxHeader = 9U;
  constexpr uint32_t rxBufferType = 8U;
  constexpr uint32_t rxGuard = 0xdeadbeefU;
  constexpr uint32_t sniffPeriodUs = 15000U;
  constexpr uint32_t longestHeaderWaitUs = 1000U;
  constexpr int16_t noFreqOffset = 0x7fff;

  // DmaDescriptor.control: its size, the length of its data, the end of a frame and the MAC's
  // ownership.
  constexpr uint32_t sizeMask = 0xfffU;
  constexpr uint32_t lengthShift = 12U;
  constexpr uint32_t lengthMask = 0xfffU << lengthShift;
  constexpr uint32_t flag29 = 1U << 29U;
  constexpr uint32_t flagEof = 1U << 30U;
  constexpr uint32_t flagOwner = 1U << 31U;

  // The MAC's interrupt causes.
  constexpr uint32_t causeLdpc = 1U << 2U;
  constexpr uint32_t causeHt40 = 1U << 3U;
  constexpr uint32_t causeRx = 1U << 8U;
  constexpr uint32_t causeCounted9 = 1U << 9U;
  constexpr uint32_t causeRtsStart = 3U << 16U;
  constexpr uint32_t causeTxStart = 1U << 18U;
  constexpr uint32_t causeTxDone = 1U << 19U;
  constexpr uint32_t causeCollisions = 1U << 20U;
  constexpr uint32_t causeCounted23 = 1U << 23U;
  constexpr uint32_t causeTimer1 = 1U << 26U;
  constexpr uint32_t causeTimer0 = 1U << 27U;
  constexpr uint32_t causeFatal = 1U << 28U;
  constexpr uint32_t causeTxTimeout = 1U << 29U;
  constexpr uint32_t causesEnabled = 0x2c9f0300U;

  // The filter bits of a received frame's header.
  constexpr uint32_t rxBit28 = 1U << 28U;
  constexpr uint32_t rxBit29 = 1U << 29U;
  constexpr uint32_t rxBit30 = 1U << 30U;
  constexpr uint32_t rxBit31 = 1U << 31U;
  constexpr uint32_t rxAggregated = 1U << 27U;

  // Where a received frame's buffer and its 802.11 frame sit, and what the sniffer posts.
  constexpr uint32_t rxHeaderBytes = 12U;
  constexpr uint32_t snifferHeaderBytes = 12U;
  constexpr uint32_t snifferManagementBytes = 128U;
  constexpr uint32_t snifferDataBytes = 60U;
  constexpr uint32_t snifferAmpduBytes = 50U;
  constexpr uint32_t snifferEntryBytes = 10U;

  alignas(4) const char sourceFile[] PROGMEM = "wdev.c";
  const char assertFormat[] = "%s %u\n";
  const char assertName[] = "dev";

  // .bss: the receive descriptors and their buffers, the status words the receive DMA writes,
  // the transmit descriptors and their buffers, the callbacks of the MAC's timers.
  DmaDescriptor rxDescriptors[rxBlocks];
  alignas(4) uint8_t rxBuffers[rxBlocks * rxBlockBytes];
  uint32_t rxStatus[2];
  DmaDescriptor txDescriptors[txBlocks];
  uint32_t txBuffers[txBlocks];
  void (*timerCallbacks[2])();

  // Counters: transmits enabled, done and collided per queue; received frames, by the filter
  // that passed them and by type; the interrupts of causes 9 and 23.
  uint32_t txEnabled[12];
  uint32_t txDone[12];
  uint32_t txCollisions[12];
  uint32_t rxFrames;
  uint32_t rxBlockAckRequests;
  uint32_t rxBlockAcks;
  uint32_t rxPsPolls;
  uint32_t rxControl;
  uint32_t rxManagement;
  uint32_t rxData;
  uint32_t rxOther;
  uint32_t rxLastBeacons;
  uint32_t rxUnknown;
  uint32_t counted9;
  uint32_t counted23;

  // Whether reception is off, and the next TBTT's TSF.
  uint8_t rxDisabled;
  uint32_t nextTbtt;

  // .data: the beacon interval in microseconds.
  uint32_t beaconInterval = 102400U;

  inline __attribute__((always_inline)) volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  // Reads a register for the read's effect alone.
  inline __attribute__((always_inline)) void touch(uint32_t address) {
    const uint32_t value = reg(address);
    static_cast<void>(value);
  }

  [[noreturn]] void IRAM_ATTR halt(uint32_t line) {
    ets_printf(assertFormat, assertName, line);
    while(true) {}
  }

  inline __attribute__((always_inline)) uint32_t eofOf(const DmaDescriptor* descriptor) { return ((descriptor->control & 0x7fffffffU) >> 30U) & 3U; }

  inline __attribute__((always_inline)) uint32_t addressLow(const uint8_t* mac) {
    return static_cast<uint32_t>(mac[0]) | (static_cast<uint32_t>(mac[1]) << 8U) | (static_cast<uint32_t>(mac[2]) << 16U) | (static_cast<uint32_t>(mac[3]) << 24U);
  }

  inline __attribute__((always_inline)) uint32_t addressHigh(const uint8_t* mac) { return static_cast<uint32_t>(mac[4]) | (static_cast<uint32_t>(mac[5]) << 8U); }

  inline __attribute__((always_inline)) uint32_t keyEntry(uint32_t entry) { return keyBase + entry * keyEntryBytes; }

  constexpr uint32_t frameHardwareKey = 1U << 6U;  // TxControl flag: the MAC encrypts the frame
  uint8_t keyVersions[keyEntries];               // 0..254

  // Before an entry's key changes: the frames made for it are stale from here on, and the one the
  // MAC may be sending is waited out.
  void changeKey(uint32_t entry) {
    if(entry >= keyEntries) { return; }
    keyVersions[entry] = static_cast<uint8_t>((keyVersions[entry] + 1U) % 255U);
    lmacAwaitStale();
  }

  inline __attribute__((always_inline)) uint32_t icWord(uint32_t offset) { return *reinterpret_cast<const uint32_t*>(g_ic + offset); }

  // Writes the channel's number into a received header's third word.
  inline __attribute__((always_inline)) void markChannel(uint8_t* header, const uint8_t* channel) {
    uint32_t* const words = reinterpret_cast<uint32_t*>(header);
    words[2] = (words[2] & 0xfff0ffffU) | ((static_cast<uint32_t>(channel[6]) & 0xfU) << 16U);
  }

  // Gives the MAC count descriptors ending at last from the receive chain: what is left of the
  // chain, or the appended chain once it runs out, which the MAC then fills next.
  void IRAM_ATTR fetchRxLink(uint32_t count, DmaDescriptor* last) {
    const uint16_t spare = wDevCtrl.rxSpare;
    wDevCtrl.rxFree = static_cast<uint16_t>(wDevCtrl.rxFree - count);
    if(wDevCtrl.rxFree >= 2U) {
      wDevCtrl.rxHead = last->next;
      last->next = nullptr;
    } else if(wDevCtrl.rxFree == 1U) {
      DmaDescriptor* const tail = wDevCtrl.rxTail;
      wDevCtrl.rxHead = last->next;
      last->next = nullptr;
      tail->next = &wDevCtrl.terminator;
    } else {
      wDevCtrl.rxSpare = 0U;
      wDevCtrl.rxFree = spare;
      DmaDescriptor* const tail = wDevCtrl.spareTail;
      wDevCtrl.rxHead = wDevCtrl.spareHead;
      wDevCtrl.spareHead = nullptr;
      wDevCtrl.rxTail = tail;
      wDevCtrl.spareTail = nullptr;
      if(spare == 1U) { tail->next = &wDevCtrl.terminator; }
      last->next = nullptr;
      reg(dmaBase + 0x208U) = reinterpret_cast<uint32_t>(wDevCtrl.rxHead);
    }
    if(static_cast<uint32_t>(wDevCtrl.rxFree) + wDevCtrl.rxSpare < 2U) {
      reg(macBase + 0x2a8U) &= 0x0fffffffU;
      reg(macBase + 0x2acU) &= 0x0fffffffU;
    }
  }

  // Takes a received frame's descriptors from the chain and gives them straight back.
  void IRAM_ATTR discardFrame(DmaDescriptor* last, uint32_t count) {
    DmaDescriptor* const first = wDevCtrl.rxHead;
    fetchRxLink(count, last);
    wDev_AppendRxBlocks(first, last, count);
  }

  void IRAM_ATTR discardAmpduLen(DmaDescriptor* last, uint32_t count) {
    DmaDescriptor* const first = wDevCtrl.lensHead;
    wDevCtrl.lensHead = last->next;
    last->next = nullptr;
    wDevCtrl.lensFree = static_cast<uint8_t>(wDevCtrl.lensFree - count);
    wDev_AppendRxAmpduLensBlocks(first, last, count);
  }

  // Wraps a received frame in a buffer for lmac: its descriptors, data, the channel, the time it
  // came and its frequency offset. Without a buffer the frame is dropped.
  void IRAM_ATTR indicateFrame(const uint8_t* channel, uint32_t /*aggregated*/, DmaDescriptor* last, uint32_t count, uint32_t timestamp, int16_t freqOffset) {
    EsfBuf* const buffer = static_cast<EsfBuf*>(esf_rx_buf_alloc(rxBufferType));
    if(buffer == nullptr) {
      discardFrame(last, count);
      return;
    }
    uint32_t* const control = buffer->control;
    control[2] = reinterpret_cast<uint32_t>(channel);
    control[1] = timestamp;
    buffer->descriptors = static_cast<uint16_t>(count);
    buffer->first = wDevCtrl.rxHead;
    buffer->last = last;
    buffer->data = wDevCtrl.rxHead->buffer;
    last->control &= ~flagEof;
    buffer->freqOffset = freqOffset;
    fetchRxLink(count, last);
    lmacRxDone(buffer);
  }

  // The PHY's frequency offset for a frame heard well enough, corrected by the station's
  // calibration unless the offset is out of range.
  int16_t IRAM_ATTR rxFreqOffset(const uint8_t* header) {
    if(static_cast<int8_t>(header[0]) <= -90 || TestStaFreqCalValOK != 1U) { return noFreqOffset; }
    const int16_t offset = static_cast<int16_t>(phy_get_bb_freqoffset());
    return (offset > 299 || offset <= -300) ? offset : static_cast<int16_t>(TestStaFreqCalValDev + offset);
  }

  // Whether a frame an interface's own filter passed is dropped, counted by type: a beacon by the
  // filter bits and whether it is the last of the burst, other management frames, PS-Polls and
  // data always go on. keep marks management frames, which go on with the receive buffers low.
  bool IRAM_ATTR dropFiltered(uint32_t flags, uint32_t frameControl, uint32_t isLast, bool& keep) {
    const uint32_t type = frameControl & 0xfU;
    if(type == 0U) {
      rxManagement++;
      keep = true;
      if((frameControl & 0xf0U) != 0x80U) { return false; }
      if((flags & rxBit28) != 0U && (flags & rxBit30) != 0U) { return isLast == 0U; }
      return (flags & rxBit29) == 0U || (flags & rxBit31) == 0U;
    }
    if(type == 4U) {
      const uint32_t subtype = frameControl & 0xf0U;
      if(subtype == 0x80U) {
        rxBlockAckRequests++;
      } else if(subtype == 0x90U) {
        rxBlockAcks++;
      } else if(subtype == 0xa0U) {
        rxPsPolls++;
        return false;
      } else {
        rxControl++;
      }
      return true;
    }
    if(type == 8U) {
      rxData++;
      rcUpdateDataRxDone();
      return false;
    }
    rxUnknown++;
    return true;
  }

  // Whether a frame only the broadcast or BSSID filters passed is dropped: probe requests,
  // actions, data and the last beacon of a burst go on. keep marks management frames.
  bool IRAM_ATTR dropOther(uint32_t frameControl, uint32_t isLast, bool& keep) {
    const uint32_t type = frameControl & 0xfU;
    bool drop = true;
    if(type == 0U) {
      const uint32_t subtype = frameControl & 0xffU;
      if(subtype == 0x40U || subtype == 0xd0U || subtype == 0xe0U) {
        drop = false;
      } else if(subtype == 0x80U) {
        drop = isLast == 0U;
        if(isLast != 0U) { rxLastBeacons++; }
      }
      keep = true;
    } else if(type == 8U) {
      drop = false;
    } else if(type != 4U) {
      rxUnknown++;
    }
    rxOther++;
    return drop;
  }

  // Decides whether a frame that came whole in one descriptor goes to lmac: by the filter that
  // passed it and its type, and whether the receive buffers run low.
  void IRAM_ATTR processRxSucData(DmaDescriptor* last, uint32_t count, uint32_t timestamp, uint32_t isLast) {
    uint8_t* const header = wDevCtrl.rxHead->buffer;  // NOLINT(clang-analyzer-core.NullDereference): the chain holds the frame the MAC reported
    const uint32_t* const words = reinterpret_cast<const uint32_t*>(header);
    const uint32_t aggregated = (words[1] >> 27U) & 1U;
    const uint8_t* const channel = chm_get_current_channel();
    if(channel == nullptr) { halt(378U); }
    const uint16_t frameControl = *reinterpret_cast<const uint16_t*>(header + rxHeaderBytes);
    markChannel(header, channel);
    const int16_t freqOffset = rxFreqOffset(header);
    bool drop = true;
    bool keep = false;
    if(aggregated == 0U) {
      const uint32_t flags = words[0];
      if((flags & (rxBit28 | rxBit29)) != 0U) {
        drop = dropFiltered(flags, frameControl, isLast, keep);
      } else if((flags & (rxBit30 | rxBit31)) != 0U) {
        drop = dropOther(frameControl, isLast, keep);
      } else {
        drop = g_ic[0x1de] != 1U;
      }
    }
    if(static_cast<uint32_t>(wDevCtrl.rxFree) + wDevCtrl.rxSpare < 2U && !keep) { drop = true; }
    if(drop || rxDisabled == 1U) {
      discardFrame(last, count);
      return;
    }
    if(((last->control & 0xffffffU) >> lengthShift) == 0U) { halt(584U); }
    indicateFrame(channel, aggregated, last, count, timestamp, freqOffset);
  }

  void IRAM_ATTR macTimerFired(uint32_t index) {
    void (*const callback)() = timerCallbacks[index];
    if(callback != nullptr) { callback(); }
  }

  // Posts a copy of a received frame's header to pp's task if its rate is one the sniffer
  // reports.
  void IRAM_ATTR postSnifferHeader(uint32_t mallocLine, uint32_t channelLine, uint32_t freeLine, uint32_t failLine, bool checkBit30) {
    const uint8_t* const header = wDevCtrl.rxHead->buffer;
    uint8_t* const copy = static_cast<uint8_t*>(pvPortMalloc(snifferHeaderBytes, sourceFile, static_cast<int32_t>(mallocLine)));
    if(copy == nullptr) { return; }
    ets_memcpy(copy, header, snifferHeaderBytes);
    const uint8_t* const channel = chm_get_current_channel();
    if(channel == nullptr) { halt(channelLine); }
    markChannel(copy, channel);
    const uint32_t* const words = reinterpret_cast<const uint32_t*>(copy);
    const uint32_t rate = words[1] & 0x7fU;
    bool wanted = (*reinterpret_cast<const uint16_t*>(copy) >> 14U) != 0U;
    if(wanted) { wanted = (words[1] & 0x80U) != 0U || rate >= 8U || (checkBit30 && (words[1] & rxBit30) != 0U); }
    if(!wanted || rate >= 32U) {
      vPortFree(copy, sourceFile, static_cast<int32_t>(freeLine));
      return;
    }
    if(pp_post2(ppTaskPriority, signalRxHeader, reinterpret_cast<uint32_t>(copy)) == 1) { vPortFree(copy, sourceFile, static_cast<int32_t>(failLine)); }
  }

  // The MAC reports a frame with an LDPC code: the sniffer takes its header.
  void IRAM_ATTR snifferRxLdpc() {
    const uint32_t state = reg(dmaBase + 0x238U) & 0xffU;
    if(state > 65U && (state & 0x80U) == 0U) { return; }
    const uint8_t* const header = wDevCtrl.rxHead->buffer;
    const uint32_t info = reinterpret_cast<const uint32_t*>(header)[1];
    if((*reinterpret_cast<const uint16_t*>(header) >> 14U) == 0U) { return; }
    if((info & 0x80U) == 0U && (info & 0x7fU) < 8U && (info & rxBit30) == 0U) { return; }
    postSnifferHeader(2016U, 2023U, 2027U, 2033U, true);
  }

  // The MAC reports a 40 MHz frame: once its first 30 microseconds passed the sniffer takes its
  // header. A frame that breaks off may never report it, so the wait has an end.
  void IRAM_ATTR snifferRxHt40() {
    const uint32_t start = reg(timerBase + 0x2fcU);
    if(reg(macBase + 0x200U) - start <= 29U) {
      do {
        if((reg(macBase + 0x21cU) & causeLdpc) != 0U) { return; }
      } while(reg(macBase + 0x200U) - start <= 29U);
    }
    if((((reg(dmaBase + 0x3d4U) & 0xffffff00U) >> 8U) & 0xffU) < 8U) { return; }
    reg(macBase + 0x270U) &= ~2U;
    const uint32_t from = reg(macBase + 0x200U);
    while((reg(macBase + 0x21cU) & causeLdpc) == 0U) {
      if(reg(macBase + 0x200U) - from > longestHeaderWaitUs) {
        reg(macBase + 0x270U) |= 2U;
        return;
      }
    }
    reg(macBase + 0x224U) = causeLdpc;
    const uint32_t state = reg(dmaBase + 0x238U) & 0xffU;
    if(state <= 65U || (state & 0x80U) != 0U) { postSnifferHeader(2076U, 2083U, 2088U, 2094U, false); }
    reg(macBase + 0x270U) |= 2U;
  }

  // Fills an A-MPDU report: for each MPDU the length chain lists, while its header lies inside the
  // first receive buffer, its length, sequence and third address.
  void IRAM_ATTR reportMpdus(uint8_t* report, const uint8_t* header, const DmaDescriptor* lens) {
    const uint8_t* payload = header + rxHeaderBytes;
    uint16_t* const reported = reinterpret_cast<uint16_t*>(report + 48);
    *reported = 0U;
    uint8_t* entry = report + snifferAmpduBytes;
    const uint8_t* length = lens->buffer;
    while(length < lens->buffer + ((lens->control & 0xffffffU) >> lengthShift) && *reported < header[9]) {
      if(*length == 0U || (*length > 224U && *length <= 252U)) {
        if(payload + 24 >= wDevCtrl.rxHead->buffer + (wDevCtrl.rxHead->control & sizeMask)) { break; }
        *reported = static_cast<uint16_t>(*reported + 1U);
        reinterpret_cast<uint16_t*>(entry)[0] = static_cast<uint16_t>((*reinterpret_cast<const uint32_t*>(length) >> 8U) & 0xfffU);
        reinterpret_cast<uint16_t*>(entry)[1] = *reinterpret_cast<const uint16_t*>(payload + 22);
        ets_memcpy(entry + 4, payload + 16, 6);
        entry += snifferEntryBytes;
        const uint8_t frameFlags = payload[1];
        uint16_t headerLength = static_cast<uint16_t>(((frameFlags & 3U) == 3U ? 34U : 28U) + 2U);
        if((frameFlags & 0x80U) != 0U) { headerLength = static_cast<uint16_t>(headerLength + 4U); }
        payload += roundup2(headerLength, 4U) & 0xffffU;
      }
      length += 4;
    }
  }

  // Posts what the sniffer reports of a received frame to pp's task: the start of a management
  // frame, or the header, length, sequence and third address of a data frame or of each MPDU of
  // an A-MPDU.
  void IRAM_ATTR snifferRxData() {
    DmaDescriptor* last = wDevCtrl.rxHead;
    uint8_t* const header = last->buffer;
    uint16_t count = 1U;
    if(eofOf(last) == 0U) {
      do {
        last = last->next;
        count = static_cast<uint16_t>(count + 1U);
      } while(eofOf(last) == 0U);
    }
    const uint32_t* const words = reinterpret_cast<const uint32_t*>(header);
    uint8_t* report = nullptr;
    if((words[1] & rxAggregated) != 0U) {
      const DmaDescriptor* const lens = wDevCtrl.lensHead;
      report = static_cast<uint8_t*>(pvPortMalloc(header[9] * snifferEntryBytes + snifferAmpduBytes, sourceFile, 2205));
      if(report == nullptr) {
        discardFrame(last, count);
        discardAmpduLen(wDevCtrl.lensHead, 1U);
        return;
      }
      ets_memcpy(report, header, snifferDataBytes);
      reportMpdus(report, header, lens);
      discardFrame(last, count);
      discardAmpduLen(wDevCtrl.lensHead, 1U);
    } else {
      const bool management = (header[rxHeaderBytes] & 0xfU) == 0U;
      report = static_cast<uint8_t*>(pvPortMalloc(management ? snifferManagementBytes : snifferDataBytes, sourceFile, management ? 2268 : 2270));
      if(report == nullptr) {
        discardFrame(last, count);
        return;
      }
      const uint32_t first = words[0];
      const uint16_t frameLength = static_cast<uint16_t>(((first >> 14U) & 3U) == 0U ? (first >> 16U) & 0xfffU : words[1] >> 8U);
      if(management) {
        ets_memcpy(report, header, snifferManagementBytes);
        reinterpret_cast<uint16_t*>(report)[62] = 1U;
        reinterpret_cast<uint16_t*>(report)[63] = frameLength;
      } else {
        ets_memcpy(report, header, snifferDataBytes);
        reinterpret_cast<uint16_t*>(report)[24] = 1U;
        reinterpret_cast<uint16_t*>(report)[25] = frameLength;
        reinterpret_cast<uint16_t*>(report)[26] = *reinterpret_cast<const uint16_t*>(header + 34);
        ets_memcpy(report + 54, header + 28, 6);
      }
      discardFrame(last, count);
    }
    const uint8_t* const channel = chm_get_current_channel();
    if(channel == nullptr) { halt(2295U); }
    markChannel(report, channel);
    if(pp_post2(ppTaskPriority, signalRxHeader, reinterpret_cast<uint32_t>(report)) == 1) { vPortFree(report, sourceFile, 2298); }
  }

  // Marks both ends of a receive buffer, the guard word past its size too.
  void IRAM_ATTR cleanRxBuf(DmaDescriptor* descriptor) {
    *reinterpret_cast<uint32_t*>(descriptor->buffer) = rxGuard;
    *reinterpret_cast<uint32_t*>(descriptor->buffer + (descriptor->control & sizeMask)) = rxGuard;
  }

  // Builds the receive chain, its buffers each with a guard word at its end, the transmit
  // descriptors, and points the receive DMA at them.
  void rxInit() {
    lldesc_build_chain(rxDescriptors, sizeof(rxDescriptors), rxBuffers, sizeof(rxBuffers), rxBlockBytes, 1U, &wDevCtrl.rxHead, &wDevCtrl.rxTail);
    wDevCtrl.rxFree = rxBlocks;
    for(DmaDescriptor* descriptor = wDevCtrl.rxHead; descriptor != nullptr; descriptor = descriptor->next) {
      descriptor->control = (descriptor->control & ~sizeMask) | (((descriptor->control & sizeMask) - rxGuardBytes) & sizeMask);
      descriptor->control = (descriptor->control & 0xff000fffU) | ((descriptor->control & sizeMask) << lengthShift);
      cleanRxBuf(descriptor);
    }
    lldesc_build_chain(txDescriptors, sizeof(txDescriptors), txBuffers, sizeof(txBuffers), sizeof(txBuffers[0]), 0U, &wDevCtrl.txDescriptors, &wDevCtrl.txTail);
    wDevCtrl.terminator.next = nullptr;
    wDevCtrl.rxSpare = 0U;
    wDevCtrl.terminator.buffer = reinterpret_cast<uint8_t*>(&wDevCtrl.terminatorBuffer);
    wDevCtrl.terminator.control = (wDevCtrl.terminator.control & ~sizeMask) | 4U;
    wDevCtrl.terminator.control = (wDevCtrl.terminator.control & ~flagOwner) | flagOwner;
    wDevCtrl.terminator.control &= ~flagEof;
    wDevCtrl.terminator.control &= ~flag29;
    reg(dmaBase + 0x280U) = reinterpret_cast<uint32_t>(rxDescriptors);
    reg(dmaBase + 0x27cU) = reinterpret_cast<uint32_t>(rxStatus);
    reg(dmaBase + 0x284U) = reinterpret_cast<uint32_t>(timerCallbacks);
    reg(dmaBase + 0x200U) &= 0xffffff00U;
    reg(dmaBase + 0x208U) = reinterpret_cast<uint32_t>(wDevCtrl.rxHead);
    reg(dmaBase + 0x20cU) = reinterpret_cast<uint32_t>(&wDevCtrl.terminator);
    wDevCtrl.sniffer = 0U;
    reg(dmaBase + 0x210U) = 0U;
    reg(dmaBase + 0x200U) &= ~flag29;
  }

  // Clears both interfaces' ciphers and gives each a broadcast key entry.
  void cryptoInit() {
    reg(cryptoBase + 0x200U) = 0x30000U;
    reg(cryptoBase + 0x204U) = 0x30000U;
    wDev_Insert_KeyEntry(3U, 0U, 0U, ethbroadcast, 0U, ethbroadcast, 6U);
    wDev_Insert_KeyEntry(3U, 1U, 0U, ethbroadcast, 1U, ethbroadcast, 6U);
    reg(cryptoBase + 0x208U) = 0U;
  }

  void ackRatesInit() {
    reg(rateBase + 0x200U) = 0x76503210U;
    reg(rateBase + 0x204U) = 0xbbbbbbbbU;
    reg(rateBase + 0x208U) = 0xbbbbbbbbU;
  }

  void rxFilterInit() {
    reg(dmaBase + 0x26cU) |= 0x707U;
    reg(dmaBase + 0x26cU) &= ~0x10U;
    reg(dmaBase + 0x26cU) &= ~0x1000U;
    wDev_SetRxPolicy(0U, 0U, nullptr);
    wDev_SetRxPolicy(0U, 1U, nullptr);
  }

  // Marks a descriptor chain the MAC's to fill again and counts it.
  uint16_t IRAM_ATTR giveBack(DmaDescriptor* first) {
    uint16_t blocks = 0U;
    for(DmaDescriptor* descriptor = first; descriptor != nullptr; descriptor = descriptor->next) {
      descriptor->control = (descriptor->control & ~flagOwner) | flagOwner;
      descriptor->control &= ~flagEof;
      descriptor->control &= ~flag29;
      descriptor->control = (descriptor->control & 0xff000fffU) | ((descriptor->control & sizeMask) << lengthShift);
      blocks = static_cast<uint16_t>(blocks + 1U);
    }
    return blocks;
  }

  // The sniffer's frames, from the receive chain's head to the last one the DMA filled.
  void IRAM_ATTR receiveSniffed() {
    const DmaDescriptor* const filled = reinterpret_cast<const DmaDescriptor*>(reg(dmaBase + 0x214U));
    touch(timerBase + 0x2fcU);
    touch(dmaBase + 0x218U);
    if(filled == nullptr) { halt(1129U); }
    if(filled->next == nullptr) { halt(1130U); }
    if(eofOf(filled) != 1U) { halt(1131U); }
    DmaDescriptor* frame = wDevCtrl.rxHead;
    while(frame != nullptr) {
      DmaDescriptor* last = frame;
      while(eofOf(last) == 0U) { last = last->next; }
      snifferRxData();
      rxFrames++;
      if(filled == last) { break; }
      frame = last->next;
    }
  }

  // The frames up to the last one the DMA filled: one whole in a descriptor goes on to
  // processRxSucData, a longer one is discarded.
  void IRAM_ATTR receiveFrames() {
    DmaDescriptor* const filled = reinterpret_cast<DmaDescriptor*>(reg(dmaBase + 0x214U));
    const uint32_t timestamp = reg(timerBase + 0x2fcU);
    touch(dmaBase + 0x218U);
    if(filled == nullptr) { halt(1162U); }
    if(filled->next == nullptr) { halt(1163U); }
    DmaDescriptor* frame = wDevCtrl.rxHead;
    DmaDescriptor* next = nullptr;
    while(true) {
      uint8_t count = 1U;
      DmaDescriptor* last = frame;
      while(last != nullptr && eofOf(last) == 0U) {
        last = last->next;
        count = static_cast<uint8_t>(count + 1U);
      }
      if(last != nullptr) { next = last->next; }
      if(count >= 2U) {
        if(last == nullptr) {
          if(eofOf(filled) != 0U) { discardFrame(filled, count); }
          break;
        }
        discardFrame(last, count);
      } else {
        processRxSucData(last, 1U, timestamp, filled == last ? 1U : 0U);
        rxFrames++;
      }
      if(filled == last) { break; }
      frame = next;
    }
  }

  // A transmit's end, its result to lmac. Without a frame of the driver's own in flight a start
  // reported along is served first; whether a start is still to serve.
  bool IRAM_ATTR transmitDone(uint32_t txStatus, bool txStart) {
    const uint32_t ack = reg(timerBase + 4U);
    const uint32_t rssi = (ack & (1U << 24U)) != 0U ? ack >> 16U : 127U;
    const uint32_t queue = (txStatus >> 12U) & 0xfU;
    if(queue >= 8U && queue != 10U) { halt(1223U); }
    if(our_tx_eb == nullptr && txStart) {
      lmacProcessTXStartData(queue);
      txStart = false;
    }
    switch(txStatus >> 28U) {
      case 0U: lmacProcessTxSuccess(queue, rssi & 0xffU); break;
      case 1U: lmacProcessTxRtsError((txStatus >> 16U) & 0xffU, queue); break;
      case 2U: lmacProcessCtsTimeout(queue); break;
      case 4U: lmacProcessTxError((txStatus >> 16U) & 0xffU); break;
      case 5U: lmacProcessAckTimeout(); break;
      default: halt(1250U);
    }
    txDone[queue]++;
    return txStart;
  }

}  // namespace

extern "C" {
WDevCtrl wDevCtrl;
uint32_t WdevTimOffSet;

void wDev_Option_Init() {
  reg(macBase + 0x288U) |= 0x8084a000U;
  reg(macBase + 0x288U) &= 0xffdfbff7U;
  reg(macBase + 0x290U) |= 8U;
  reg(macBase + 0x294U) |= 3U;
  reg(timerBase + 8U) &= 0xffffff0fU;
  const uint32_t slot = (((reg(macBase + 0x268U) >> 16U) & 0xffU) + 18U) & 0xffU;
  reg(macBase + 0x268U) = (reg(macBase + 0x268U) & 0xff00ffffU) | (slot << 16U);
  reg(macBase + 0x26cU) = (reg(macBase + 0x26cU) & 0xffffff00U) | 22U;
  reg(macBase + 0x26cU) = (reg(macBase + 0x26cU) & 0xffff00ffU) | 0x1600U;
  reg(macBase + 0x214U) = (reg(macBase + 0x214U) & 0xfffff000U) | 240U;
  reg(macBase + 0x214U) |= 0x80000000U;
  reg(macBase + 0x214U) |= 0x40000000U;
}

void wDev_Enable_Beacon_Tsf() { reg(timerBase + 0x258U) |= 0xc4000000U; }

void wDev_Disable_Beacon_Tsf() { reg(timerBase + 0x258U) &= 0x3bffffffU; }

void wDev_Set_Beacon_Int(uint32_t interval) { beaconInterval = interval; }

void wDev_Reset_TBTT() {
  wDev_Disable_Beacon_Tsf();
  PPWdtReset();
  nextTbtt = 0U;
  reg(timerBase + 0x25cU) = 0U;
  reg(timerBase + 0x260U) = 0U;
  wDev_Enable_Beacon_Tsf();
}

// The milliseconds to the next TBTT, rounded up.
uint32_t wDev_Get_Next_TBTT() {
  const uint32_t interval = beaconInterval;
  uint32_t tbtt = nextTbtt;
  uint32_t ahead = 0U;
  do {
    tbtt += interval;
    ahead = tbtt - reg(timerBase + 0x248U);
  } while(interval < ahead);
  nextTbtt = tbtt;
  return ahead / 1000U + 1U;
}

void wDev_Initialize() {
  reg(macBase + 0x218U) = 0U;
  reg(macBase + 0x224U) = 0xffffffffU;
  wDev_Option_Init();
  cryptoInit();
  rxInit();
  ackRatesInit();
  rxFilterInit();
  reg(macBase + 0x218U) = causesEnabled;
  reg(dmaBase + 0x378U) |= 2U;
  reg(dmaBase + 0x204U) &= 0x7fffffffU;
  rxDisabled = 1U;
}

void wDevForceAck6M(int32_t force) { reg(rateBase + 0x20cU) = force != 0 ? 0x70b00U : 0x70c07U; }

void wDev_SetMacAddress(uint32_t interface, const uint8_t* mac) {
  const uint32_t offset = interface != 0U ? 8U : 0U;
  reg(macBase + 0x248U + offset) = addressLow(mac);
  reg(macBase + 0x24cU + offset) = addressHigh(mac);
  reg(macBase + 0x258U + offset) = 0xffffffffU;
  reg(macBase + 0x25cU + offset) = 0xffffU;
  reg(macBase + 0x25cU + offset) |= 0x10000U;
}

// Policy 0 stops filtering on the interface's BSSID, 1 filters on the broadcast address, 2 on
// the BSSID given.
void wDev_SetRxPolicy(uint32_t policy, uint32_t interface, const uint8_t* bssid) {
  if(policy == 0U) {
    reg(macBase + (interface != 0U ? 0x244U : 0x23cU)) &= 0xfffeffffU;
  } else if(policy == 1U) {
    wDev_SetBssid(interface, ethbroadcast);
  } else if(policy == 2U && bssid != nullptr) {
    wDev_SetBssid(interface, bssid);
  }
}

void wDev_EnableUcRx(uint32_t interface) { reg(macBase + (interface != 0U ? 0x264U : 0x25cU)) |= 0x10000U; }

void wDev_DisableUcRx(uint32_t interface) { reg(macBase + (interface != 0U ? 0x264U : 0x25cU)) &= 0xfffeffffU; }

void wDev_SetBssid(uint32_t interface, const uint8_t* bssid) {
  const uint32_t offset = interface != 0U ? 8U : 0U;
  reg(macBase + 0x23cU + offset) &= 0xfffeffffU;
  reg(macBase + 0x228U + offset) = addressLow(bssid);
  reg(macBase + 0x22cU + offset) = addressHigh(bssid);
  reg(macBase + 0x238U + offset) = 0xffffffffU;
  reg(macBase + 0x23cU + offset) = 0xffffU;
  reg(macBase + 0x23cU + offset) |= 0x10000U;
}

void wDev_ClearBssid(uint32_t interface) { reg(macBase + (interface != 0U ? 0x244U : 0x23cU)) &= 0xfffeffffU; }

// Whether a key entry in use holds mac with keyIndex.
int32_t wDev_Is_Mac_Key_Exist(const uint8_t* mac, uint32_t keyIndex) {
  const uint32_t used = reg(cryptoBase + 0x20cU);
  for(uint8_t entry = 0U; entry != keyEntries; ++entry) {
    if((used & (1U << entry)) == 0U) { continue; }
    const uint32_t address = keyEntry(entry);
    uint8_t stored[6];
    const uint32_t low = reg(address);
    stored[0] = static_cast<uint8_t>(low);
    stored[1] = static_cast<uint8_t>(low >> 8U);
    stored[2] = static_cast<uint8_t>(low >> 16U);
    stored[3] = static_cast<uint8_t>(low >> 24U);
    const uint32_t high = reg(address + 4U);
    stored[4] = static_cast<uint8_t>(high);
    stored[5] = static_cast<uint8_t>(high >> 8U);
    if(keyIndex == ((reg(address + 4U) >> 30U) & 3U) && ets_memcmp(mac, stored, sizeof(stored)) == 0) { return 1; }
  }
  return 0;
}

// Which key an entry holds, 1..255: another number after every change.
uint32_t wDevKeyVersion(uint32_t entry) { return entry < keyEntries ? keyVersions[entry] + 1U : 0U; }

// Whether the key a frame was given its packet number for is no longer in its entry: the MAC would
// send it under a removed key, or repeat the packet number under the one that came after.
uint32_t IRAM_ATTR wDevKeyStale(const EsfBuf* buffer) {
  const TxControl* const control = controlOf(buffer);
  if((control->flags & frameHardwareKey) == 0U || control->keyVersion == 0U) { return 0U; }
  const uint32_t entry = control->keyEntry & 0x7fU;
  return entry >= keyEntries || keyVersions[entry] + 1U != control->keyVersion ? 1U : 0U;
}

// The interface a key entry was installed for: the MAC uses it for no frame of the other one.
uint32_t wDevKeyInterface(uint32_t entry) { return (reg(keyEntry(entry) + 4U) >> 24U) & 1U; }

// Writes a key entry: the peer's address, the cipher and its mode, the interface and key index,
// and the key. Algorithm 5 is CCMP in the mode 1 entries flag.
void wDev_Insert_KeyEntry(uint32_t algorithm, uint32_t interface, uint32_t keyIndex, const uint8_t* mac, uint32_t entry, const uint8_t* key, uint32_t keyLength) {
  const uint32_t high = static_cast<uint32_t>(mac[4]) + (static_cast<uint32_t>(mac[5]) << 8U);
  const uint32_t low = static_cast<uint32_t>(mac[0]) + (static_cast<uint32_t>(mac[1]) << 8U) + (static_cast<uint32_t>(mac[2]) << 16U) + (static_cast<uint32_t>(mac[3]) << 24U);
  uint32_t ccmp = 0U;
  if(algorithm == 5U) {
    ccmp = 1U;
    algorithm = 1U;
  }
  uint32_t mode = 0U;
  if(algorithm == 1U) {
    mode = 7U;
  } else {
    mode = static_cast<int32_t>(entry) < 6 ? 6U : 2U;
  }
  const uint32_t bit = 1U << (entry & 0x1fU);
  if(interface < 2U && static_cast<int32_t>(entry) >= 2 && (icWord(0x1f4U) & bit) != 0U) { mode = 3U; }
  if(entry == 2U && keyIndex == ((reg(keyEntry(3U) + 4U) >> 30U) & 3U)) { wDev_remove_KeyEntry(3U); }
  changeKey(entry);
  const uint32_t address = keyEntry(entry);
  reg(address) = low;
  reg(address + 4U) = ((ccmp & 3U) << 16U) + (high & 0xffffU) + ((algorithm & 7U) << 18U) + ((mode & 7U) << 21U) + (keyIndex << 30U) + ((interface & 1U) << 24U);
  reg(cryptoBase + 0x20cU) |= bit;
  if(interface < 2U && static_cast<int32_t>(entry) >= 2) { wDevCtrl.keys[interface] |= bit; }
  ets_memcpy(reinterpret_cast<void*>(address + keyBytesOffset), key, keyLength);
}

void wDev_remove_KeyEntry(uint32_t entry) {
  changeKey(entry);
  reg(cryptoBase + 0x20cU) &= ~(1U << (entry & 0x1fU));
  const uint32_t address = keyEntry(entry);
  for(uint32_t i = 0U; i < keyEntryBytes / 4U; ++i) { reg(address + i * 4U) = 0U; }
}

// Removes the interface's key entries but the group keys.
void wDev_remove_KeyEntry_all_cnx(uint32_t interface) {
  const uint32_t entries = wDevCtrl.keys[interface] & ~icWord(0x1f4U);
  for(uint8_t entry = 0U; entry != keyEntries; ++entry) {
    if((entries & (1U << entry)) != 0U) { wDev_remove_KeyEntry(entry); }
  }
}

// The SDK sets bit 17 too: the hardware then takes protected management frames itself, and those
// it cannot decrypt are dropped unseen. Without it they come as they are, for lib/esp8266Wpa to
// tell a link's from an ESP-NOW peer's, as in the ESP8266 RTOS SDK's PMF stack.
void wDev_Crypto_Conf(uint32_t interface, uint32_t algorithm) {
  const uint32_t address = cryptoBase + (interface != 0U ? 0x204U : 0x200U);
  reg(address) = 0x10303U;
  if(algorithm == 1U || algorithm == 5U) { reg(address) |= 0x10000000U; }
}

void wDev_Crypto_Disable(uint32_t interface) {
  const uint32_t entries = wDevCtrl.keys[interface];
  for(uint32_t entry = 0U; entry != keyEntries; ++entry) {
    if((entries & (1U << entry)) != 0U) { changeKey(entry); }
  }
  reg(cryptoBase + (interface != 0U ? 0x204U : 0x200U)) = 0x30000U;
  reg(cryptoBase + 0x20cU) &= ~entries;
}

void wDevEnableRx() {
  reg(dmaBase + 0x204U) |= 0x80000000U;
  rxDisabled = 0U;
}

// Allocates the A-MPDU length chain, which the MAC fills in the sniffer mode alone. It is kept from
// then on, as a frame may still be on its way into it when the mode ends.
bool wdev_prepare_sniffer() {
  if(wDevCtrl.lensHead != nullptr) { return true; }
  constexpr uint32_t descriptorBytes = lensBlocks * sizeof(DmaDescriptor);
  constexpr uint32_t bufferBytes = lensBlocks * lensBlockBytes;
  uint8_t* const chain = static_cast<uint8_t*>(pvPortMalloc(descriptorBytes + bufferBytes, sourceFile, __LINE__));
  if(chain == nullptr) { return false; }
  DmaDescriptor* const descriptors = reinterpret_cast<DmaDescriptor*>(chain);
  lldesc_build_chain(descriptors, descriptorBytes, chain + descriptorBytes, bufferBytes, lensBlockBytes, 1U, &wDevCtrl.lensHead, &wDevCtrl.lensTail);
  wDevCtrl.lensFree = lensBlocks;
  reg(dmaBase + 0x288U) = reinterpret_cast<uint32_t>(descriptors);
  return true;
}

// Receives every frame, its header to the sniffer and the A-MPDU lengths into their chain.
void wdev_go_sniffer() {
  wDevCtrl.sniffer = 1U;
  reg(dmaBase + 0x20cU) = reinterpret_cast<uint32_t>(wDevCtrl.lensHead);
  reg(macBase + 0x288U) |= 0x40000U;
  reg(cryptoBase + 0x200U) |= 0x3000000U;
  reg(cryptoBase + 0x200U) &= 0xfffeffffU;
  reg(cryptoBase + 0x204U) |= 0x3000000U;
  reg(cryptoBase + 0x204U) &= 0xfffeffffU;
  reg(macBase + 0x258U) = 0U;
  reg(macBase + 0x25cU) = 0x10000U;
  reg(macBase + 0x238U) = 0U;
  reg(macBase + 0x23cU) = 0x10000U;
  reg(macBase + 0x218U) |= 12U;
  reg(phyBase + 0x344U) &= 0xdbffffffU;
  ets_delay_us(sniffPeriodUs);
  reg(macBase + 0x294U) &= ~1U;
}

void wdev_set_sniffer_addr(const uint8_t* mac) {
  reg(dmaBase + 0x26cU) |= 1U;
  reg(dmaBase + 0x26cU) |= 2U;
  reg(dmaBase + 0x26cU) |= 4U;
  wDev_SetMacAddress(0U, mac);
}

void wdev_exit_sniffer() {
  if(wDevCtrl.sniffer == 0U) { return; }
  reg(macBase + 0x294U) |= 1U;
  reg(phyBase + 0x344U) |= 0x24000000U;
  reg(macBase + 0x218U) &= ~12U;
  reg(macBase + 0x258U) = 0xffffffffU;
  reg(macBase + 0x25cU) = 0x1ffffU;
  reg(macBase + 0x238U) = 0xffffffffU;
  reg(macBase + 0x23cU) = 0xffffU;
  reg(cryptoBase + 0x200U) &= 0xfcffffffU;
  reg(cryptoBase + 0x200U) |= 0x10000U;
  reg(cryptoBase + 0x204U) &= 0xfcffffffU;
  reg(cryptoBase + 0x204U) |= 0x10000U;
  reg(macBase + 0x288U) &= 0xfffbffffU;
  reg(dmaBase + 0x20cU) = reinterpret_cast<uint32_t>(&wDevCtrl.terminator);
  wDevCtrl.sniffer = 0U;
}

void IRAM_ATTR wDev_MacTim1SetFunc(void (*callback)()) {
  reg(timerBase + 0x258U) |= 0x80000000U;
  timerCallbacks[1] = callback;
}

// Arms the MAC's timer 1 microseconds from now on the 64-bit TSF.
void IRAM_ATTR wDev_MacTim1Arm(uint32_t microseconds) {
  ets_intr_lock();
  uint32_t high = reg(timerBase + 0x24cU);
  uint32_t low = reg(timerBase + 0x248U);
  const uint32_t again = reg(timerBase + 0x24cU);
  if(high != again) {
    high = again;
    low = reg(timerBase + 0x248U);
  }
  const uint32_t at = microseconds + low;
  if(!(low < at)) { high++; }
  reg(timerBase + 0x2ccU) = at;
  reg(timerBase + 0x2d0U) = high;
  reg(timerBase + 0x2c8U) |= 0x80000000U;
  ets_intr_unlock();
}

// The MAC's interrupt: masks it, then serves its timers, the sniffer, the frames received and
// the end of a transmit.
void IRAM_ATTR wDev_ProcessFiq(void* /*argument*/, void* /*frame*/) {
  const uint32_t enabled = reg(macBase + 0x218U);
  const uint32_t causes = reg(macBase + 0x220U);
  const uint32_t txStatus = reg(macBase + 0x284U);
  reg(macBase + 0x218U) = 0U;
  reg(macBase + 0x224U) = causes;
  if(causes == 0U) {
    reg(macBase + 0x218U) = enabled;
    return;
  }
  if((causes & causeFatal) != 0U) { halt(1096U); }
  if((causes & causeTimer0) != 0U) { macTimerFired(0U); }
  if((causes & causeTimer1) != 0U) { macTimerFired(1U); }
  if((causes & causeHt40) != 0U && (causes & causeLdpc) == 0U) {
    snifferRxHt40();
  } else if((causes & causeLdpc) != 0U && (causes & causeRx) == 0U) {
    snifferRxLdpc();
  }
  if((causes & causeRx) != 0U) {
    const uint8_t sniffer = wDevCtrl.sniffer;
    touch(dmaBase + 0x21cU);
    if(sniffer != 0U) {
      receiveSniffed();
    } else {
      receiveFrames();
    }
  }
  if((causes & causeRtsStart) != 0U) { lmacProcessRtsStart((txStatus >> 12U) & 0xfU); }
  bool txStart = (causes & causeTxStart) != 0U;
  if((causes & causeTxDone) != 0U) { txStart = transmitDone(txStatus, txStart); }
  if(txStart) {
    const uint32_t queue = (txStatus >> 12U) & 0xfU;
    if(queue >= 8U && queue != 10U) { halt(1257U); }
    lmacProcessTXStartData(queue);
  }
  if((causes & causeTxTimeout) != 0U) { lmacProcessAllTxTimeout(); }
  if((causes & causeCollisions) != 0U) { lmacProcessCollisions(); }
  if((causes & causeCounted9) != 0U) { counted9++; }
  if((causes & causeCounted23) != 0U) { counted23++; }
  reg(macBase + 0x218U) = enabled;
}

void IRAM_ATTR wDev_EnableTransmit(uint32_t index, uint32_t /*aifs*/, uint32_t backoff) {
  const uint32_t queue = macBase - queueStride * index;
  reg(queue + 0x3c0U) = (backoff & 0x3ffU) << 12U;
  reg(queue + 0x3c4U) |= 0xc0000000U;
  txEnabled[index]++;
}

void IRAM_ATTR wDev_DisableTransmit(uint32_t index) { reg(macBase - queueStride * index + 0x3c4U) &= 0x3fffffffU; }

// Copies the MAC's current transmit setup into queue index.
void IRAM_ATTR Tx_Copy2Queue(uint32_t index) {
  const uint32_t queue = macBase - queueStride * index;
  reg(queue + 0x3c4U) = reg(macBase + 0x2dcU) & 0x3fffffffU;
  reg(queue + 0x3c8U) = reg(macBase + 0x2e0U);
  reg(queue + 0x3ccU) = reg(macBase + 0x2e4U);
  reg(queue + 0x3d0U) = reg(macBase + 0x2e8U);
}

void IRAM_ATTR wDev_ProcessCollision(uint32_t index) {
  wDev_DisableTransmit(index);
  txCollisions[index]++;
}

uint32_t IRAM_ATTR wDev_GetTxqCollisions() { return reg(macBase + 0x2c0U) & 0xfffU; }

void IRAM_ATTR wDev_ClearTxqCollisions() { reg(macBase + 0x2c0U) &= 0xfffff000U; }

void IRAM_ATTR wDev_SetWaitingQueue(uint32_t queue) {
  reg(macBase + 0x2b0U) = (reg(macBase + 0x2b0U) & ~0xfU) | (queue & 0xfU);
  const uint32_t address = macBase - waitStride * queue + 0x3a4U;
  reg(address) &= 0x7fffffffU;
  reg(address) |= 0x40000000U;
}

void IRAM_ATTR wDev_ClearWaitingQueue(uint32_t queue) { reg(macBase - waitStride * queue + 0x3a4U) &= 0xbfffffffU; }

// Sets the ack the MAC expects for frames of the frame control's type and subtype, returning
// the one it replaces.
uint8_t IRAM_ATTR wDev_SetFrameAckType(uint32_t frame, uint32_t type) {
  const uint32_t index = ((((frame >> 2U) & 3U) << 1U) + ((frame >> 7U) & 1U)) & 0xffU;
  const uint32_t address = ackTypes + index * 4U;
  const uint32_t shift = (28U - ((frame >> 4U) & 7U) * 4U) & 0xffU;
  const uint32_t old = reg(address);
  reg(address) = (old & ~(0xfU << shift)) | (type << shift);
  return static_cast<uint8_t>((old >> shift) & 0xfU);
}

// Gives the MAC a received frame's descriptors back: to the receive chain, or, while only one is
// left in it, to the chain appended to it.
void IRAM_ATTR wDev_AppendRxBlocks(DmaDescriptor* first, DmaDescriptor* last, uint32_t count) {
  if(count != giveBack(first)) { halt(1510U); }
  ets_intr_lock();
  const uint16_t available = wDevCtrl.rxFree;
  DmaDescriptor* const tail = wDevCtrl.rxTail;
  if(available == 0U) {
    wDevCtrl.rxHead = first;
    reg(dmaBase + 0x208U) = reinterpret_cast<uint32_t>(first);
    wDevCtrl.rxFree = static_cast<uint16_t>(wDevCtrl.rxFree + count);
    wDevCtrl.rxTail = last;
    if(wDevCtrl.rxFree == 1U) { wDevCtrl.rxTail->next = &wDevCtrl.terminator; }
  } else if(available == 1U) {
    if(wDevCtrl.spareHead == nullptr) {
      wDevCtrl.spareHead = first;
      wDevCtrl.spareTail = last;
      wDevCtrl.rxSpare = static_cast<uint16_t>(count);
    } else {
      wDevCtrl.spareTail->next = first;
      wDevCtrl.spareTail = last;
      wDevCtrl.rxSpare = static_cast<uint16_t>(wDevCtrl.rxSpare + count);
    }
  } else {
    tail->next = first;
    wDevCtrl.rxTail = last;
    wDevCtrl.rxFree = static_cast<uint16_t>(available + count);
  }
  if(static_cast<int32_t>(wDevCtrl.rxFree) + wDevCtrl.rxSpare >= 2) {
    reg(macBase + 0x2a8U) = (reg(macBase + 0x2a8U) & 0x0fffffffU) | 0x10000000U;
    reg(macBase + 0x2acU) = (reg(macBase + 0x2acU) & 0x0fffffffU) | 0x50000000U;
  }
  ets_intr_unlock();
}

void IRAM_ATTR wDev_AppendRxAmpduLensBlocks(DmaDescriptor* first, DmaDescriptor* last, uint32_t count) {
  if(count != giveBack(first)) { halt(1584U); }
  ets_intr_lock();
  if(wDevCtrl.lensHead == nullptr) {
    wDevCtrl.lensHead = first;
    reg(dmaBase + 0x20cU) = reinterpret_cast<uint32_t>(first);
  } else {
    wDevCtrl.lensTail->next = first;
  }
  wDevCtrl.lensTail = last;
  wDevCtrl.lensFree = static_cast<uint8_t>(wDevCtrl.lensFree + count);
  ets_intr_unlock();
}

// Reads a key entry: its cipher, 5 for CCMP in the mode 1 entries flag, interface, key index,
// address and key.
int32_t IRAM_ATTR wDev_Get_KeyEntry(uint32_t* algorithm, uint8_t* interface, uint32_t* keyIndex, uint8_t* mac, uint32_t entry, uint8_t* key, uint32_t keyLength) {
  const uint32_t address = keyEntry(entry);
  const uint32_t low = reg(address);
  const uint32_t high = reg(address + 4U);
  mac[0] = static_cast<uint8_t>(low);
  mac[1] = static_cast<uint8_t>(low >> 8U);
  mac[2] = static_cast<uint8_t>(low >> 16U);
  mac[3] = static_cast<uint8_t>(low >> 24U);
  mac[4] = static_cast<uint8_t>(high);
  mac[5] = static_cast<uint8_t>(high >> 8U);
  *interface = static_cast<uint8_t>((high >> 24U) & 1U);
  *keyIndex = high >> 30U;
  uint32_t cipher = (high >> 18U) & 7U;
  if(cipher == 1U && ((high >> 16U) & 3U) == 1U) { cipher = 5U; }
  *algorithm = cipher;
  ets_memcpy(key, reinterpret_cast<const void*>(address + keyBytesOffset), keyLength);
  return 0;
}

void IRAM_ATTR wDev_GetBAInfo(uint8_t* tid, uint16_t* sequence, uint32_t* low, uint32_t* high) {
  *tid = static_cast<uint8_t>((reg(dmaBase + 0x374U) >> 12U) & 0xfU);
  *sequence = static_cast<uint16_t>(reg(dmaBase + 0x374U) & 0xfffU);
  *low = reg(dmaBase + 0x368U);
  *high = reg(dmaBase + 0x364U);
}

void IRAM_ATTR wDevDisableRx() {
  reg(dmaBase + 0x204U) &= 0x7fffffffU;
  rxDisabled = 1U;
}
}

#endif  // ARDUINO_ARCH_ESP8266
