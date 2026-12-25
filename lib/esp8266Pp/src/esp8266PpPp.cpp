#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp pp.o, in source: the packet path between net80211 and the MAC. A frame to send
// is queued per peer and TID in one of eight queues, or waits while its interface sleeps, or, a
// group frame of the soft AP, is held for the next DTIM; lmac takes the frames of an access
// category from its queues in turn. pp's task drains what the interrupts hand over: frames that
// are done, received frames, the wait queues and the watchdog. Received frames update the peer's
// rate control and power save state and calibrate the crystal's frequency offset from beacons.
#ifndef NONOSDK22x_190703
#error "esp8266PpPp replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266PpTypes.hpp"

namespace {

  // One transmit queue: its frames, the tries of its block ack request, its sequence, the TID,
  // peer and interface it holds frames of, whether it is a group queue, whether lmac took its
  // last frame, the frame to retry and its block ack bitmap.
  struct TxQueue {
    EsfBuf* head;
    EsfBuf** tail;
    uint8_t barTries;
    uint8_t held;
    int16_t sequence;
    uint8_t tid;
    uint8_t node;
    uint8_t interface;
    uint8_t group;
    uint8_t selected;
    uint8_t reserved[3];
    EsfBuf* retry;
    uint32_t bitmapHigh;
    uint32_t bitmapLow;
  };

  // A list of frame buffers, linked by next.
  struct EsfList {
    EsfBuf* head;
    EsfBuf** tail;
  };

  // The queues: those in use, those of each access category and the one each serves next, the
  // queues, the frames waiting for their interface, the frames done and received, the transmit
  // callbacks and two counters of beacons.
  struct Txq {
    uint32_t used;
    uint32_t acQueues[4];
    uint8_t current[4];
    TxQueue queues[8];
    EsfList waiting[2];
    EsfList done;
    EsfList received;
    uint32_t callbackMask;
    void (*callbacks[10])(EsfBuf* buffer);
    uint32_t beaconsSent;
    uint32_t beaconsQueued;
  };

  static_assert(sizeof(TxQueue) == 32U && offsetof(TxQueue, tid) == 12U && offsetof(TxQueue, retry) == 20U, "the SDK's queue layout");
  static_assert(offsetof(Txq, queues) == 24U && offsetof(Txq, waiting) == 0x118U && offsetof(Txq, done) == 0x128U, "the SDK's txq layout");
  static_assert(offsetof(Txq, callbackMask) == 0x138U && offsetof(Txq, beaconsSent) == 0x164U && sizeof(Txq) == 0x16cU, "the SDK's txq layout");

  // The frequency calibration from a scan's probe responses: their count, average and sum, the
  // retries of the scan, whether one runs and whether calibration is forced, and the scan's
  // callback.
  struct FreqScan {
    int16_t count;
    int16_t average;
    int32_t sum;
    int16_t retries;
    uint8_t active;
    uint8_t forced;
    void (*callback)(void* argument, int status);
    void* argument;
  };

  static_assert(sizeof(FreqScan) == 20U, "the SDK's freq_change_sta_scan layout");

}  // namespace

extern "C" {
#include <ets_sys.h>

extern uint8_t g_ic[];
extern uint8_t wDevCtrl[];
extern uint8_t gScanStruct[];
extern uint8_t chip6_phy_init_ctrl[];
extern void (*promiscuous_cb)(uint8_t* buffer, uint16_t length);
extern uint8_t TmpSTAAPCloseAP;
extern uint8_t BcnWithMcastSendCnt;
extern uint8_t PendFreeBcnEb;
extern uint8_t ap_freq_force_to_scan;
extern int16_t TestStaFreqCalValInput;
extern int16_t TestStaFreqCalValDev;
extern uint8_t TestStaFreqCalValOK;
extern void* flashchip;

uint32_t soft_wdt_interval = 1600000U;
uint16_t NoiseTimerInterval = 100U;
uint16_t sleep_start_wait_time = 240U;
uint8_t CanDoFreqCal = 1U;
uint8_t test_freq_val_first = 1U;
uint8_t* tcb = reinterpret_cast<uint8_t*>(0x3fffdcb0U);

uint8_t pend_flag_noise_check;
uint8_t pend_flag_periodic_cal;
uint8_t idle_timer_reopen_flag;
uint8_t dbg_stop_sw_wdt;
uint8_t dbg_stop_hw_wdt;
uint8_t total_buffed_eb_num;
EsfBuf* buffed_eb_arr[10];
FreqScan freq_change_sta_scan;
uint8_t test_freq_val_force_flag;
int16_t TestStaFreqCalValFilter;
int16_t PktsNumInOneChk;
int32_t AllFreqOffsetInOneChk;
int16_t AvgFreqOffsetInOneChk;
int16_t HighestFreqOffsetInOneChk;
int16_t LowestFreqOffsetInOneChk;
int16_t pktnum_sta_freqcal;
int16_t all_freqoffset_sta_freqcal;
int16_t avg_freqoffset_sta_freqcal;
ETSTimer DefFreqCalTimer;
uint16_t PktNumInOneChk;

int ets_memcmp(const void* left, const void* right, size_t length);
void Wait_SPI_Idle(void* chip);
void Cache_Read_Enable_New();
void system_restart_local();
bool system_rtc_mem_write(uint8_t block, const void* source, uint16_t length);
void wDev_MacTim1Arm(uint32_t microseconds);
void wDev_MacTim1SetFunc(void (*callback)());
void wDev_AppendRxBlocks(DmaDescriptor* first, DmaDescriptor* last, uint32_t count);
DmaDescriptor* lldesc_num2link(DmaDescriptor* first, uint32_t count);
int read_hw_noisefloor();
void noise_check_loop(int a, int b);
void periodic_cal_top(int a);
void chip_v6_set_chan_offset(uint8_t ieee, int offset);
const uint8_t* chm_get_current_channel();
void esf_buf_setup();
void esf_buf_recycle(void* buffer, uint32_t type);
void tx_pwctrl_background(int a, int b);
void pbuf_free(void* pbuf);

uint32_t pm_rf_is_closed();
uint32_t fpm_rf_is_closed();
uint8_t fpm_allow_tx();
void fpm_do_wakeup();
uint8_t pm_allow_tx(uint32_t interface);
void pm_post(int event);
int pm_is_waked();
uint32_t pm_scan_unlocked();
void pm_incr_active_cnt();
void pm_enable_gpio_wakeup();
int pm_assoc_parse(const uint8_t* response);
void pm_set_addr(uint32_t interface, const uint8_t* node);
uint8_t pm_sleep_for(const uint8_t* node);
void pm_onBcnRx(EsfBuf* buffer, const uint8_t* body, const uint8_t* end);

Trc* rc_get_trc(uint32_t interface, const uint8_t* node);
void rcUpdateRxDone(Trc* trc, const uint8_t* rssi);
void rcGetSched(Trc* trc, TxControl* control);
uint16_t RC_GetAckTime(uint32_t rate);
uint16_t RC_GetBlockAckTime(uint32_t rate);
uint16_t RC_GetCtsTime(uint32_t rate, uint32_t length, uint32_t extra);
uint8_t ic_is_pure_sta(uint32_t interface);

void* GetAccess(uint32_t index);
uint32_t lmacIsIdle(uint32_t index);
uint32_t lmacMSDUAged(const EsfBuf* buffer);
void lmacDiscardAgedMSDU(void* ac, EsfBuf* buffer, uint32_t post);
void lmacTxFrame(EsfBuf* buffer, uint32_t index);
void lmacProcessTxTimeout();

uint32_t sta_input(void* vifArg, void* m, int rssi, int nf);
uint32_t hostap_input(void* vifArg, void* m, int rssi, int nf);
void scan_connect_state(void* arg);
void scan_hidden_ssid(uint8_t on);
int scan_start(uint32_t type, uint8_t requester, void (*callback)(void* argument, int status), void* argument);

void PPWdtReset();
void pp_soft_wdt_init();
void pp_soft_wdt_feed();
void pp_soft_wdt_stop();
void pp_soft_wdt_restart();
void system_soft_wdt_feed();
void system_soft_wdt_stop();
void system_soft_wdt_restart();
void pp_soft_wdt_feed_local();
uint8_t RxNodeNum();
uint8_t TxNodeNum();
void pp_disable_noise_timer();
void pp_enable_noise_timer();
void pp_noise_test();
void reset_noise_timer(uint16_t interval);
void pp_disable_idle_timer();
void pp_enable_idle_timer();
void pp_try_enable_idle_timer();
void ppPeocessRxPktHdr(uint8_t* header);
void HdlAllBuffedEb(int discard);
int ppSendPkt(EsfBuf* buffer);
void ppProcessWaitQ();
int ppRegisterTxCallback(void (*callback)(EsfBuf* buffer), int id);
int ppUnregisterTxCallback(int id);
void ppRecycleRxPkt(EsfBuf* buffer);
int ppCheckTxIdle(int interface);
void pp_tx_idle_timeout(void* argument);
uint8_t freq_change_sta_scan_force_enable();
void freq_changle_sta_scan_do_cb(int status);
void freq_change_check_scan_start(void (*callback)(void* argument, int status), void* argument);
void freq_change_check_scan_done(int status, uint32_t type);
void freq_change_check_scan_work(int16_t offset);
void DefFreqCalTimerCB(void* argument);
EsfBuf* ppGetTxQFirstAvail_Locked(uint32_t tid);
void pp_attach();
int ppProcessTxQ(uint8_t index);
EsfBuf* ppFetchTxQFirstAvail(uint32_t tid);
EsfBuf* ppDequeueTxQ(uint32_t tid);
void ppRollBackTxQ(EsfBuf* buffer);
void ppRecordBarRRC(uint32_t tid, uint32_t tries);
void ppTxqUpdateBitmap(uint32_t tid, uint32_t sequence, uint32_t low, uint32_t high, uint32_t tries);
void ppEnqueueTxDone(EsfBuf* buffer);
void ppEnqueueRxq(EsfBuf* buffer);
void ppDiscardMPDU(EsfBuf* buffer);
int pp_post(uint32_t signal);
int pp_post2(uint32_t priority, uint32_t signal, uint32_t parameter);
uint32_t ppCalTxop(uint32_t tid, uint32_t nav, uint32_t limit);
void ppCalFrameTimes(EsfBuf* buffer);
}

int sdkPrintf(const char* format, ...) asm("os_printf_plus");

namespace {

  constexpr uint32_t ppTaskPriority = 32U;
  constexpr uint32_t queueCount = 8U;
  constexpr uint32_t noQueue = 8U;
  constexpr uint32_t bufferedSlots = 10U;
  constexpr int16_t noFreqOffset = 0x7fff;

  // pp's task signals: 0..3 send on an access category, the rest as named.
  enum Signal : uint8_t {
    signalTxDone = 4U,
    signalRx = 5U,
    signalWaiting = 8U,
    signalRxHeader = 9U,
    signalGpioWakeup = 10U,
    signalNone = 11U,
    signalWdt = 12U,
    signalCallback = 13U,
    signalTxTimeout = 14U,
    signals = 15U,
  };

  // TxControl.flags: the interface, the queue, a group frame, a data frame, a probe request to
  // a peer, a frame with a pbuf, recycled as type 4, 5 or 6, kept by its owner, ciphered, sent
  // under a block ack, without power control and a beacon.
  constexpr uint32_t flagInterface = 1U << 1U;
  constexpr uint32_t queueShift = 2U;
  constexpr uint32_t queueMask = 0xfU << queueShift;
  constexpr uint32_t flagGroup = 1U << 7U;
  constexpr uint32_t flagData = 1U << 9U;
  constexpr uint32_t flagNoAck = 1U << 16U;
  constexpr uint32_t flagProbe = 1U << 17U;
  constexpr uint32_t flagPbuf = 1U << 19U;
  constexpr uint32_t flagRecycle4 = 1U << 20U;
  constexpr uint32_t flagRecycle5 = 1U << 21U;
  constexpr uint32_t flagKept = 1U << 27U;
  constexpr uint32_t flagCiphered = 1U << 24U;
  constexpr uint32_t flagBlockAck = 1U << 25U;
  constexpr uint32_t flagNoPowerControl = 1U << 28U;
  constexpr uint32_t flagBeacon = 1U << 29U;
  constexpr uint32_t flagRecycle6 = 1U << 30U;

  // The interface bits of a received frame's header.
  constexpr uint32_t rxBit28 = 1U << 28U;
  constexpr uint32_t rxBit29 = 1U << 29U;
  constexpr uint32_t rxBit30 = 1U << 30U;
  constexpr uint32_t rxBit31 = 1U << 31U;

  // Where a frame goes from admission: sent, waiting for its interface, held for the DTIM.
  enum Admission : uint8_t { admitQueue = 0U,
                             admitWait = 1U,
                             admitHold = 2U,
  };

  constexpr uint32_t wdtFeed = 0x60000914U;
  constexpr uint32_t rtcResetReason = 0x60000730U;
  constexpr uint32_t frequencyCalibration = 0x60001078U;
  constexpr uint32_t wdevControl = 0x600011f8U;
  constexpr uint32_t tsf = 0x3ff20c00U;

  alignas(4) const char sourceFile[] PROGMEM = "pp.c";
  alignas(4) const char rxBlockText[] PROGMEM = "LmacRxBlk:%d\n";
  alignas(4) const char txBlockText[] PROGMEM = "LmacTxBlk:%d\n";
  alignas(4) const char scanTraceText[] PROGMEM = "sta scan trace %d\n";
  alignas(4) const char traceText[] PROGMEM = "sta trace %d\n";
  // ets_printf reads these from RAM.
  const char assertFormat[] = "%s %u\n";
  const char assertName[] = "pp";
  const uint8_t espressifOui[3] = { 0x18U, 0xfeU, 0x34U };
  // The bytes a cipher adds to a frame.
  const uint8_t cipherOverhead[4] = { 4U, 8U, 16U, 12U };

  uint8_t softWdtCount;
  ETSTimer noiseTimer;
  uint8_t noiseSkips;
  uint32_t noiseTicks;
  uint8_t idleTimerArmed;
  ETSTimer idleTimer;
  uint8_t wdtPending;
  uint8_t bufferedRead;
  uint8_t bufferedWrite;
  Txq txqState;
  uint8_t posted[16];
  ETSEvent queue[34];
  uint8_t txPowerFrames;
  uint8_t waitIndex;

  // .data: the noise floor, sampled once from the first received frame, the period of the
  // periodic calibration and the queues.
  int8_t noiseFloor = 23;
  uint32_t calibrationPeriod = 600000U;
  Txq* const txq = &txqState;

  inline __attribute__((always_inline)) volatile uint32_t& reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(address); }

  inline __attribute__((always_inline)) TxControl* controlOf(const EsfBuf* buffer) { return reinterpret_cast<TxControl*>(buffer->control); }

  [[noreturn]] void IRAM_ATTR halt(uint32_t line) {
    ets_printf(assertFormat, assertName, line);
    while(true) {}
  }

  // The lowest set bit of bits, or -1.
  int32_t IRAM_ATTR lowestBit(uint32_t bits) { return bits == 0U ? -1 : static_cast<int32_t>(__builtin_ctz(bits)); }

  // Xtensa's nsau: the leading zeros, 32 for 0.
  uint32_t IRAM_ATTR nsau(uint32_t bits) { return bits == 0U ? 32U : static_cast<uint32_t>(__builtin_clz(bits)); }

  // The access category of a TID, as lmac numbers them.
  uint32_t IRAM_ATTR acOfTid(uint32_t tid) {
    if(tid == 0U || tid == 3U) { return 2U; }
    if(tid < 3U) { return 3U; }
    return tid < 6U ? 1U : 0U;
  }

  void IRAM_ATTR append(EsfList& list, EsfBuf* buffer) {
    buffer->next = nullptr;
    *list.tail = buffer;
    list.tail = &buffer->next;
  }

  void IRAM_ATTR append(TxQueue& txQueue, EsfBuf* buffer) {
    buffer->next = nullptr;
    *txQueue.tail = buffer;
    txQueue.tail = &buffer->next;
  }

  EsfBuf* IRAM_ATTR popLocked(EsfList& list) {
    ets_intr_lock();
    EsfBuf* const buffer = list.head;
    if(buffer != nullptr) {
      list.head = buffer->next;
      if(list.head == nullptr) { list.tail = &list.head; }
      buffer->next = nullptr;
    }
    ets_intr_unlock();
    return buffer;
  }

  // Feeds the hardware watchdog unless stopped for debugging, and the software one too.
  void feedWatchdogs() {
    if(dbg_stop_sw_wdt == 0U) { softWdtCount = 0U; }
    if(dbg_stop_hw_wdt == 0U) { reg(wdtFeed) = 0x73U; }
    wdtPending = 0U;
  }

  void decrementPosted(uint32_t signal) {
    ets_intr_lock();
    posted[signal]--;
    ets_intr_unlock();
  }

  // Sets the flags a frame's type asks for before it is queued.
  void markFrame(EsfBuf* buffer) {
    const uint8_t* const frame = buffer->data;
    TxControl* const control = controlOf(buffer);
    if((frame[4] & 1U) != 0U) { control->flags |= flagGroup; }
    const uint32_t type = frame[0] & 0xcU;
    const uint32_t subtype = frame[0] & 0xf0U;
    if(type == 8U) {
      control->flags |= flagData;
      if(subtype == 0x40U || subtype == 0xc0U) { control->flags &= ~flagData; }
    } else if(type == 0U) {
      if(subtype == 0x80U && (control->flags & flagBeacon) != 0U) {
        txq->beaconsQueued++;
      } else if(subtype == 0x40U && (control->flags & flagGroup) == 0U) {
        control->flags |= flagProbe;
      }
    }
    if((control->flags & flagCiphered) != 0U) { buffer->first->buffer[3] = static_cast<uint8_t>(*reinterpret_cast<const uint16_t*>(frame + 22) >> 4U); }
  }

  // The length a frame's cipher adds, or 4 for an unknown one.
  uint32_t overheadOf(const TxControl* control) {
    const uint32_t cipher = control->cipher & 0xfU;
    return cipher < 4U ? cipherOverhead[cipher] : 4U;
  }

  void IRAM_ATTR addDescriptorLength(DmaDescriptor* descriptor, uint32_t delta) {
    const uint32_t length = (((descriptor->control & 0x00ffffffU) >> 12U) + delta) & 0xfffU;
    descriptor->control = (descriptor->control & 0xff000fffU) | (length << 12U);
  }

  // Grows a frame by its cipher's overhead and sets up the descriptors for the MAC's cipher;
  // 1 when the frame cannot be ciphered.
  uint32_t prepareCipher(EsfBuf* buffer) {
    const TxControl* const control = controlOf(buffer);
    const uint32_t overhead = overheadOf(control);
    buffer->length = static_cast<uint16_t>(buffer->length + overhead);
    addDescriptorLength(buffer->last, overhead);
    if((control->flags & flagCiphered) == 0U) {
      buffer->last->control = (buffer->last->control & 0xbfffffffU) | 0x40000000U;
      return 0U;
    }
    const Trc* const trc = buffer->trc;
    if(trc == nullptr) { return 1U; }
    buffer->first->control = (buffer->first->control & 0xdfffffffU) | 0x20000000U;
    if((control->cipher & 0xfU) != 3U && (control->cipher & 0xfU) != 0U) { halt(3311U); }
    uint32_t* const words = reinterpret_cast<uint32_t*>(buffer->first->buffer);
    uint32_t word = (words[0] & 0xfffff000U) | ((buffer->length + 0xfffcU) & 0xfffU);
    const uint32_t length = word & 0xfffU;
    const uint32_t room = reinterpret_cast<const uint8_t*>(trc)[116];
    const uint32_t padding = room >= length + 4U ? ((room - length) >> 2U) : 0U;
    word = (word & 0xfff80fffU) | ((padding & 0x7fU) << 12U);
    words[0] = word & 0xffcfffffU;
    return 0U;
  }

  void IRAM_ATTR setQueue(TxControl* control, uint32_t index) { control->flags = (control->flags & ~queueMask) | ((index & 0xfU) << queueShift); }

  // Clears a frame's queue to its interface's group queue and sends it on TID 7 of category 0.
  void toGroupQueue(TxControl* control) {
    setQueue(control, (control->flags & flagInterface) != 0U ? 1U : 0U);
    control->info &= 0xff8fffffU;
    control->info = (control->info & 0xfffffff0U) | 7U;
  }

  uint32_t searchTxQueue(uint32_t interface, uint32_t node, uint32_t tid, uint32_t ac);

  // Picks where a frame goes: a queue when its interface may send, the wait queue of its
  // interface otherwise, or held for the DTIM when it is a group frame of the soft AP.
  uint32_t admit(const EsfBuf* buffer) {
    const uint8_t* const frame = buffer->data;
    ppProcessWaitQ();
    const uint32_t type = frame[0] & 0xcU;
    if(fpm_allow_tx() == 0U) { fpm_do_wakeup(); }
    TxControl* const control = controlOf(buffer);
    const uint32_t interface = (control->flags >> 1U) & 1U;
    if((control->psFlags & 1U) != 0U && BcnWithMcastSendCnt < 2U && (control->flags & flagInterface) != 0U) { return admitHold; }
    if(buffer->trc == nullptr) {
      if((control->flags & flagData) == 0U) {
        // pm's own null frames, sent with callback 5 or 6, go even while the interface sleeps.
        if(pm_allow_tx(interface) == 0U && control->callbacks != 0x20U && control->callbacks != 0x40U) {
          pm_post(1);
          return admitWait;
        }
      } else if(pm_allow_tx(interface) == 0U) {
        pm_post(1);
        return admitWait;
      }
      toGroupQueue(control);
      return admitQueue;
    }
    if(type == 0U) {
      if(pm_allow_tx(interface) == 0U) {
        pm_post(1);
        return admitWait;
      }
      toGroupQueue(control);
      return admitQueue;
    }
    if(pm_allow_tx(interface) == 0U && (control->flags & flagPbuf) != 0U) {
      pm_post(1);
      return admitWait;
    }
    ets_intr_lock();
    const uint32_t index = searchTxQueue((control->flags >> 1U) & 1U, buffer->trc->index, control->info & 0xfU, (control->info >> 20U) & 7U);
    ets_intr_unlock();
    if(index == noQueue) { return admitWait; }
    if(pm_allow_tx((control->flags >> 1U) & 1U) == 0U) {
      pm_post(1);
      return admitWait;
    }
    setQueue(control, index);
    return admitQueue;
  }

  // Moves the frames of an interface's wait queue to transmit queues; 1 when it held any.
  uint32_t IRAM_ATTR mapWaitTxq(uint32_t interface) {
    ets_intr_lock();
    const uint32_t used = txq->used;
    ets_intr_unlock();
    if(((used | 3U) ^ 0xffU) == 0U) { return 0U; }
    EsfList& list = txq->waiting[interface];
    EsfBuf* buffer = list.head;
    if(buffer == nullptr) { return 0U; }
    list.head = nullptr;
    list.tail = &list.head;
    while(buffer != nullptr) {
      EsfBuf* const next = buffer->next;
      buffer->next = nullptr;
      TxControl* const control = controlOf(buffer);
      uint32_t index = 0U;
      if(buffer->trc == nullptr) {
        index = (control->flags >> 1U) & 1U;
      } else {
        ets_intr_lock();
        index = searchTxQueue((control->flags >> 1U) & 1U, buffer->trc->index, control->info & 0xfU, (control->info >> 20U) & 7U);
        ets_intr_unlock();
      }
      if(index == noQueue) {
        append(list, buffer);
      } else {
        setQueue(control, index);
        ets_intr_lock();
        append(txq->queues[(control->flags & queueMask) >> queueShift], buffer);
        ets_intr_unlock();
        pp_post((control->info >> 20U) & 7U);
      }
      buffer = next;
    }
    return 1U;
  }

  void runTxCallbacks(EsfBuf* buffer) {
    for(uint32_t pending = controlOf(buffer)->callbacks; pending != 0U; pending &= pending - 1U) {
      const uint32_t id = static_cast<uint32_t>(lowestBit(pending));
      if(((txq->callbackMask >> id) & 1U) != 0U) { txq->callbacks[id](buffer); }
    }
  }

  // Counts the tries of frames under power control; past a limit the transmit power is adjusted,
  // which may rewrite the frame's control block, so it is read again.
  const TxControl* countTxPower(const EsfBuf* buffer) {
    const TxControl* control = controlOf(buffer);
    if((control->flags & flagNoPowerControl) != 0U) { return control; }
    const uint8_t frames = static_cast<uint8_t>(txPowerFrames + ((control->info & 0xffU) >> 4U));
    const uint32_t limit = g_ic[0x180 + 94] == 2U ? 1U : 5U;
    if(frames < limit) {
      txPowerFrames = frames;
      return control;
    }
    txPowerFrames = 0U;
    tx_pwctrl_background(1, 0);
    return controlOf(buffer);
  }

  // The recycle type a done frame goes back as, its pbuf freed first; a frame without a recycle
  // flag goes back as the type of the frame before it. False for a frame its owner keeps.
  bool releaseFrame(EsfBuf* buffer, uint32_t& flags, uint32_t& recycleType) {
    if((flags & flagPbuf) != 0U) {
      uint8_t* const pbuf = static_cast<uint8_t*>(buffer->pbuf);
      if(pbuf[12] == 0U) { *reinterpret_cast<uint32_t*>(pbuf + 16) = 0U; }
      pbuf_free(pbuf);
      recycleType = 1U;
      flags = controlOf(buffer)->flags;
    } else if((flags & flagRecycle4) != 0U) {
      recycleType = 4U;
    } else if((flags & flagRecycle6) != 0U) {
      recycleType = 6U;
    } else if((flags & flagRecycle5) != 0U) {
      recycleType = 5U;
    } else if((flags & flagKept) != 0U) {
      return false;
    }
    return true;
  }

  // Hands the frames lmac is done with to their callbacks and back to their owners.
  void txDone() {
    bool active = false;
    uint32_t recycleType = 0U;
    while(EsfBuf* const buffer = popLocked(txq->done)) {
      runTxCallbacks(buffer);
      const TxControl* const control = countTxPower(buffer);
      uint32_t flags = control->flags;
      if((flags & flagData) != 0U && (flags & flagInterface) == 0U && control->status == 1U) { active = true; }
      if(!releaseFrame(buffer, flags, recycleType)) { continue; }
      if((flags & flagBeacon) != 0U) {
        buffer->length = static_cast<uint16_t>(buffer->length - 4U);
        addDescriptorLength(buffer->last, 0x1000U - 4U);
        if(PendFreeBcnEb == 0U) { continue; }
        PendFreeBcnEb = 0U;
      }
      esf_buf_recycle(buffer, recycleType);
    }
    if(active) { pm_incr_active_cnt(); }
    pp_disable_idle_timer();
    if(ppCheckTxIdle(1) == 0 && pm_is_waked() != 0 && pm_scan_unlocked() != 0U) {
      idleTimerArmed = 1U;
      ets_timer_arm_new(&idleTimer, sleep_start_wait_time, 0, 1);
    }
    if((*reinterpret_cast<const uint32_t*>(g_ic + 28) & 0x4000U) != 0U) { scan_connect_state(*reinterpret_cast<void**>(g_ic + 4)); }
  }

  // The 802.11 header's length: 30 with four addresses, 2 more for QoS data.
  uint32_t IRAM_ATTR hdrsize(const uint8_t* frame) {
    uint32_t size = (frame[1] & 3U) == 3U ? 30U : 24U;
    if((frame[0] & 0x8cU) == 0x88U) { size += 2U; }
    return size;
  }

  // Whether an SSID element names the station's SSID, in a frame from its BSSID when one is set.
  bool ssidMatches(const uint8_t* frame, const uint8_t* element) {
    if(g_ic[0x238 + 125] != 0U && ets_memcmp(g_ic + 0x238 + 126, frame + 16, 6U) != 0) { return false; }
    const uint32_t length = element[1];
    if(length != *reinterpret_cast<const uint32_t*>(g_ic + 0x218)) { return false; }
    return ets_memcmp(g_ic + 0x21c, element + 2, length) == 0;
  }

  // Matches a beacon or probe response's elements: kind 1 the current channel and not an
  // Espressif vendor element, kind 2 the station's SSID and BSSID. 1 on a match, 0 on a
  // mismatch, 2 when the body is too short.
  uint32_t matchElements(const uint8_t* frame, const uint8_t* body, const uint8_t* end, uint32_t kind) {
    if(end - body < 12) { return 2U; }
    const uint8_t* element = body + 12;
    if(end - element < 2) { return 0U; }
    uint32_t match = 0U;
    do {
      const uint32_t length = element[1];
      if(end - element < static_cast<int32_t>(length + 2U)) { return 2U; }
      const uint8_t id = element[0];
      if(id == 0U && kind == 2U) {
        if(!ssidMatches(frame, element)) { return 0U; }
        match = 1U;
      } else if(id == 3U && kind == 1U) {
        if(element[2] != chm_get_current_channel()[6]) { return 0U; }
        match = 1U;
      } else if(id == 221U && kind == 1U) {
        if(length >= 3U) { return ets_memcmp(element + 2, espressifOui, 3U) != 0 ? 1U : 0U; }
        match = 1U;
      }
      element += length + 2U;
    } while(end - element >= 2);
    return match;
  }

  // Applies a new crystal frequency offset and shows it the MAC.
  void applyFreqOffset(const uint8_t* channel, int16_t offset, const char* trace) {
    TestStaFreqCalValInput = offset;
    TestStaFreqCalValOK = 0U;
    sdkPrintf(trace, TestStaFreqCalValInput);
    chip_v6_set_chan_offset(channel[6], TestStaFreqCalValInput);
    TestStaFreqCalValOK = 1U;
    TestStaFreqCalValDev = TestStaFreqCalValInput;
    reg(frequencyCalibration) = (reg(frequencyCalibration) & 0xffffU) | (static_cast<uint32_t>(TestStaFreqCalValInput) << 16U);
  }

  int16_t clampFreqOffset(int32_t offset) {
    const int16_t low = static_cast<int16_t>(offset < -320 ? -320 : offset);
    return static_cast<int16_t>(low < 1 ? low : 0);
  }

  // Whether a beacon (subtype 128) or probe response (80) feeds the scan's offset average rather
  // than the station's calibration: by the scan flags, and with a station interface by its state.
  bool scanCalibrates(uint32_t subtype) {
    bool fromScan = false;
    if(subtype == 80U) {
      fromScan = ap_freq_force_to_scan != 0U;
    } else {
      fromScan = subtype != 128U || freq_change_sta_scan.active != 1U;
    }
    if(fromScan) {
      const uint8_t opmode = g_ic[0x180 + 148];
      if(opmode == 3U || opmode == 1U) {
        const uint8_t state = (*reinterpret_cast<uint8_t* const*>(g_ic + 16))[210];
        fromScan = state != 1U && state != 5U && opmode != 1U;
      }
    }
    return fromScan;
  }

  // Filters the averaged offset; a drift past 40 from the applied one moves it 40 that way, or,
  // when forced, straight to the filtered value.
  void filterFreqOffset(const uint8_t* channel) {
    if(test_freq_val_first == 1U) {
      TestStaFreqCalValFilter = avg_freqoffset_sta_freqcal;
      test_freq_val_first = 0U;
      return;
    }
    const int32_t filtered = TestStaFreqCalValFilter / 4 + (avg_freqoffset_sta_freqcal * 3) / 4;
    const int16_t deviation = TestStaFreqCalValDev;
    TestStaFreqCalValFilter = static_cast<int16_t>(filtered);
    const int32_t drift = TestStaFreqCalValFilter - deviation;
    const bool forced = test_freq_val_force_flag != 0U;
    test_freq_val_force_flag = 0U;
    if(forced) {
      if(drift > 40 || drift < -40) { applyFreqOffset(channel, clampFreqOffset((TestStaFreqCalValFilter / 40) * 40), traceText); }
    } else if(drift > 40) {
      applyFreqOffset(channel, clampFreqOffset(static_cast<int16_t>(TestStaFreqCalValInput + 40)), traceText);
    } else if(drift < -40) {
      applyFreqOffset(channel, clampFreqOffset(static_cast<int16_t>(TestStaFreqCalValInput - 40)), traceText);
    }
  }

  // Calibrates the frequency offset from a beacon (subtype 128) or probe response (80); 1 when the
  // frame was used up.
  uint32_t calibrateFrequency(const EsfBuf* buffer, const uint8_t* rxHeader, const uint8_t* frame, const uint8_t* body, const uint8_t* end, uint32_t subtype) {
    const int16_t offset = buffer->freqOffset;
    const bool fromScan = scanCalibrates(subtype);
    if(fromScan && ((*reinterpret_cast<const uint32_t*>(rxHeader) & rxBit29) != 0U || subtype == 80U)) {
      if(matchElements(frame, body, end, 1U) == 1U && offset != noFreqOffset) {
        PktsNumInOneChk = static_cast<int16_t>(static_cast<uint16_t>(PktsNumInOneChk) + 1U);
        AllFreqOffsetInOneChk += offset;
        AvgFreqOffsetInOneChk = static_cast<int16_t>(AllFreqOffsetInOneChk / static_cast<int32_t>(static_cast<uint16_t>(PktsNumInOneChk)));
      }
      return 1U;
    }
    if(offset == noFreqOffset) { return 0U; }
    if(freq_change_sta_scan.active == 1U) {
      if(matchElements(frame, body, end, 1U) == 1U) { freq_change_check_scan_work(offset); }
      return 0U;
    }
    if(matchElements(frame, body, end, 2U) != 1U) { return 0U; }
    const uint8_t* const channel = chm_get_current_channel();
    pktnum_sta_freqcal++;
    all_freqoffset_sta_freqcal = static_cast<int16_t>(all_freqoffset_sta_freqcal + offset);
    avg_freqoffset_sta_freqcal = static_cast<int16_t>(all_freqoffset_sta_freqcal / pktnum_sta_freqcal);
    if(CanDoFreqCal == 0U) { return 0U; }
    filterFreqOffset(channel);
    pktnum_sta_freqcal = 0;
    all_freqoffset_sta_freqcal = 0;
    avg_freqoffset_sta_freqcal = 0;
    CanDoFreqCal = 0U;
    ets_timer_disarm(&DefFreqCalTimer);
    ets_timer_setfn(&DefFreqCalTimer, DefFreqCalTimerCB, nullptr);
    ets_timer_arm_new(&DefFreqCalTimer, 1000, 0, 1);
    return 0U;
  }

  // The length of a received frame, from the header of its PHY mode.
  uint32_t rxLength(const uint8_t* rxHeader) {
    const uint32_t* const words = reinterpret_cast<const uint32_t*>(rxHeader);
    return ((words[0] >> 14U) & 3U) != 0U ? words[1] >> 8U : (words[0] >> 16U) & 0xfffU;
  }

  // The interface whose filter passed a frame: 0 the station, 1 the soft AP, 2 both or neither.
  uint32_t rxInterface(uint32_t word) {
    if((word & (rxBit28 | rxBit30)) != 0U) { return (word & (rxBit29 | rxBit31)) != 0U ? 2U : 0U; }
    return (word & (rxBit29 | rxBit31)) != 0U ? 1U : 2U;
  }

  // Processes a received frame's header: the noise floor, rate control, the idle timer, power
  // save and frequency calibration; 1 when the frame was used up.
  uint32_t processRxHeader(EsfBuf* buffer, uint8_t* rxHeader) {
    uint8_t* const frame = buffer->first->buffer;
    const uint32_t type = frame[0] & 0xcU;
    const uint32_t subtype = frame[0] & 0xf0U;
    if(noiseFloor >= 1) { noiseFloor = static_cast<int8_t>((read_hw_noisefloor() + 2) >> 2); }  // NOLINT(bugprone-signed-bitwise): the SDK's arithmetic shift, rounding down
    const uint32_t interface = rxInterface(*reinterpret_cast<const uint32_t*>(rxHeader));
    if((g_ic[0x180 + 95] & 1U) != 0U) { PktNumInOneChk++; }
    if(type == 8U) {
      pp_disable_idle_timer();
      if(pm_is_waked() != 0 && pm_scan_unlocked() != 0U) {
        idleTimerArmed = 1U;
        ets_timer_arm_new(&idleTimer, sleep_start_wait_time, 0, 1);
      }
    } else if(type == 0U) {
      const uint32_t headerSize = hdrsize(frame);
      const uint8_t* const body = frame + 24;
      const uint8_t* const end = frame + ((rxLength(rxHeader) - headerSize - 4U) & 0xffffU) + 24;
      if(subtype == 128U) {
        if((g_ic[0x180 + 95] & 1U) != 0U && calibrateFrequency(buffer, rxHeader, frame, body, end, 128U) == 1U) {
          ppRecycleRxPkt(buffer);
          return 1U;
        }
        if(pm_sleep_for(frame + 10) != 0U) { pm_onBcnRx(buffer, body, end); }
      } else if(subtype == 80U && (g_ic[0x180 + 95] & 1U) != 0U && calibrateFrequency(buffer, rxHeader, frame, body, end, 80U) == 1U) {
        ppRecycleRxPkt(buffer);
        return 1U;
      }
    }
    if(interface >= 2U) { return 0U; }
    buffer->trc = rc_get_trc(interface, frame + 10);
    rcUpdateRxDone(buffer->trc, rxHeader);
    rxHeader[0] = static_cast<uint8_t>(rxHeader[0] + 3U);
    if(ic_is_pure_sta(interface) != 0U && type == 0U && (subtype == 16U || subtype == 48U) && pm_assoc_parse(frame + 24) != 0) { pm_set_addr(interface, frame + 10); }
    return 0U;
  }

  // Hands received frames to net80211.
  void rxDrain() {
    while(EsfBuf* const buffer = popLocked(txq->received)) {
      uint8_t* const rxHeader = buffer->data;
      buffer->first->buffer = rxHeader + 12;
      if(processRxHeader(buffer, rxHeader) != 0U) { continue; }
      const uint32_t word = *reinterpret_cast<const uint32_t*>(rxHeader);
      const int8_t rssi = static_cast<int8_t>(rxHeader[0]);
      if(((word & (rxBit28 | rxBit30)) != 0U && (word & rxBit31) == 0U) || g_ic[0x180 + 94] == 1U) {
        if(rxHeader[8] == 0U || rxHeader[8] == 245U) {
          sta_input(*reinterpret_cast<void**>(g_ic + 16), buffer, rssi, 0);
        } else {
          ppRecycleRxPkt(buffer);
        }
      } else if((word & (rxBit29 | rxBit31)) == 0U || TmpSTAAPCloseAP == 1U) {
        ppRecycleRxPkt(buffer);
      } else {
        hostap_input(*reinterpret_cast<void**>(g_ic + 20), buffer, rssi, 0);
      }
    }
  }

  void noiseTimerFired(void* /*argument*/) { pp_noise_test(); }

  void task(ETSEvent* event) {
    if(wdtPending == 1U) {
      ets_intr_lock();
      feedWatchdogs();
      ets_intr_unlock();
    }
    const uint32_t signal = event->sig;
    if(signal >= signals) { return; }
    switch(signal) {
      case 0U:
      case 1U:
      case 2U:
      case 3U:
        posted[signal]--;
        ppProcessTxQ(static_cast<uint8_t>(signal));
        break;
      case signalTxDone:
        decrementPosted(signal);
        txDone();
        break;
      case signalRx:
        decrementPosted(signal);
        rxDrain();
        break;
      case signalWaiting:
        posted[signal]--;
        ppProcessWaitQ();
        break;
      case signalRxHeader:
        ppPeocessRxPktHdr(reinterpret_cast<uint8_t*>(event->par));
        break;
      case signalGpioWakeup:
        decrementPosted(signal);
        pm_enable_gpio_wakeup();
        break;
      case signalNone:
        decrementPosted(signal);
        break;
      case signalWdt:
        ets_intr_lock();
        posted[signal]--;
        if(wdtPending == 1U) { feedWatchdogs(); }
        ets_intr_unlock();
        break;
      case signalCallback: {
        decrementPosted(signal);
        void* const* const hooks = *reinterpret_cast<void* const* const*>(g_ic + 0x1e8);
        if(hooks != nullptr && hooks[1] != nullptr) { reinterpret_cast<void (*)()>(hooks[1])(); }
        break;
      }
      case signalTxTimeout:
        decrementPosted(signal);
        lmacProcessTxTimeout();
        break;
      default:
        break;
    }
  }

  // The next frame of a queue for lmac: the frame to retry, or the first that is not aged.
  EsfBuf* IRAM_ATTR getTxframe(uint32_t index) {
    void* const ac = GetAccess(acOfTid(txq->queues[index].tid));
    TxQueue& txQueue = txq->queues[index];
    if(txQueue.held != 0U) { return nullptr; }
    if(txQueue.retry != nullptr) { return txQueue.retry; }
    while(EsfBuf* const buffer = txQueue.head) {
      txQueue.head = buffer->next;
      if(txQueue.head == nullptr) { txQueue.tail = &txQueue.head; }
      buffer->next = nullptr;
      if(lmacMSDUAged(buffer) == 0U) { return buffer; }
      lmacDiscardAgedMSDU(ac, buffer, 0U);
    }
    return nullptr;
  }

  // Moves an access category on from the queue lmac took its last frame from, dropping that
  // queue when it ran empty.
  void IRAM_ATTR selectNextQueue(uint32_t ac) {
    const uint32_t current = txq->current[ac];
    if(((txq->acQueues[ac] >> current) & 1U) == 0U) { return; }
    TxQueue& txQueue = txq->queues[current];
    if(txQueue.selected == 0U) { return; }
    txQueue.selected = 0U;
    if(txQueue.head == nullptr && txQueue.retry == nullptr) {
      const uint32_t clear = ~(1U << current);
      txq->acQueues[ac] &= clear;
      txq->used &= clear;
      pp_post(signalWaiting);
    }
    const uint32_t queues = txq->acQueues[ac];
    if(queues == 0U) { return; }
    const uint32_t below = queues & ((1U << current) - 1U);
    int32_t next = lowestBit((queues ^ below) & ~(1U << current));
    if(next < 0) { next = lowestBit(below); }
    if(next >= 0) { txq->current[ac] = static_cast<uint8_t>(next); }
  }

  // The next frame of an access category, from its group queues first, then round robin from
  // the queue after the one served last.
  EsfBuf* IRAM_ATTR searchTxframe(uint32_t ac) {
    selectNextQueue(ac);
    const uint32_t current = txq->current[ac];
    uint32_t queues = txq->acQueues[ac];
    if(ac == 0U && (((queues >> current) & 1U) == 0U || txq->queues[current].selected != 1U)) {
      for(uint32_t i = 0U; i < 2U; i++) {
        EsfBuf* const buffer = getTxframe(i);
        if(buffer != nullptr) { return buffer; }
      }
      queues = txq->acQueues[ac];
    }
    uint32_t below = queues & ((1U << current) - 1U);
    uint32_t above = queues ^ below;
    for(int32_t index = lowestBit(above); index >= 0; index = lowestBit(above)) {
      EsfBuf* const buffer = getTxframe(static_cast<uint32_t>(index));
      if(buffer != nullptr) {
        txq->current[ac] = static_cast<uint8_t>(index);
        txq->queues[index].selected = 1U;
        return buffer;
      }
      above &= ~(1U << static_cast<uint32_t>(index));
    }
    for(int32_t index = lowestBit(below); index >= 0; index = lowestBit(below)) {
      EsfBuf* const buffer = getTxframe(static_cast<uint32_t>(index));
      if(buffer != nullptr) {
        txq->current[ac] = static_cast<uint8_t>(index);
        txq->queues[index].selected = 1U;
        return buffer;
      }
      below &= ~(1U << static_cast<uint32_t>(index));
    }
    return nullptr;
  }

  uint32_t IRAM_ATTR claimQueue(uint32_t index, uint32_t interface, uint32_t node, uint32_t tid, uint32_t ac) {
    TxQueue& txQueue = txq->queues[index];
    txQueue.tid = static_cast<uint8_t>(tid);
    txQueue.node = static_cast<uint8_t>(node);
    txQueue.selected = 0U;
    txQueue.interface = static_cast<uint8_t>(interface);
    txq->acQueues[ac] |= 1U << index;
    txq->used |= 1U << index;
    return index;
  }

  // The queue of a peer's TID: the one that holds it already, or a free one claimed for it
  // between the access category's current queue and those in use; noQueue when none is free.
  uint32_t IRAM_ATTR searchTxQueue(uint32_t interface, uint32_t node, uint32_t tid, uint32_t ac) {
    const uint32_t used = txq->used;
    const uint32_t current = txq->current[ac];
    if(txq->acQueues[ac] == 0U && ((used >> current) & 1U) == 0U) { return claimQueue(current, interface, node, tid, ac); }
    for(uint32_t queues = txq->acQueues[ac]; queues != 0U; queues &= queues - 1U) {
      const uint32_t index = static_cast<uint32_t>(lowestBit(queues));
      const TxQueue& txQueue = txq->queues[index];
      if(txQueue.tid == tid && txQueue.node == node && txQueue.interface == interface) { return index; }
    }
    const uint32_t taken = used | 3U;
    const uint32_t freeBelow = ((1U << current) - 1U) & (taken ^ 0xffU);
    uint32_t candidate = 31U - nsau(freeBelow);
    if(nsau(freeBelow) >= 32U) {
      const uint32_t free = taken ^ freeBelow ^ 0xffU;
      if(nsau(free) >= 32U) { return noQueue; }
      candidate = 31U - nsau(free);
    }
    const uint32_t mask = (1U << candidate) - 1U;
    const uint32_t usedBelow = nsau(mask & used);
    if(usedBelow < 32U) {
      const int32_t sum = static_cast<int32_t>(candidate - usedBelow) + 32;
      return claimQueue(static_cast<uint32_t>(sum / 2) & 0xffU, interface, node, tid, ac);
    }
    const int32_t sum = static_cast<int32_t>(candidate - nsau(used & ~mask)) + 37;
    int32_t index = sum / 2;
    if(index >= 8) { index -= 6; }
    return claimQueue(static_cast<uint32_t>(index) & 0xffU, interface, node, tid, ac);
  }

}  // namespace

extern "C" {

void PPWdtReset() {
  reg(wdtFeed) = 0x73U;
  softWdtCount = 0U;
  wDev_MacTim1Arm(soft_wdt_interval);
}

void pp_soft_wdt_init() {
  wDev_MacTim1SetFunc(pp_soft_wdt_feed_local);
  wDev_MacTim1Arm(soft_wdt_interval);
}

void pp_soft_wdt_feed() {
  softWdtCount = 0U;
  reg(wdtFeed) = 0x73U;
}

void pp_soft_wdt_stop() {
  reg(wdtFeed) = 0x73U;
  softWdtCount = 0U;
  wDev_MacTim1Arm(0x042c1d80U);
}

void pp_soft_wdt_restart() {
  wDev_MacTim1SetFunc(pp_soft_wdt_feed_local);
  wDev_MacTim1Arm(soft_wdt_interval);
  softWdtCount = 0U;
  reg(wdtFeed) = 0x73U;
}

void system_soft_wdt_feed() __attribute__((alias("pp_soft_wdt_feed")));
void system_soft_wdt_stop() __attribute__((alias("pp_soft_wdt_stop")));
void system_soft_wdt_restart() __attribute__((alias("pp_soft_wdt_restart")));

// The software watchdog's timer: a second period without a feed records the exception state as
// reset reason 3 and restarts; the first records reason 1 and asks the task to feed.
void IRAM_ATTR pp_soft_wdt_feed_local() {
  uint32_t record[7];
  asm volatile("rsr.exccause %0" : "=a"(record[1]));
  asm volatile("rsr.epc1 %0" : "=a"(record[2]));
  asm volatile("rsr.epc2 %0" : "=a"(record[3]));
  asm volatile("rsr.epc3 %0" : "=a"(record[4]));
  asm volatile("rsr.excvaddr %0" : "=a"(record[5]));
  asm volatile("rsr.depc %0" : "=a"(record[6]));
  if(softWdtCount == 1U) {
    reg(rtcResetReason) = 3U;
    record[0] = 3U;
    system_rtc_mem_write(0U, record, sizeof(record));
    ets_intr_lock();
    Wait_SPI_Idle(flashchip);
    Cache_Read_Enable_New();
    system_restart_local();
    return;
  }
  reg(rtcResetReason) = 1U;
  record[0] = 1U;
  system_rtc_mem_write(0U, record, sizeof(record));
  wDev_MacTim1Arm(soft_wdt_interval);
  softWdtCount = 1U;
  pp_post(signalWdt);
}

uint8_t RxNodeNum() {
  if(wDevCtrl[5] != 0U) { return 6U; }
  return static_cast<uint8_t>(*reinterpret_cast<const uint16_t*>(wDevCtrl) + *reinterpret_cast<const uint16_t*>(wDevCtrl + 2));
}

uint8_t TxNodeNum() {
  if(wDevCtrl[5] != 0U) { return 5U; }
  uint8_t count = 0U;
  for(const DmaDescriptor* descriptor = *reinterpret_cast<DmaDescriptor* const*>(wDevCtrl + 40); descriptor != nullptr; descriptor = descriptor->next) { count++; }
  return count;
}

void pp_disable_noise_timer() { ets_timer_disarm(&noiseTimer); }

// The noise timer: checks the noise floor, reports receive or transmit descriptors running out
// once a second, samples the noise floor and runs the periodic calibration, deferring both
// while the RF is closed.
void pp_enable_noise_timer() {
  ets_timer_disarm(&noiseTimer);
  if(pm_rf_is_closed() != 0U || fpm_rf_is_closed() != 0U) {
    pend_flag_noise_check = 1U;
  } else {
    noise_check_loop(1, 1);
  }
  const uint8_t rxNodes = static_cast<uint8_t>(*reinterpret_cast<const uint16_t*>(wDevCtrl + 2) + *reinterpret_cast<const uint16_t*>(wDevCtrl));
  const uint8_t txNodes = TxNodeNum();
  if(rxNodes < 2U || txNodes < 2U) {
    const uint8_t skips = static_cast<uint8_t>(noiseSkips + 1U);
    if(skips < 1000 / NoiseTimerInterval) {
      noiseSkips = skips;
    } else {
      noiseSkips = 0U;
      if(rxNodes < 2U) { sdkPrintf(rxBlockText, rxNodes); }
      if(txNodes < 2U) { sdkPrintf(txBlockText, txNodes); }
    }
  } else {
    noiseSkips = 0U;
  }
  noiseFloor = static_cast<int8_t>((read_hw_noisefloor() + 2) >> 2);  // NOLINT(bugprone-signed-bitwise): the SDK's arithmetic shift, rounding down
  const uint32_t ticks = noiseTicks + 1U;
  if(ticks < calibrationPeriod / NoiseTimerInterval) {
    noiseTicks = ticks;
  } else {
    noiseTicks = 0U;
    if(pm_rf_is_closed() != 0U || fpm_rf_is_closed() != 0U) {
      pend_flag_periodic_cal = 1U;
    } else {
      periodic_cal_top(0);
    }
  }
  ets_timer_arm_new(&noiseTimer, NoiseTimerInterval, 0, 1);
}

void pp_noise_test() { pp_enable_noise_timer(); }

void reset_noise_timer(uint16_t interval) {
  noiseTicks = 0U;
  noiseSkips = 0U;
  ets_timer_disarm(&noiseTimer);
  NoiseTimerInterval = interval;
  ets_timer_arm_new(&noiseTimer, interval, 0, 1);
}

void pp_disable_idle_timer() {
  if(idleTimerArmed == 1U) { idleTimerArmed = 0U; }
  ets_timer_disarm(&idleTimer);
}

void pp_enable_idle_timer() {
  idleTimerArmed = 1U;
  ets_timer_arm_new(&idleTimer, sleep_start_wait_time, 0, 1);
}

void pp_try_enable_idle_timer() {
  if(idleTimerArmed == 0U || idle_timer_reopen_flag == 1U) {
    idle_timer_reopen_flag = 0U;
    idleTimerArmed = 1U;
    ets_timer_arm_new(&idleTimer, sleep_start_wait_time, 0, 1);
  }
}

// Hands a frame's header to the promiscuous callback with the length it reports, and frees it.
void ppPeocessRxPktHdr(uint8_t* header) {
  if(promiscuous_cb != nullptr) {
    const uint16_t first = *reinterpret_cast<const uint16_t*>(header);
    const uint32_t info = *reinterpret_cast<const uint32_t*>(header + 4);
    uint16_t length = 12U;
    if((first >> 14U) == 0U || ((info & 0x80U) == 0U && (info & 0x7fU) < 8U && (info & 0x40000000U) == 0U)) {
      length = (header[12] & 0xfU) != 0U ? static_cast<uint16_t>(*reinterpret_cast<const uint16_t*>(header + 48) * 10U + 50U) : 128U;
    }
    header[0] = static_cast<uint8_t>(header[0] - 96U);
    promiscuous_cb(header, length);
  }
  vPortFree(header, sourceFile, 0x188);
}

// Sends or discards the group frames held for the DTIM.
void HdlAllBuffedEb(int discard) {
  if(total_buffed_eb_num == 0U) { return; }
  uint8_t remaining = 0U;
  do {
    EsfBuf* const buffer = buffed_eb_arr[bufferedRead];
    if(discard == 0) {
      const uint32_t overhead = overheadOf(controlOf(buffer));
      buffer->length = static_cast<uint16_t>(buffer->length - overhead);
      addDescriptorLength(buffer->last, 0x1000U - overhead);
      ppSendPkt(buffer);                          // ppTxPkt() has had the frame already
    } else if(discard == 1) {
      ets_intr_lock();
      ppDiscardMPDU(buffed_eb_arr[bufferedRead]);
      ets_intr_unlock();
    }
    remaining = static_cast<uint8_t>(total_buffed_eb_num - 1U);
    const uint8_t next = static_cast<uint8_t>(bufferedRead + 1U);
    bufferedRead = next < bufferedSlots ? next : 0U;
    total_buffed_eb_num = remaining;
  } while(remaining != 0U);
}

// Takes a frame to send. lib/wifiSecurity's ppTxPkt(), which the senders call, stands in front of it.
int ppSendPkt(EsfBuf* buffer) {
  const TxControl* control = controlOf(buffer);
  if(acOfTid(control->info & 0xfU) != ((control->info >> 20U) & 7U)) { halt(630U); }
  markFrame(buffer);
  if(prepareCipher(buffer) == 1U) {
    ets_intr_lock();
    ppDiscardMPDU(buffer);
    ets_intr_unlock();
    return 1;
  }
  ets_intr_lock();
  rcGetSched(buffer->trc, controlOf(buffer));
  ets_intr_unlock();
  ppCalFrameTimes(buffer);
  controlOf(buffer)->queuedAt = reg(tsf);
  const uint32_t admission = admit(buffer);
  control = controlOf(buffer);
  if(admission == admitQueue) {
    ets_intr_lock();
    append(txq->queues[(control->flags & queueMask) >> queueShift], buffer);
    ets_intr_unlock();
    return pp_post((controlOf(buffer)->info >> 20U) & 7U);
  }
  if(admission == admitWait) {
    append(txq->waiting[(control->flags >> 1U) & 1U], buffer);
  } else if(admission == admitHold) {
    total_buffed_eb_num++;
    if(total_buffed_eb_num > bufferedSlots) {
      ets_intr_lock();
      ppDiscardMPDU(buffer);
      ets_intr_unlock();
      total_buffed_eb_num--;
      return 1;
    }
    buffed_eb_arr[bufferedWrite] = buffer;
    const uint8_t next = static_cast<uint8_t>(bufferedWrite + 1U);
    bufferedWrite = next < bufferedSlots ? next : 0U;
  }
  return 0;
}

// Moves the wait queues to transmit queues, round robin from the interface after the last one
// that held frames.
void ppProcessWaitQ() {
  int32_t last = -1;
  uint8_t interface = waitIndex;
  do {
    if(fpm_allow_tx() == 0U) { fpm_do_wakeup(); }
    if(pm_allow_tx(interface) != 0U && mapWaitTxq(interface) != 0U) { last = interface; }
    interface = static_cast<uint8_t>(interface + 1U);
    if(interface == 2U) { interface = 0U; }
  } while(waitIndex != interface);
  if(last != -1) {
    const uint8_t next = static_cast<uint8_t>(last + 1);
    waitIndex = next == 2U ? 0U : next;
  }
}

int ppRegisterTxCallback(void (*callback)(EsfBuf* buffer), int id) {
  const uint32_t bit = 1U << (static_cast<uint32_t>(id) & 0x1fU);
  if((txq->callbackMask & bit) != 0U) { return 1; }
  txq->callbackMask |= bit;
  txq->callbacks[id] = callback;
  return 0;
}

int ppUnregisterTxCallback(int id) {
  const uint32_t bit = 1U << (static_cast<uint32_t>(id) & 0x1fU);
  if((txq->callbackMask & bit) == 0U) { return 1; }
  txq->callbackMask &= ~bit;
  txq->callbacks[id] = nullptr;
  return 0;
}

// Gives a received frame's descriptors back to the MAC and recycles its buffer.
void ppRecycleRxPkt(EsfBuf* buffer) {
  const uint16_t descriptors = buffer->descriptors;
  DmaDescriptor* const first = buffer->first;
  first->buffer = buffer->data;
  if((*buffer->control & 0x10U) == 0U) {
    wDev_AppendRxBlocks(first, buffer->last, descriptors);
  } else {
    DmaDescriptor* const last = lldesc_num2link(first, static_cast<uint16_t>(descriptors - 1U));
    last->next = nullptr;
    wDev_AppendRxBlocks(buffer->first, last, static_cast<uint16_t>(buffer->descriptors - 1U));
  }
  esf_buf_recycle(buffer, 8U);
}

// 0 when lmac and all queues are idle; queues that ran empty are dropped on the way.
int ppCheckTxIdle(int interface) {
  if(interface != 0) { ets_intr_lock(); }
  bool busy = false;
  for(uint32_t i = 0U; i < 4U; i++) {
    if(lmacIsIdle(i) == 0U) {
      busy = true;
      break;
    }
  }
  while(!busy) {
    const int32_t index = lowestBit(txq->used);
    if(index < 0) { break; }
    const TxQueue& txQueue = txq->queues[index];
    if(txQueue.head != nullptr || txQueue.retry != nullptr) {
      busy = true;
      break;
    }
    const uint32_t clear = ~(1U << static_cast<uint32_t>(index));
    txq->acQueues[acOfTid(txQueue.tid)] &= clear;
    txq->used &= clear;
    pp_post(signalWaiting);
  }
  if(!busy) { busy = txq->queues[0].head != nullptr || txq->queues[1].head != nullptr || txq->waiting[0].head != nullptr || txq->waiting[1].head != nullptr; }
  if(interface != 0) { ets_intr_unlock(); }
  return busy ? 1 : 0;
}

void pp_tx_idle_timeout(void* /*argument*/) {
  if((gScanStruct[70] & 1U) == 0U) { pm_post(0); }
}

uint8_t freq_change_sta_scan_force_enable() { return freq_change_sta_scan.forced; }

void freq_changle_sta_scan_do_cb(int status) {
  if(status == 0 && freq_change_sta_scan.count == 0 && freq_change_sta_scan_force_enable() == 1U) { return; }
  void* const argument = freq_change_sta_scan.argument;
  if(argument == g_ic + 0x17c) {
    scan_hidden_ssid(0U);
    freq_change_sta_scan.callback(*static_cast<void**>(freq_change_sta_scan.argument), status);
  } else {
    freq_change_sta_scan.callback(argument, status);
  }
}

void freq_change_check_scan_start(void (*callback)(void* argument, int status), void* argument) {
  freq_change_sta_scan.count = 0;
  freq_change_sta_scan.average = 0;
  freq_change_sta_scan.sum = 0;
  freq_change_sta_scan.callback = callback;
  freq_change_sta_scan.argument = argument;
  freq_change_sta_scan.active = 1U;
}

// After a scan: applies the frequency offset its probe responses gave, or scans again at offsets
// 0 and -200 while the station has not found its AP.
void freq_change_check_scan_done(int status, uint32_t type) {
  const uint8_t* const channel = chm_get_current_channel();
  freq_change_sta_scan.active = 0U;
  bool retry = false;
  if(status == 0) {
    const uint8_t state = (*reinterpret_cast<uint8_t* const*>(g_ic + 16))[210];
    const uint8_t opmode = g_ic[0x180 + 148];
    if(state != 5U && ((opmode == 3U && g_ic[0x180 + 128] == 0U) || opmode == 1U)) { retry = true; }
  }
  if(!retry) {
    TestStaFreqCalValOK = 0U;
    freq_change_sta_scan.retries = 0;
    freq_change_sta_scan.forced = 0U;
    chip_v6_set_chan_offset(channel[6], TestStaFreqCalValInput);
    TestStaFreqCalValOK = 1U;
    TestStaFreqCalValDev = TestStaFreqCalValInput;
    return;
  }
  if(freq_change_sta_scan.count != 0) {
    const int16_t average = freq_change_sta_scan.average;
    freq_change_sta_scan.forced = 0U;
    freq_change_sta_scan.retries = 0;
    test_freq_val_force_flag = 0U;
    TestStaFreqCalValFilter = average;
    applyFreqOffset(channel, clampFreqOffset(average), scanTraceText);
    return;
  }
  freq_change_sta_scan.retries++;
  if(freq_change_sta_scan.retries == 1 || freq_change_sta_scan.retries == 2) {
    const int16_t offset = freq_change_sta_scan.retries == 1 ? 0 : -200;
    TestStaFreqCalValOK = 0U;
    test_freq_val_force_flag = static_cast<uint8_t>(freq_change_sta_scan.retries);
    chip_v6_set_chan_offset(channel[6], offset);
    TestStaFreqCalValOK = 1U;
    freq_change_sta_scan.forced = 1U;
    TestStaFreqCalValDev = offset;
    scan_start(type, 3U, freq_change_sta_scan.callback, freq_change_sta_scan.argument);
    return;
  }
  TestStaFreqCalValOK = 0U;
  freq_change_sta_scan.retries = 0;
  freq_change_sta_scan.forced = 0U;
  chip_v6_set_chan_offset(channel[6], TestStaFreqCalValInput);
  TestStaFreqCalValOK = 1U;
  TestStaFreqCalValDev = TestStaFreqCalValInput;
}

void freq_change_check_scan_work(int16_t offset) {
  if(freq_change_sta_scan.active != 1U) { return; }
  freq_change_sta_scan.sum += offset;
  freq_change_sta_scan.count++;
  freq_change_sta_scan.average = static_cast<int16_t>(freq_change_sta_scan.sum / freq_change_sta_scan.count);
}

void DefFreqCalTimerCB(void* /*argument*/) { CanDoFreqCal = 1U; }

EsfBuf* IRAM_ATTR ppGetTxQFirstAvail_Locked(uint32_t tid) {
  EsfBuf* buffer = nullptr;
  if(tid < queueCount && txq->queues[tid].group == 0U) {
    ets_intr_lock();
    buffer = txq->queues[tid].head;
    ets_intr_unlock();
  }
  if(buffer != nullptr && (controlOf(buffer)->flags & flagCiphered) != 0U) { return nullptr; }
  return buffer;
}

void pp_attach() {
  for(TxQueue& queue : txq->queues) {
    queue.head = nullptr;
    queue.group = 0U;
    queue.tail = &queue.head;
  }
  for(uint32_t i = 0U; i < 2U; i++) {
    txq->queues[i].group = 1U;
    txq->queues[i].tid = 7U;
  }
  txq->used = 0U;
  for(uint32_t i = 0U; i < 4U; i++) {
    txq->acQueues[i] = 0U;
    txq->current[i] = static_cast<uint8_t>((i * 6U) / 4U + 2U);
  }
  for(EsfList& waiting : txq->waiting) {
    waiting.head = nullptr;
    waiting.tail = &waiting.head;
  }
  txq->received.head = nullptr;
  txq->done.head = nullptr;
  txq->done.tail = &txq->done.head;
  txq->received.tail = &txq->received.head;
  reg(wdevControl) = 0xa02U;
  esf_buf_setup();
  ets_task(task, ppTaskPriority, queue, 34);
  ets_timer_setfn(&idleTimer, pp_tx_idle_timeout, nullptr);
  const uint8_t periods = chip6_phy_init_ctrl[106];
  calibrationPeriod = periods != 0U ? periods * 10000U : 600000U;
  ets_timer_setfn(&noiseTimer, noiseTimerFired, nullptr);
  pp_enable_noise_timer();
}

// Sends the next frame of an access category: -1 while lmac is busy with it, -2 when there is
// none.
int IRAM_ATTR ppProcessTxQ(uint8_t index) {
  ets_intr_lock();
  if(lmacIsIdle(index) == 0U) {
    ets_intr_unlock();
    return -1;
  }
  EsfBuf* const buffer = searchTxframe(index);
  if(buffer == nullptr) {
    ets_intr_unlock();
    return -2;
  }
  if((controlOf(buffer)->flags & flagBeacon) != 0U) {
    txq->beaconsSent++;
    txq->beaconsQueued--;
  }
  ets_intr_unlock();
  lmacTxFrame(buffer, index);
  return 0;
}

EsfBuf* IRAM_ATTR ppFetchTxQFirstAvail(uint32_t tid) {
  if(tid >= queueCount || txq->queues[tid].group != 0U) { return nullptr; }
  TxQueue& txQueue = txq->queues[tid];
  EsfBuf* const buffer = txQueue.head;
  if(buffer == nullptr || (controlOf(buffer)->flags & flagCiphered) != 0U) { return nullptr; }
  txQueue.head = buffer->next;
  if(txQueue.head == nullptr) { txQueue.tail = &txQueue.head; }
  buffer->next = nullptr;
  return buffer;
}

EsfBuf* IRAM_ATTR ppDequeueTxQ(uint32_t tid) {
  if(tid >= queueCount) { return nullptr; }
  TxQueue& txQueue = txq->queues[tid];
  EsfBuf* const buffer = txQueue.head;
  if(buffer == nullptr) { return nullptr; }
  txQueue.head = buffer->next;
  if(txQueue.head == nullptr) { txQueue.tail = &txQueue.head; }
  buffer->next = nullptr;
  return buffer;
}

void IRAM_ATTR ppRollBackTxQ(EsfBuf* buffer) {
  const uint32_t index = (controlOf(buffer)->flags & queueMask) >> queueShift;
  if(index >= queueCount) { return; }
  TxQueue& txQueue = txq->queues[index];
  buffer->next = txQueue.head;
  if(buffer->next == nullptr) { txQueue.tail = &buffer->next; }
  txQueue.head = buffer;
}

void IRAM_ATTR ppRecordBarRRC(uint32_t tid, uint32_t tries) { txq->queues[tid].barTries = static_cast<uint8_t>(tries); }

void IRAM_ATTR ppTxqUpdateBitmap(uint32_t tid, uint32_t sequence, uint32_t low, uint32_t high, uint32_t tries) {
  TxQueue& txQueue = txq->queues[tid];
  txQueue.sequence = static_cast<int16_t>(sequence);
  txQueue.bitmapHigh = high;
  txQueue.bitmapLow = low;
  txQueue.barTries = static_cast<uint8_t>(txQueue.barTries + tries);
}

void IRAM_ATTR ppEnqueueTxDone(EsfBuf* buffer) {
  if(buffer == nullptr) { halt(2707U); }
  append(txq->done, buffer);
}

void IRAM_ATTR ppEnqueueRxq(EsfBuf* buffer) { append(txq->received, buffer); }

void IRAM_ATTR ppDiscardMPDU(EsfBuf* buffer) {
  TxControl* const control = controlOf(buffer);
  control->callbacks = 0U;
  control->status = 4U;
  ppEnqueueTxDone(buffer);
  pp_post(signalTxDone);
}

// Posts a signal to pp's task once until the task takes it; a watchdog signal that cannot be
// posted feeds the watchdogs here.
int IRAM_ATTR pp_post(uint32_t signal) {
  ets_intr_lock();
  if(posted[signal] != 0U) {
    ets_intr_unlock();
    return 0;
  }
  posted[signal] = 1U;
  ets_intr_unlock();
  if(signal == signalWdt) { wdtPending = 1U; }
  const int result = ets_post(ppTaskPriority, static_cast<ETSSignal>(signal), 0) ? 1 : 0;
  if(result != 0 && signal == signalWdt) {
    ets_intr_lock();
    softWdtCount = 0U;
    posted[signal]--;
    reg(wdtFeed) = 0x73U;
    ets_intr_unlock();
  }
  return result;
}

int IRAM_ATTR pp_post2(uint32_t priority, uint32_t signal, uint32_t parameter) {
  if(tcb[11] >= 32U) { return 1; }
  return ets_post(static_cast<uint8_t>(priority), static_cast<ETSSignal>(signal), parameter) ? 1 : 0;
}

// The airtime of a queue's frames on top of nav, up to limit.
uint32_t IRAM_ATTR ppCalTxop(uint32_t tid, uint32_t nav, uint32_t limit) {
  uint32_t total = nav;
  if(txq->queues[tid].group != 0U) { return total; }
  ets_intr_lock();
  for(const EsfBuf* buffer = txq->queues[tid].head; buffer != nullptr; buffer = buffer->next) {
    const TxControl* const control = controlOf(buffer);
    if((control->flags & flagCiphered) != 0U) { break; }
    total = (control->airtime + total) & 0xffffU;
    if(total >= limit) {
      ets_intr_unlock();
      return limit;
    }
  }
  ets_intr_unlock();
  return total;
}

// A frame's ACK time into info's NAV and the airtime of its exchange.
// cppcheck-suppress constParameterPointer ; the SDK's prototype
void IRAM_ATTR ppCalFrameTimes(EsfBuf* buffer) {
  TxControl* const control = controlOf(buffer);
  uint32_t ack = 0U;
  if((control->flags & flagBlockAck) != 0U) {
    ack = RC_GetBlockAckTime(control->rate);
  } else if((control->flags & (flagNoAck | flagGroup)) == 0U) {
    ack = RC_GetAckTime(control->rate);
  }
  control->info = (control->info & 0x007fffffU) | (ack << 23U);
  control->airtime = RC_GetCtsTime(control->rate, (static_cast<uint32_t>(buffer->headerLength) + buffer->length) & 0xffffU, control->info >> 23U);
}
}

#endif  // ARDUINO_ARCH_ESP8266
