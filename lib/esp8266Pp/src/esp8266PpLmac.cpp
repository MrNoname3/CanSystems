#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp lmac.o, in source: the transmit side of the MAC. Each of eight access
// categories holds the frame it contends with and its backoff; the one that wins the medium
// becomes the active one, its frame our_tx_eb, until the frame exchange ends. A TXOP or the
// fragments of an MSDU put the next frame in the waiting queue, sent a SIFS after the ACK. The
// MAC's interrupts land in the lmacProcess* entry points; a frame that is done goes back to pp
// with its status.
#ifndef NONOSDK22x_190703
#error "esp8266PpLmac replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266PpTypes.hpp"

namespace {

  // One access category: its frame, its contention parameters (cw, cwMin and cwMax are
  // exponents) and retry counts, the state of its TXOP and of its frame exchange, and the frames
  // it recycled and discarded.
  struct Ac {
    EsfBuf* frame;
    uint8_t index;
    uint8_t aifs;
    uint8_t cw;
    uint8_t cwMin;
    uint8_t cwMax;
    uint8_t shortRetries;
    uint8_t longRetries;
    uint8_t txopActive;
    uint8_t txopRoom;
    uint8_t txopStarting;
    uint8_t reserved[2];
    uint8_t savedAckType;
    uint8_t state;
    uint8_t endReason;
    uint8_t reserved2;
    int16_t txopLeft;
    int16_t txopNav;
    uint16_t txopLimit;
    uint8_t reserved3[2];
    uint32_t recycled;
    uint32_t discarded;
  };

  static_assert(sizeof(Ac) == 36U && offsetof(Ac, state) == 17U && offsetof(Ac, txopLimit) == 24U, "the SDK's access category layout");

}  // namespace

extern "C" {
#include <ets_sys.h>

LmacConfMib lmacConfMib;
EsfBuf* our_tx_eb;

void ets_delay_us(uint32_t us);

uint32_t RC_SetBasicRate(uint32_t basicRates, uint32_t mode);
void rcAttach();
void rcUpdateTxDone(Trc* trc, TxControl* control);
void rcGetRate(Trc* trc, TxControl* control);
uint32_t rcReachRetryLimit(const TxControl* control);

void pp_post(uint32_t signal);
void ppEnqueueTxDone(EsfBuf* buffer);
void ppEnqueueRxq(void* buffer);
uint32_t ppCalTxop(uint32_t tid, uint32_t nav, uint32_t limit);
EsfBuf* ppGetTxQFirstAvail_Locked(uint32_t tid);
EsfBuf* ppFetchTxQFirstAvail(uint32_t tid);
EsfBuf* ppDequeueTxQ(uint32_t tid);
void ppRollBackTxQ(EsfBuf* buffer);
void ppCalFrameTimes(EsfBuf* buffer);
void ppRecordBarRRC(uint32_t tid, uint32_t tries);
void ppTxqUpdateBitmap(uint32_t tid, uint32_t sequence, uint32_t low, uint32_t high, uint32_t tries);
void Tx_Copy2Queue(uint32_t index);

uint8_t wDev_SetFrameAckType(uint32_t frame, uint32_t type);
void wDev_SetWaitingQueue(uint32_t queue);
void wDev_ClearWaitingQueue(uint32_t queue);
void wDev_EnableTransmit(uint32_t index, uint32_t aifs, uint32_t backoff);
void wDev_GetBAInfo(uint8_t* tid, uint16_t* sequence, uint32_t* low, uint32_t* high);
uint32_t wDev_GetTxqCollisions();
void wDev_ProcessCollision(uint32_t index);
void wDev_ClearTxqCollisions();

void lmacInitAc(uint32_t index, uint32_t aifs, uint32_t cwMin, uint32_t cwMax, uint32_t txopLimit);
void lmacInit();
void lmacSetRetryLimit(uint32_t limit);
uint32_t lmacIsActive();
uint32_t lmacIsIdle(uint32_t index);
Ac* GetAccess(uint32_t index);
void lmacSetAcParam(uint32_t index, uint32_t aifs, uint32_t cwMin, uint32_t cwMax, uint32_t txopLimit);
void lmacProcessTXStartData(uint32_t queue);
void lmacProcessTxSuccess(uint32_t index, uint32_t rssi);
void lmacDiscardAgedMSDU(Ac* ac, EsfBuf* buffer, uint32_t post);
void lmacRecycleMPDU(Ac* ac, EsfBuf* buffer, uint32_t post);
void lmacProcessTxTimeout();
void lmacProcessAllTxTimeout();
void lmacProcessCollisions();
void lmacProcessCollision(uint32_t index);
uint32_t lmacMSDUAged(const EsfBuf* buffer);
void lmacProcessCtsTimeout(uint32_t index);
void lmacProcessAckTimeout();
void lmacProcessRtsStart(uint32_t index);
void lmacProcessTxRtsError(uint32_t error, uint32_t index);
void lmacProcessTxError(uint32_t error);
void lmacTxFrame(EsfBuf* buffer, uint32_t index);
void lmacRxDone(void* buffer);
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  constexpr size_t acs = 8U;
  constexpr uint8_t noneActive = 8U;
  constexpr uint32_t waitQueue = 10U;
  constexpr uint8_t rtsAc = 7U;
  constexpr uint32_t lifetimeFloor = 5U;
  constexpr uint32_t txDoneSignal = 4U;
  constexpr uint32_t rxDoneSignal = 5U;
  constexpr uint32_t txTimeoutSignal = 14U;
  constexpr uint32_t barPriority = 32U;
  constexpr uint32_t barSignal = 6U;
  constexpr uint32_t disableSettleUs = 34U;
  constexpr int8_t noRssi = 127;
  constexpr uint8_t retryBit = 8U;

  // The frame control byte of the frame the MAC waits for after a frame: an ACK or a block ACK.
  constexpr uint32_t ackFrame = 0xd4U;
  constexpr uint32_t blockAckFrame = 0x94U;
  constexpr uint32_t ackTypeWait = 3U;

  // TxControl flags.
  constexpr uint32_t frameGroup = 1U << 7U;
  constexpr uint32_t frameData = 1U << 9U;
  constexpr uint32_t frameResend = 1U << 11U;
  constexpr uint32_t frameLastFragment = 1U << 12U;
  constexpr uint32_t frameFragment = 1U << 13U;
  constexpr uint32_t frameRts = 1U << 14U;
  constexpr uint32_t frameCtsToSelf = 1U << 15U;
  constexpr uint32_t frameNoAck = 1U << 16U;
  constexpr uint32_t frameRated = 1U << 18U;
  constexpr uint32_t frameDisabled = 1U << 23U;
  constexpr uint32_t frameBlockAck = 1U << 25U;
  constexpr uint32_t frameAckMode3 = 1U << 26U;
  constexpr uint32_t frameBar = 1U << 27U;
  constexpr uint32_t frameOwnRate = 1U << 28U;

  // TxControl info fields.
  constexpr uint32_t triesShift = 4U;
  constexpr uint32_t triesMask = 0xfU << triesShift;
  constexpr uint32_t shortShift = 8U;
  constexpr uint32_t shortMask = 0x3fU << shortShift;
  constexpr uint32_t longShift = 14U;
  constexpr uint32_t longMask = 0x3fU << longShift;
  constexpr uint32_t acShift = 20U;
  constexpr uint32_t navShift = 23U;

  enum : uint8_t { stateIdle = 0U,
                   stateQueued = 1U,
                   stateSending = 2U,
                   stateRetry = 3U,
                   stateRetried = 4U,
                   stateSucceeded = 5U,
                   stateDiscard = 6U };

  enum : uint8_t { statusAcked = 1U,
                   statusShortLimit = 2U,
                   statusLongLimit = 3U,
                   statusDiscarded = 4U };

  // The MAC's registers: the queue control, the transmit timeouts, the waiting queue's frame and
  // each access category's, 24 bytes apart and downwards from category 0.
  constexpr uint32_t macBase = 0x3ff20a00U;
  constexpr uint32_t queueControl = 0x274U;
  constexpr uint32_t txTimeouts = 0x2c0U;
  constexpr uint32_t waitDescriptor = 0x2dcU;
  constexpr uint32_t waitLength = 0x2e0U;
  constexpr uint32_t waitHt = 0x2e4U;
  constexpr uint32_t waitDuration = 0x2e8U;
  constexpr uint32_t acDescriptor = 0x3c4U;
  constexpr uint32_t acLength = 0x3c8U;
  constexpr uint32_t acHt = 0x3ccU;
  constexpr uint32_t acDuration = 0x3d0U;
  constexpr uint32_t acLifetime = 0x3d4U;
  constexpr uint32_t acStride = 24U;
  constexpr uint32_t macClock = 0x3ff20c00U;
  constexpr uint32_t macRandom = 0x3ff20e44U;

  // Descriptor register bits.
  constexpr uint32_t descriptorAddress = 0x3ffffU;
  constexpr uint32_t descriptorLastAck = 1U << 22U;
  constexpr uint32_t descriptorAc = 1U << 21U;
  constexpr uint32_t descriptorRts = 1U << 27U;
  constexpr uint32_t descriptorCtsToSelf = 1U << 28U;
  constexpr uint32_t descriptorAckShift = 24U;
  constexpr uint32_t lengthHt = 1U << 24U;
  constexpr uint32_t acEnable = 1U << 31U;
  constexpr uint32_t acHalt = 1U << 30U;
  constexpr uint32_t queuesHalt = 0xc0000000U;

  // HT rate indices start at 16; from 24 on they take two streams.
  constexpr uint8_t firstHtRate = 16U;
  constexpr uint8_t firstDualStreamRate = 24U;

  // ets_printf reads these from RAM.
  const char assertFormat[] = "%s %u\n";
  const char assertName[] = "mac";
  alignas(4) const char rtsErrorText[] PROGMEM = "tx rts error 0x%x\n";
  alignas(4) const char txErrorText[] PROGMEM = "tx error 0x%x\n";

  uint8_t active;
  EsfBuf* waitFrame;
  uint8_t waitAckFrame;
  Ac acsOf[acs];

  inline __attribute__((always_inline)) volatile uint32_t& reg(uint32_t offset) { return *reinterpret_cast<volatile uint32_t*>(macBase + offset); }

  inline __attribute__((always_inline)) volatile uint32_t& acReg(uint32_t index, uint32_t offset) {
    return *reinterpret_cast<volatile uint32_t*>(macBase + offset - (acStride * index));
  }

  inline __attribute__((always_inline)) TxControl* controlOf(const EsfBuf* buffer) { return reinterpret_cast<TxControl*>(buffer->control); }

  inline __attribute__((always_inline)) uint32_t tidOf(uint32_t flags) { return (flags >> 2U) & 0xfU; }

  inline __attribute__((always_inline)) uint32_t triesOf(const TxControl* control) { return (control->info & triesMask) >> triesShift; }

  inline __attribute__((always_inline)) uint32_t shortOf(const TxControl* control) { return (control->info & shortMask) >> shortShift; }

  inline __attribute__((always_inline)) uint32_t longOf(const TxControl* control) { return (control->info & longMask) >> longShift; }

  inline __attribute__((always_inline)) uint32_t acOf(const TxControl* control) { return (control->info >> acShift) & 7U; }

  inline __attribute__((always_inline)) uint32_t navOf(const TxControl* control) { return control->info >> navShift; }

  inline __attribute__((always_inline)) void setTries(TxControl* control, uint32_t tries) {
    control->info = (control->info & ~triesMask) | ((tries & 0xfU) << triesShift);
  }

  inline __attribute__((always_inline)) uint32_t lengthOf(const EsfBuf* buffer) { return static_cast<uint32_t>(buffer->headerLength) + buffer->length; }

  // More fragments of the frame's MSDU follow it.
  inline __attribute__((always_inline)) bool moreFragments(uint32_t flags) { return (flags & frameFragment) != 0U && (flags & frameLastFragment) == 0U; }

  inline __attribute__((always_inline)) uint32_t ackFrameOf(const EsfBuf* buffer) { return (controlOf(buffer)->flags & frameBlockAck) != 0U ? blockAckFrame : ackFrame; }

  // The duration field of the frame's header.
  inline __attribute__((always_inline)) uint16_t& durationOf(uint8_t* header) { return *reinterpret_cast<uint16_t*>(header + 2U); }

  inline __attribute__((always_inline)) Ac* acAt(uint32_t index) { return &acsOf[index]; }

  [[noreturn]] void IRAM_ATTR halt(uint32_t line) {
    ets_printf(assertFormat, assertName, line);
    while(true) {}
  }

  void IRAM_ATTR lmacSetTxFrame(Ac* ac, uint32_t waiting);
  void IRAM_ATTR lmacEndFrameExchangeSequence(Ac* ac, uint32_t retry);
  uint32_t IRAM_ATTR lmacRetryTxFrame(Ac* ac, uint32_t waiting);
  void IRAM_ATTR lmacTxDone(EsfBuf* buffer, uint32_t post);

  void IRAM_ATTR lmacSetWaitQueue(Ac* ac, uint32_t frame) {
    if(waitFrame == nullptr) { halt(237U); }
    ac->savedAckType = wDev_SetFrameAckType(frame, ackTypeWait);
    wDev_SetWaitingQueue(waitQueue);
  }

  void IRAM_ATTR lmacClearWaitQueue(const Ac* ac, uint32_t frame) {
    if(waitFrame == nullptr) { halt(248U); }
    wDev_SetFrameAckType(frame, ac->savedAckType);
    wDev_ClearWaitingQueue(waitQueue);
  }

  void IRAM_ATTR lmacPrepareImrTxFrame(Ac* ac, uint32_t waiting) { lmacSetTxFrame(ac, waiting); }

  // Sends the access category's frame without contention.
  void IRAM_ATTR lmacImrTxFrame(Ac* ac) {
    lmacSetTxFrame(ac, 0U);
    ac->state = stateQueued;
    wDev_EnableTransmit(ac->index, 0U, 0U);
  }

  // The frame's duration field: inside a TXOP what is left of it, the TXOP's length at its start,
  // the next fragment's airtime, or the frame's own NAV.
  uint32_t IRAM_ATTR setDuration(Ac* ac, EsfBuf* buffer, bool& opensExchange) {
    uint8_t* header = buffer->data;
    TxControl* control = controlOf(buffer);
    const uint32_t flags = control->flags;
    const uint32_t nav = navOf(control);
    opensExchange = true;
    if((flags & frameOwnRate) != 0U) {
      durationOf(header) = static_cast<uint16_t>(nav);
    } else if(ac->txopActive != 0U || ac->txopStarting != 0U) {
      ac->txopLeft = static_cast<int16_t>(ac->txopLeft - ac->txopNav);
      ac->txopNav = static_cast<int16_t>(control->airtime + navOf(controlOf(our_tx_eb)) - nav);
      const int32_t left = static_cast<int32_t>(ac->txopLeft) - ac->txopNav;
      if(static_cast<int32_t>(static_cast<int16_t>(nav)) < left) {
        durationOf(header) = static_cast<uint16_t>(left);
      } else {
        durationOf(header) = static_cast<uint16_t>(nav);
        ac->txopRoom = 0U;
      }
      opensExchange = false;
    } else if(ac->txopLimit != 0U) {
      durationOf(header) = static_cast<uint16_t>(nav);
      uint32_t txop = nav;
      if((flags & (frameGroup | frameNoAck)) == 0U) {
        txop = ppCalTxop(tidOf(flags), nav, ac->txopLimit);
        durationOf(header) = static_cast<uint16_t>(txop);
      }
      if(nav < txop) {
        ac->txopNav = 0;
        ac->txopLeft = static_cast<int16_t>(txop);
        ac->txopRoom = 1U;
      } else {
        ac->txopLeft = 0;
      }
    } else if((flags & frameFragment) != 0U && (flags & frameLastFragment) == 0U) {
      const EsfBuf* next = ppGetTxQFirstAvail_Locked(tidOf(flags));
      durationOf(header) = static_cast<uint16_t>(nav);
      if(next != nullptr) { durationOf(header) = static_cast<uint16_t>(controlOf(next)->airtime + nav); }
    } else if(control->rate >= firstHtRate) {
      durationOf(header) = static_cast<uint16_t>(nav);
    }
    return flags;
  }

  // The MAC's ACK mode for the frame: 0 none, 1 an ACK, 2 a block ACK, 3 the other block ACK mode.
  inline __attribute__((always_inline)) uint32_t ackModeOf(uint32_t flags) {
    if((flags & (frameGroup | frameNoAck)) != 0U) { return 0U; }
    if((flags & frameOwnRate) != 0U && (flags & frameBlockAck) == 0U) { return 0U; }
    if((flags & frameAckMode3) != 0U) { return 3U; }
    return (flags & frameBlockAck) != 0U ? 2U : 1U;
  }

  inline __attribute__((always_inline)) uint32_t lengthWord(const TxControl* control, uint32_t length) {
    return (length & 0xfffU) | ((control->rate & 0xfU) << 12U) | (static_cast<uint32_t>(control->phy) << 16U) | (control->rate >= firstHtRate ? lengthHt : 0U);
  }

  inline __attribute__((always_inline)) uint32_t htWord(const TxControl* control, uint32_t length) {
    const uint32_t streams = control->rate >= firstDualStreamRate ? 0x87U : 7U;
    const uint32_t ownRate = (control->flags & frameOwnRate) != 0U ? 8U : 0U;
    return ((control->rate - firstHtRate) & 7U) | (length << 8U) | ((streams | ownRate) << 24U);
  }

  // Hands the frame of the access category, or the waiting frame, to the MAC's registers.
  void IRAM_ATTR lmacSetTxFrame(Ac* ac, uint32_t waiting) {
    EsfBuf* buffer = waiting != 0U ? waitFrame : ac->frame;
    TxControl* control = controlOf(buffer);
    const uint32_t length = lengthOf(buffer) & 0xffffU;
    const bool fragmentsFollow = moreFragments(control->flags);
    if(ac->state != stateIdle && ac->state != stateRetry && ac->state != stateSending) { halt(277U); }
    bool opensExchange = true;
    const uint32_t flags = setDuration(ac, buffer, opensExchange);
    const uint32_t ack = ackModeOf(flags) << descriptorAckShift;
    const uint32_t duration = static_cast<uint32_t>(durationOf(buffer->data)) << 16U;
    const uint32_t address = reinterpret_cast<uint32_t>(buffer->first) & descriptorAddress;
    const uint32_t ctsToSelf = (flags & frameCtsToSelf) != 0U && opensExchange ? descriptorCtsToSelf : 0U;
    const uint32_t rts = (flags & frameRts) != 0U && opensExchange ? descriptorRts : 0U;
    const uint32_t lastAck = ac->txopLeft < 1 && !fragmentsFollow && control->rate < firstHtRate ? descriptorLastAck : 0U;
    if(waiting != 0U) {
      reg(waitDescriptor) = ack | ctsToSelf | rts | lastAck | address;
      reg(waitDuration) = duration;
      reg(waitLength) = lengthWord(control, length);
      if(control->rate >= firstHtRate) { reg(waitHt) = htWord(control, length); }
      return;
    }
    const uint32_t index = ac->index;
    const uint32_t lifetime = lmacConfMib.lifetime;
    const uint32_t spent = (*reinterpret_cast<volatile uint32_t*>(macClock) - control->queuedAt) >> 10U;
    uint32_t left = lifetime - spent;
    if(lifetime < left) { left = lifetimeFloor; }
    acReg(index, acLifetime) = (left & 0xfffU) << 12U;
    acReg(index, acDescriptor) = ack | descriptorAc | ctsToSelf | rts | lastAck | address;
    acReg(index, acDuration) = duration;
    acReg(index, acLength) = lengthWord(control, length);
    if(control->rate >= firstHtRate) { acReg(index, acHt) = htWord(control, length); }
  }

  // Sends the next frame of the exchange: the next one of a TXOP or fragment burst goes to the
  // waiting queue; a group frame of a TXOP contends again.
  void IRAM_ATTR lmacContinueFrameExchangeSequence(Ac* ac) {
    EsfBuf* buffer = ac->frame;
    if(buffer == nullptr) { halt(614U); }
    if(our_tx_eb != nullptr) { return; }
    if(waitFrame != nullptr) { halt(621U); }
    our_tx_eb = buffer;
    const TxControl* control = controlOf(buffer);
    ac->frame = nullptr;
    if((control->flags & frameOwnRate) != 0U) { return; }
    if(ac->txopActive == 0U && ac->txopLeft >= 1) { ac->txopStarting = 1U; }
    if(ac->txopLimit != 0U && ((ac->txopActive != 0U && ac->txopRoom != 0U) || ac->txopStarting != 0U)) {
      EsfBuf* next = ppFetchTxQFirstAvail(tidOf(control->flags));
      if(next != nullptr) {
        if((control->flags & (frameGroup | frameNoAck)) != 0U) {
          if((control->flags & frameResend) != 0U && triesOf(control) < 2U) { return; }
          ac->frame = next;
          lmacPrepareImrTxFrame(ac, 0U);
          wDev_EnableTransmit(ac->index, 0U, 0U);
          return;
        }
        waitFrame = next;
        lmacPrepareImrTxFrame(ac, 1U);
        lmacSetWaitQueue(ac, ackFrame);
        return;
      }
    }
    if(!moreFragments(control->flags)) { return; }
    EsfBuf* next = ppFetchTxQFirstAvail(tidOf(control->flags));
    if(next == nullptr) { return; }
    waitFrame = next;
    lmacPrepareImrTxFrame(ac, 1U);
    lmacSetWaitQueue(ac, ackFrame);
  }

  // Gives the frame and the rest of its MSDU's fragments back to pp with status.
  void IRAM_ATTR lmacDiscardMSDU(Ac* ac, EsfBuf* buffer, uint32_t status, uint32_t post) {
    do {
      ac->discarded++;
      TxControl* control = controlOf(buffer);
      control->status = static_cast<uint8_t>(status);
      lmacTxDone(buffer, moreFragments(control->flags) ? 0U : post);
      const uint32_t flags = controlOf(buffer)->flags;
      if(!moreFragments(flags)) { return; }
      buffer = ppDequeueTxQ(tidOf(flags));
    } while(buffer != nullptr);
  }

  // A block ACK request goes back to pp for its record; any other frame by the limit it reached.
  void IRAM_ATTR discardOrRecord(Ac* ac, EsfBuf* buffer, uint32_t post) {
    const TxControl* control = controlOf(buffer);
    if((control->flags & frameBar) != 0U) {
      ppRecordBarRRC(tidOf(control->flags), (triesOf(control) + 2U) & 0xffU);
      ets_post(barPriority, barSignal, tidOf(controlOf(buffer)->flags));
    } else if(shortOf(control) >= lmacConfMib.shortRetryLimit) {
      lmacDiscardMSDU(ac, buffer, statusShortLimit, post);
    } else if(longOf(control) >= lmacConfMib.longRetryLimit) {
      lmacDiscardMSDU(ac, buffer, statusLongLimit, post);
    } else {
      lmacDiscardMSDU(ac, buffer, statusDiscarded, post);
    }
  }

  void IRAM_ATTR lmacDiscardFrameExchangeSequence(Ac* ac) {
    if(ac->state != stateDiscard) { halt(756U); }
    EsfBuf* buffer = ac->frame;
    ac->frame = nullptr;
    ac->state = stateIdle;
    discardOrRecord(ac, buffer, 1U);
  }

  void IRAM_ATTR lmacTryTxopEnd(Ac* ac, uint32_t active) {
    if(ac->txopStarting != 0U) {
      ac->txopActive = static_cast<uint8_t>(active);
      ac->txopStarting = 0U;
    }
  }

  // The exchange ended before its frame went out: a TXOP with room goes on with the next frame.
  uint32_t IRAM_ATTR lmacEndFailNoStart(Ac* ac) {
    uint32_t keep = 0U;
    if(ac->txopActive != 0U) {
      ac->frame = ac->txopRoom != 0U ? ppFetchTxQFirstAvail(tidOf(controlOf(ac->frame)->flags)) : nullptr;
      if(ac->frame != nullptr) {
        keep = lmacRetryTxFrame(ac, 0U);
      } else {
        ac->txopActive = 0U;
      }
    } else {
      lmacTryTxopEnd(ac, 0U);
    }
    ac->endReason = 9U;
    return keep;
  }

  void IRAM_ATTR lmacEndFailFrag(Ac* ac) {
    if(ac->txopActive != 0U) {
      ac->txopActive = 0U;
    } else {
      lmacTryTxopEnd(ac, 0U);
    }
    ppRollBackTxQ(waitFrame);
    ac->endReason = 12U;
  }

  uint32_t IRAM_ATTR lmacEndFailTxop(Ac* ac) {
    ac->frame = waitFrame;
    const uint32_t keep = lmacRetryTxFrame(ac, 1U);
    ac->endReason = 11U;
    return keep;
  }

  // A discarded exchange: what becomes of the waiting frame and of the access category's TXOP.
  uint32_t IRAM_ATTR endDiscarded(Ac* ac, EsfBuf*& done) {
    ac->state = stateIdle;
    if(our_tx_eb == nullptr) {
      if(ac->frame == nullptr || waitFrame != nullptr) { halt(857U); }
      done = ac->frame;
      return lmacEndFailNoStart(ac);
    }
    done = our_tx_eb;
    if(waitFrame != nullptr) {
      if(ac->frame != nullptr) { halt(862U); }
      lmacClearWaitQueue(ac, ackFrameOf(our_tx_eb));
      if(moreFragments(controlOf(our_tx_eb)->flags)) {
        lmacEndFailFrag(ac);
        return 0U;
      }
      return lmacEndFailTxop(ac);
    }
    if(ac->frame != nullptr) {
      lmacTryTxopEnd(ac, 1U);
      ac->state = stateQueued;
      ac->endReason = 13U;
      return 1U;
    }
    lmacTryTxopEnd(ac, 0U);
    if(ac->txopActive != 0U) { ac->txopActive = 0U; }
    ac->endReason = 10U;
    return 0U;
  }

  // A delivered frame: the waiting frame goes out next, or the access category's own, or the
  // TXOP ends; a block ACK settles the frames it covers.
  uint32_t IRAM_ATTR endSucceeded(Ac* ac, bool& keepWaiting) {
    ac->state = stateIdle;
    if(our_tx_eb == nullptr) { halt(905U); }
    if(waitFrame != nullptr) {
      waitAckFrame = static_cast<uint8_t>(ackFrameOf(our_tx_eb));
      lmacTryTxopEnd(ac, 1U);
      ac->frame = waitFrame;
      Tx_Copy2Queue(ac->index);
      ac->endReason = 0U;
      ac->state = stateQueued;
      lmacRecycleMPDU(ac, our_tx_eb, 0U);
      keepWaiting = true;
      return 1U;
    }
    if(ac->frame != nullptr) {
      lmacTryTxopEnd(ac, 1U);
      ac->state = stateQueued;
      ac->endReason = 4U;
      lmacRecycleMPDU(ac, our_tx_eb, 0U);
      return 1U;
    }
    if((controlOf(our_tx_eb)->flags & frameBlockAck) == 0U) {
      lmacTryTxopEnd(ac, 0U);
      if(ac->txopActive != 0U) { ac->txopActive = 0U; }
      ac->endReason = 3U;
      lmacRecycleMPDU(ac, our_tx_eb, 1U);
      return 0U;
    }
    uint8_t tid = 0U;
    uint16_t sequence = 0U;
    uint32_t low = 0U;
    uint32_t high = 0U;
    wDev_GetBAInfo(&tid, &sequence, &low, &high);
    const TxControl* control = controlOf(our_tx_eb);
    const uint32_t tries = (control->flags & frameBar) != 0U ? (triesOf(control) + 1U) & 0xffU : 0U;
    ppTxqUpdateBitmap(tidOf(control->flags), sequence, low, high, tries);
    ets_post(barPriority, barSignal, tidOf(controlOf(our_tx_eb)->flags));
    lmacTryTxopEnd(ac, 0U);
    ac->endReason = 1U;
    return 0U;
  }

  // The frame failed but may go again: it is retried unless it is an aggregate that already
  // went once and is too long for RTS or has used its tries.
  uint32_t IRAM_ATTR endRetried(Ac* ac) {
    if(ac->state != stateSending && ac->state != stateQueued) { halt(970U); }
    if(our_tx_eb == nullptr) {
      ac->state = stateRetry;
      const uint32_t keep = lmacRetryTxFrame(ac, 0U);
      ac->endReason = 5U;
      return keep;
    }
    if(waitFrame != nullptr) {
      lmacClearWaitQueue(ac, ackFrameOf(our_tx_eb));
      ppRollBackTxQ(waitFrame);
      ac->frame = our_tx_eb;
      ac->state = stateRetry;
      const uint32_t keep = lmacRetryTxFrame(ac, 0U);
      ac->endReason = 6U;
      return keep;
    }
    if(ac->frame != nullptr) { halt(985U); }
    const TxControl* control = controlOf(our_tx_eb);
    const uint32_t tries = triesOf(control);
    if((control->flags & frameOwnRate) != 0U && tries >= 1U && (lengthOf(our_tx_eb) > lmacConfMib.rtsThreshold || tries >= 3U)) { return 0U; }
    ac->frame = our_tx_eb;
    ac->state = stateRetry;
    if(ac->txopActive != 0U) { ac->txopActive = 0U; }
    const uint32_t keep = lmacRetryTxFrame(ac, 0U);
    ac->endReason = 7U;
    return keep;
  }

  // Ends the exchange of the active access category, which stays active while it keeps sending.
  void IRAM_ATTR lmacEndFrameExchangeSequence(Ac* ac, uint32_t retry) {
    uint32_t keep = 0U;
    bool keepWaiting = false;
    if(retry != 0U) {
      keep = endRetried(ac);
    } else if(ac->state == stateDiscard) {
      EsfBuf* done = nullptr;
      keep = endDiscarded(ac, done);
      discardOrRecord(ac, done, ac->state == stateIdle ? 1U : 0U);
    } else if(ac->state == stateSucceeded) {
      keep = endSucceeded(ac, keepWaiting);
    } else {
      halt(964U);
    }
    our_tx_eb = nullptr;
    if(!keepWaiting) { waitFrame = nullptr; }
    if(keep == 0U) { active = noneActive; }
    if(ac->txopStarting != 0U) { halt(1009U); }
  }

  // Marks the frame of index, or the frame on air for it, so it is dropped instead of retried;
  // a category whose queue would not stop drops its frame now.
  void IRAM_ATTR lmacDisableTransmit(uint32_t index) {
    ets_intr_lock();
    reg(queueControl) |= queuesHalt;
    ets_intr_unlock();
    ets_delay_us(disableSettleUs);
    ets_intr_lock();
    acReg(index, acDescriptor) &= ~acHalt;
    reg(queueControl) &= ~queuesHalt;
    Ac* ac = acAt(index);
    if((ac->state == stateQueued && index == rtsAc) || (acReg(index, acDescriptor) & acEnable) != 0U) {
      acReg(index, acDescriptor) &= ~acEnable;
      ac->state = stateDiscard;
      if(ac->frame != nullptr) { lmacDiscardFrameExchangeSequence(ac); }
    } else if(ac->frame != nullptr) {
      controlOf(ac->frame)->flags |= frameDisabled;
    } else if(our_tx_eb != nullptr && ac->index == acOf(controlOf(our_tx_eb))) {
      controlOf(our_tx_eb)->flags |= frameDisabled;
    }
    ets_intr_unlock();
  }

  // Ends an exchange that has failed, or retries it: the active category's frame with its retry
  // bit set when setRetryBit, another one through contention.
  void IRAM_ATTR failOrRetry(Ac* ac, EsfBuf* buffer, bool limited, bool setRetryBit, uint32_t line) {
    if(limited) {
      ac->state = stateDiscard;
      if(active == ac->index) {
        lmacEndFrameExchangeSequence(ac, 0U);
      } else {
        lmacDiscardFrameExchangeSequence(ac);
      }
      return;
    }
    if(active == ac->index) {
      if(setRetryBit) { buffer->data[1] |= retryBit; }
      lmacEndFrameExchangeSequence(ac, 1U);
      return;
    }
    if(ac->state != stateQueued) { halt(line); }
    ac->state = stateRetried;
    lmacRetryTxFrame(ac, 0U);
  }

  // A frame that got no CTS or, unprotected and short, no ACK.
  void IRAM_ATTR lmacProcessShortRetryFail(Ac* ac, EsfBuf* buffer, uint32_t countTry) {
    if(buffer == nullptr) { halt(1123U); }
    uint32_t retries = ac->shortRetries;
    if(retries < lmacConfMib.shortRetryLimit) {
      retries = (retries + 1U) & 0xffU;
      ac->shortRetries = static_cast<uint8_t>(retries);
    }
    TxControl* control = controlOf(buffer);
    if(retries >= lmacConfMib.shortRetryLimit) {
      ac->cw = ac->cwMin;
    } else if(ac->cw < ac->cwMax) {
      ac->cw++;
    }
    control->info = (control->info & ~shortMask) | (((shortOf(control) + 1U) & 0x3fU) << shortShift);
    if(active == ac->index) {
      const uint32_t tries = triesOf(control);
      if(countTry == 0U || (tries < shortOf(control) && (control->flags & frameOwnRate) == 0U)) { setTries(control, tries + 1U); }
    }
    if(ac->state != stateSending && ac->state != stateQueued) { halt(1140U); }
    const bool limited = rcReachRetryLimit(control) != 0U || shortOf(control) >= lmacConfMib.shortRetryLimit || lmacMSDUAged(buffer) != 0U;
    failOrRetry(ac, buffer, limited, our_tx_eb == buffer && (control->flags & (frameOwnRate | frameBar)) == 0U, 1175U);
  }

  // A frame that got no ACK after its RTS or for its long body; it counts on the frame on air.
  void IRAM_ATTR lmacProcessLongRetryFail(Ac* ac) {
    uint32_t retries = ac->longRetries;
    if(retries < lmacConfMib.longRetryLimit) {
      retries = (retries + 1U) & 0xffU;
      ac->longRetries = static_cast<uint8_t>(retries);
    }
    if(retries >= lmacConfMib.longRetryLimit) {
      ac->cw = ac->cwMin;
    } else if(ac->cw < ac->cwMax) {
      ac->cw++;
    }
    TxControl* control = controlOf(our_tx_eb);
    control->info = (control->info & ~longMask) | (((longOf(control) + 1U) & 0x3fU) << longShift);
    if(active == ac->index) { setTries(control, triesOf(control) + 1U); }
    if(ac->state != stateSending && ac->state != stateQueued) { halt(1259U); }
    const bool limited = rcReachRetryLimit(control) != 0U || longOf(control) >= lmacConfMib.longRetryLimit || lmacMSDUAged(our_tx_eb) != 0U;
    failOrRetry(ac, our_tx_eb, limited, (control->flags & frameOwnRate) == 0U, 1281U);
  }

  // Sends the access category's frame again: inside a TXOP at once with a fresh rate, else
  // through contention. 1 when the category stays active.
  uint32_t IRAM_ATTR lmacRetryTxFrame(Ac* ac, uint32_t waiting) {
    EsfBuf* buffer = ac->frame;
    TxControl* control = controlOf(buffer);
    if((control->flags & frameDisabled) != 0U) {
      ac->frame = nullptr;
      ac->state = stateIdle;
      if(buffer != nullptr) { lmacDiscardAgedMSDU(ac, buffer, 1U); }
      return 0U;
    }
    if(ac->txopActive == 0U) {
      lmacTryTxopEnd(ac, 0U);
      if(waiting == 0U) { rcGetRate(ac->frame->trc, controlOf(ac->frame)); }
      lmacTxFrame(ac->frame, ac->index);
      return 0U;
    }
    if(waiting != 0U) {
      Tx_Copy2Queue(ac->index);
      ac->state = stateQueued;
      wDev_EnableTransmit(ac->index, 0U, 0U);
      return 1U;
    }
    const uint8_t rate = control->rate;
    ac->txopNav = static_cast<int16_t>(navOf(control));
    rcGetRate(buffer->trc, control);
    control = controlOf(ac->frame);
    if(control->rate != rate) {
      ppCalFrameTimes(ac->frame);
      control = controlOf(ac->frame);
    }
    ac->txopNav = static_cast<int16_t>(ac->txopNav + (static_cast<int32_t>(control->airtime) - static_cast<int32_t>(navOf(control))));
    lmacImrTxFrame(ac);
    return 1U;
  }

  // Hands a frame that is done to pp; with post, pp also hears when its access category is idle.
  void IRAM_ATTR lmacTxDone(EsfBuf* buffer, uint32_t post) {
    ppEnqueueTxDone(buffer);
    TxControl* control = controlOf(buffer);
    if((control->flags & frameData) != 0U && (control->flags & frameOwnRate) == 0U) { rcUpdateTxDone(buffer->trc, control); }
    pp_post(txDoneSignal);
    if(post != 0U && lmacIsIdle(acOf(controlOf(buffer))) != 0U) { pp_post(acOf(controlOf(buffer))); }
  }

}  // namespace

extern "C" {

void lmacInitAc(uint32_t index, uint32_t aifs, uint32_t cwMin, uint32_t cwMax, uint32_t txopLimit) {
  Ac* ac = acAt(index);
  ac->index = static_cast<uint8_t>(index);
  ac->aifs = static_cast<uint8_t>(aifs);
  ac->cwMax = static_cast<uint8_t>(cwMax);
  ac->cwMin = static_cast<uint8_t>(cwMin);
  ac->cw = static_cast<uint8_t>(cwMin);
  ac->txopLimit = static_cast<uint16_t>(txopLimit);
  ac->shortRetries = 0U;
  ac->longRetries = 0U;
  ac->state = stateIdle;
  ac->recycled = 0U;
  ac->discarded = 0U;
}

void lmacInit() {
  lmacConfMib.longRetryLimit = 11U;
  lmacConfMib.shortRetryLimit = 11U;
  lmacConfMib.fragThreshold = 0x92aU;
  lmacConfMib.rtsThreshold = 0x92aU;
  lmacConfMib.lifetime = 0x100U;
  lmacConfMib.reserved = 0x200U;
  lmacConfMib.slot = 9U;
  lmacConfMib.basicRates = 0x15fU;
  lmacConfMib.rateMask = 0xfffU;
  lmacInitAc(2U, 3U, 4U, 10U, 0U);
  lmacInitAc(3U, 7U, 4U, 10U, 0U);
  lmacInitAc(1U, 2U, 3U, 4U, 0xbc0U);
  lmacInitAc(0U, 2U, 2U, 3U, 0x5e0U);
  lmacInitAc(4U, 2U, 4U, 10U, 0U);
  lmacInitAc(7U, 2U, 5U, 10U, 0U);
  active = noneActive;
  RC_SetBasicRate(lmacConfMib.basicRates, 1U);
  rcAttach();
}

// Both retry limits, kept within 5..20.
void lmacSetRetryLimit(uint32_t limit) {
  uint32_t clamped = limit > 20U ? 20U : limit;
  clamped &= 0xffU;
  if(clamped < 5U) { clamped = 5U; }
  lmacConfMib.shortRetryLimit = static_cast<uint8_t>(clamped);
  lmacConfMib.longRetryLimit = static_cast<uint8_t>(clamped);
}

uint32_t IRAM_ATTR lmacIsActive() { return active < noneActive ? 1U : 0U; }

uint32_t IRAM_ATTR lmacIsIdle(uint32_t index) { return acAt(index)->state == stateIdle ? 1U : 0U; }

Ac* IRAM_ATTR GetAccess(uint32_t index) { return acAt(index); }

void IRAM_ATTR lmacSetAcParam(uint32_t index, uint32_t aifs, uint32_t cwMin, uint32_t cwMax, uint32_t txopLimit) {
  ets_intr_lock();
  Ac* ac = acAt(index);
  ac->cwMin = static_cast<uint8_t>(cwMin);
  ac->aifs = static_cast<uint8_t>(aifs);
  ac->cwMax = static_cast<uint8_t>(cwMax);
  if(cwMax < ac->cw) {
    ac->cw = static_cast<uint8_t>(cwMax);
  } else if(ac->cw < cwMin) {
    ac->cw = static_cast<uint8_t>(cwMin);
  }
  ac->txopLimit = static_cast<uint16_t>(txopLimit);
  ets_intr_unlock();
}

// The MAC started sending the frame of queue, or of the active category from the waiting queue.
void IRAM_ATTR lmacProcessTXStartData(uint32_t queue) {
  uint32_t index = (queue == waitQueue ? active : queue) & 0xffU;
  if(index >= acs) { halt(571U); }
  Ac* ac = acAt(index);
  if(ac->state != stateQueued) {
    if(active >= noneActive) { return; }
    index = active;
    ac = acAt(index);
    if(ac->state != stateQueued) { halt(583U); }
  }
  active = static_cast<uint8_t>(index);
  if(queue == waitQueue) {
    lmacClearWaitQueue(ac, waitAckFrame);
    waitFrame = nullptr;
  }
  if(ac->frame == nullptr) { halt(591U); }
  ac->state = stateSending;
  lmacContinueFrameExchangeSequence(ac);
  lmacProcessCollisions();
}

// The active category's frame was delivered; its ACK came with rssi.
void IRAM_ATTR lmacProcessTxSuccess(uint32_t /*index*/, uint32_t rssi) {
  if(lmacIsActive() == 0U) { return; }
  if(lmacIsActive() == 0U) { halt(680U); }
  if(our_tx_eb == nullptr) { halt(683U); }
  Ac* ac = acAt(active);
  if(ac->state != stateSending) { halt(684U); }
  TxControl* control = controlOf(our_tx_eb);
  const uint32_t flags = control->flags;
  uint8_t ackRssi = static_cast<uint8_t>(rssi);
  if((flags & (frameGroup | frameNoAck)) != 0U || ((flags & frameOwnRate) != 0U && (flags & frameBlockAck) == 0U)) {
    ac->shortRetries = 0U;
    ac->longRetries = 0U;
    ackRssi = static_cast<uint8_t>(noRssi);
    ac->cw = ac->cwMin;
  } else if((flags & frameRts) != 0U) {
    ac->cw = ac->cwMin;
    ac->shortRetries = 0U;
    ac->longRetries = 0U;
  } else {
    ac->cw = ac->cwMin;
    ac->shortRetries = 0U;
  }
  control->ackRssi = ackRssi;
  control = controlOf(our_tx_eb);
  if((control->flags & frameResend) != 0U && triesOf(control) < 2U) {
    setTries(control, triesOf(control) + 1U);
    lmacEndFrameExchangeSequence(ac, 1U);
    return;
  }
  ac->state = stateSucceeded;
  lmacEndFrameExchangeSequence(ac, 0U);
}

void IRAM_ATTR lmacDiscardAgedMSDU(Ac* ac, EsfBuf* buffer, uint32_t post) { lmacDiscardMSDU(ac, buffer, statusDiscarded, post); }

void IRAM_ATTR lmacRecycleMPDU(Ac* ac, EsfBuf* buffer, uint32_t post) {
  ac->recycled++;
  controlOf(buffer)->status = statusAcked;
  lmacTxDone(buffer, post);
}

// The categories whose transmit timed out stop and drop or mark their frames.
void IRAM_ATTR lmacProcessTxTimeout() {
  uint32_t pending = (reg(txTimeouts) >> 16U) & 0xfffU;
  reg(txTimeouts) &= 0xf000ffffU;
  while(pending != 0U) {
    const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
    lmacDisableTransmit(index & 0xffU);
    pending &= ~(static_cast<uint32_t>(1U) << index);
  }
}

void IRAM_ATTR lmacProcessAllTxTimeout() { pp_post(txTimeoutSignal); }

void IRAM_ATTR lmacProcessCollisions() {
  uint32_t collisions = wDev_GetTxqCollisions();
  if(collisions == 0U) { return; }
  while(collisions != 0U) {
    const uint32_t index = static_cast<uint32_t>(__builtin_ctz(collisions)) & 0xffU;
    wDev_ProcessCollision(index);
    lmacProcessCollision(index);
    collisions &= ~(static_cast<uint32_t>(1U) << index);
  }
  wDev_ClearTxqCollisions();
}

// Another category won the medium: a protected or short frame counts a short retry, a long one
// a long retry.
void IRAM_ATTR lmacProcessCollision(uint32_t index) {
  if(index >= acs) { halt(1086U); }
  Ac* ac = acAt(index);
  EsfBuf* buffer = ac->frame;
  if(buffer == nullptr) { return; }
  if(ac->state != stateQueued) { halt(1095U); }
  if((controlOf(buffer)->flags & (frameRts | frameCtsToSelf)) != 0U || lmacConfMib.rtsThreshold >= lengthOf(buffer)) {
    lmacProcessShortRetryFail(ac, buffer, 1U);
  } else {
    lmacProcessLongRetryFail(ac);
  }
}

// The frame has waited out its lifetime, but for 5 TU.
uint32_t IRAM_ATTR lmacMSDUAged(const EsfBuf* buffer) {
  const uint32_t spent = *reinterpret_cast<volatile uint32_t*>(macClock) - controlOf(buffer)->queuedAt;
  return ((lmacConfMib.lifetime - lifetimeFloor) << 10U) < spent ? 1U : 0U;
}

void IRAM_ATTR lmacProcessCtsTimeout(uint32_t index) {
  Ac* ac = acAt(index);
  if(ac->state != stateQueued) { return; }
  if(ac->frame == nullptr) { halt(1303U); }
  lmacProcessShortRetryFail(ac, ac->frame, 1U);
}

void IRAM_ATTR lmacProcessAckTimeout() {
  if(lmacIsActive() == 0U) { return; }
  if(lmacIsActive() == 0U) { halt(1321U); }
  Ac* ac = acAt(active);
  if((controlOf(our_tx_eb)->flags & frameRts) != 0U) {
    ac->cw = ac->cwMin;
    ac->shortRetries = 0U;
    lmacProcessLongRetryFail(ac);
  } else {
    lmacProcessShortRetryFail(ac, our_tx_eb, 0U);
  }
}

void IRAM_ATTR lmacProcessRtsStart(uint32_t index) { active = static_cast<uint8_t>(index); }

void IRAM_ATTR lmacProcessTxRtsError(uint32_t error, uint32_t index) {
  if(lmacIsActive() == 0U) { return; }
  if(lmacIsActive() == 0U) { halt(1350U); }
  if(index != active) { halt(1351U); }
  if(error == 1U || error == 3U) {
    lmacProcessCtsTimeout(index);
    return;
  }
  if((error >= 16U && error <= 17U) || error == 192U) {
    Ac* ac = acAt(active);
    ac->state = stateDiscard;
    lmacEndFrameExchangeSequence(ac, 0U);
    return;
  }
  sdkPrintf(rtsErrorText, error);
  halt(1370U);
}

void IRAM_ATTR lmacProcessTxError(uint32_t error) {
  if(lmacIsActive() == 0U) { return; }
  if(lmacIsActive() == 0U) { halt(1389U); }
  if(error == 1U || error == 3U) {
    lmacProcessAckTimeout();
    return;
  }
  if((error >= 16U && error <= 17U) || (error >= 192U && error <= 193U)) {
    Ac* ac = acAt(active);
    ac->state = stateDiscard;
    lmacEndFrameExchangeSequence(ac, 0U);
    return;
  }
  sdkPrintf(txErrorText, error);
  halt(1411U);
}

// Queues the frame on its access category with a random backoff. A frame longer than the RTS
// threshold is protected; one that has spent three tries in a retry goes on as a long retry.
void IRAM_ATTR lmacTxFrame(EsfBuf* buffer, uint32_t index) {
  Ac* ac = acAt(index);
  const uint8_t state = ac->state;
  if(state != stateIdle && state != stateRetry && state != stateRetried) { halt(1582U); }
  if(state == stateRetried) {
    if(ac->frame != buffer) { halt(1585U); }
  } else {
    ac->frame = buffer;
    if(buffer == nullptr) { halt(1590U); }
    TxControl* control = controlOf(buffer);
    if(lengthOf(buffer) > lmacConfMib.rtsThreshold && (control->flags & frameGroup) == 0U) { control->flags = (control->flags | frameRts) & ~frameRated; }
    if((control->flags & frameRated) != 0U && ac->state == stateRetry && triesOf(control) >= 3U) {
      control->info = (control->info & ~longMask) | (shortOf(control) << longShift);
      control->flags = (control->flags | frameRts) & ~frameRated;
      control->info &= ~shortMask;
    }
    lmacSetTxFrame(ac, 0U);
  }
  const uint32_t backoff = *reinterpret_cast<volatile uint32_t*>(macRandom) & ((static_cast<uint32_t>(1U) << ac->cw) - 1U) & 0xffffU;
  ac->state = stateQueued;
  wDev_EnableTransmit(ac->index, ac->aifs, backoff);
}

void IRAM_ATTR lmacRxDone(void* buffer) {
  ppEnqueueRxq(buffer);
  pp_post(rxDoneSignal);
}

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
