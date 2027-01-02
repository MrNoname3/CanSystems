#include "world.h"

#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <signal.h>
#include <ucontext.h>

#include "esp8266PpTypes.hpp"
#include "esp8266WpaCrypto.hpp"

extern "C" {
extern char stackDataFirst[], stackDataLast[], stackBssFirst[], stackBssLast[];
void stackTextFirst();
void stackTextLast();
extern uint8_t g_ic[];
extern uint8_t timer2_ms_flag;
extern EsfBuf* our_tx_eb;
void call_user_start_local();
struct Ac;
Ac* GetAccess(uint32_t index);
void ppRecycleRxPkt(void* m);
}

bool worldVerbose = getenv("VERBOSE") != nullptr;

namespace {
  constexpr uint32_t dma = 0x50f1fe00U, mac = 0x50f20a00U, tim = 0x50f20e00U, macClock = 0x50f20c00U, macRandom = 0x50f20e44U;
  constexpr uint32_t frc2Count = 0x60000624U, frc2Alarm = 0x60000630U;

  struct Region {
    uint32_t at, size;
  };
  const Region regions[] = { { 0x50eff000U, 0x1000U }, { 0x50f00000U, 0x1000U }, { 0x50f1f000U, 0x3000U }, { 0x50ffc000U, 0x4000U }, { 0x60000000U, 0x2000U }, { 0x60009000U, 0x1000U } };

  [[noreturn]] void die(const char* why) {
    fprintf(stderr, "WORLD: %s\n", why);
    abort();
  }

  // Past AddressSanitizer: the red zones between the globals are copied along.
  // cppcheck-suppress constParameterPointer ; the assembly writes through it
  __attribute__((no_sanitize("address"))) void rawCopy(void* to, const void* from, size_t n) { asm volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(n) : : "memory"); }

  // --- Heap ---------------------------------------------------------------------------------
  // Blocks one after the other at an address positive as an int32_t, as every pointer of the chip
  // is, between poisoned gaps; a freed one is poisoned and its place not used again until the
  // next restore.
  struct Block {
    uint8_t* p;
    uint32_t size;
    bool gone;
    const void *by, *freedBy;
    const char* file;
    int32_t line;
  };
  constexpr uint32_t arena = 0x70000000U, arenaSize = 32U << 20U;
  constexpr size_t maxBlocks = 60000U;
  Block blocks[maxBlocks];
  size_t blockCount;
  uint32_t top = arena;
  int32_t failNth;
  uint32_t liveBytes;
  uint8_t fillByte = 0xa5U;

  void* take(size_t n, bool zero, const char* file = nullptr, int32_t line = 0, const void* by = nullptr) {
    if(failNth > 0 && --failNth == 0) { return nullptr; }
    if(liveBytes + n > 60000U) { return nullptr; }   // more than the chip has
    if(blockCount == maxBlocks || top + n + 64U > arena + arenaSize) { die("the heap's arena is used up"); }
    uint8_t* const p = reinterpret_cast<uint8_t*>(top + 16U);
    top = (top + 16U + static_cast<uint32_t>(n) + 16U + 7U) & ~7U;
    ASAN_UNPOISON_MEMORY_REGION(p, n);
    memset(p, zero ? 0 : fillByte, n);
    blocks[blockCount++] = { p, static_cast<uint32_t>(n), false, by, nullptr, file, line };
    liveBytes += static_cast<uint32_t>(n);
    return p;
  }

  void give(const void* q, const void* by = nullptr) {
    if(q == nullptr) { return; }
    for(size_t i = blockCount; i-- != 0U;) {
      Block& b = blocks[i];
      if(b.p != q) { continue; }
      if(b.gone) { die("double free"); }
      b.gone = true;
      b.freedBy = by;
      liveBytes -= b.size;
      ASAN_POISON_MEMORY_REGION(b.p, b.size);
      return;
    }
    die("free of a pointer that is no block");
  }

  // Tells which block an address AddressSanitizer reports lies in or behind.
  void explain() {
    const uint32_t at = reinterpret_cast<uint32_t>(__asan_get_report_address());
    if(at < arena || at >= arena + arenaSize) { return; }
    const Block* near = nullptr;
    for(size_t i = 0U; i < blockCount && reinterpret_cast<uint32_t>(blocks[i].p) <= at; i++) { near = &blocks[i]; }
    if(near == nullptr) { return; }
    fprintf(stderr, "BLOCK %u bytes, offset %u%s, allocated %s:%d ", near->size, at - reinterpret_cast<uint32_t>(near->p), near->gone ? ", FREED" : "", near->file != nullptr ? near->file : "?", near->line);
    char text[256];
    __sanitizer_symbolize_pc(const_cast<void*>(near->by), "%f %S", text, sizeof(text));
    fprintf(stderr, "%s", text);
    if(near->gone) {
      __sanitizer_symbolize_pc(const_cast<void*>(near->freedBy), "%f %S", text, sizeof(text));
      fprintf(stderr, ", freed %s", text);
    }
    fprintf(stderr, "\n");
  }

  // The stack below the caller, which its next calls find in the variables they do not set.
  __attribute__((no_sanitize("address"), noinline)) void fillStack() {
    uint8_t below[8192];
    void* to = below;                             // cppcheck-suppress constVariablePointer ; the instruction moves it
    size_t n = sizeof(below);
    asm volatile("rep stosb" : "+D"(to), "+c"(n) : "a"(fillByte) : "memory");
  }

  // --- The frames of two runs --------------------------------------------------------------------
  uint8_t kept[1U << 20U];
  size_t keptLength, comparedLength;
  bool keeping, comparing;

  void compareFrame(const uint8_t* frame, size_t n) {
    if(keeping) {
      if(keptLength + n + 2U > sizeof(kept)) {
        keeping = false;
        return;
      }
      kept[keptLength] = static_cast<uint8_t>(n);
      kept[keptLength + 1U] = static_cast<uint8_t>(n >> 8U);
      memcpy(&kept[keptLength + 2U], frame, n);
      keptLength += n + 2U;
    } else if(comparing && comparedLength < keptLength) {
      const uint8_t* const k = &kept[comparedLength];
      const size_t m = k[0] | (static_cast<size_t>(k[1]) << 8U);
      size_t at = 0U;
      while(at < n && at < m && k[2U + at] == frame[at]) { at++; }
      if(n != m || at != n) {
        fprintf(stderr, "frame %02x%02x of %zu and %zu bytes differs from byte %zu\n", frame[0], frame[1], m, n, at);
        for(size_t i = 0U; i < n; i++) { fprintf(stderr, "%s%02x%s", i % 32U == 0U ? "\n" : "", frame[i], i < m && k[2U + i] == frame[i] ? " " : "*"); }
        die("\na frame depends on memory nobody has written");
      }
      comparedLength += m + 2U;
    }
  }

  // --- Tasks and interrupts --------------------------------------------------------------------
  // All of what follows is part of a snapshot.
  struct Event {
    uint32_t sig, par;
  };
  using Task = void (*)(Event*);
  using Isr = void (*)(void*, void*);
  struct State {
    // As the ROM keeps them: the events lie in the caller's memory, and pending is a bit of its own.
    struct Queue {
      Task fn;
      Event* events;
      uint8_t length, post, fetch, used;
      bool pending;
    } tasks[40];
    struct {
      Isr fn;
      void* argument;
    } isrs[16];
    uint64_t us;
    uint32_t tickRemainder;
    uint32_t firedAt;
    bool fired;
    bool passed;                                  // a delay went past the alarm at passedAt, which is still to fire
    uint32_t passedAt;
    uint32_t random;
    uint32_t txPending;
    uint8_t txCode, txCount;
    // A frame the MAC is sending; its end is still to be reported.
    struct {
      bool on;
      uint8_t queue, code;
    } sending;
    // With a seed, interrupts arrive in the middle of a task too.
    uint32_t preemptSeed;
    bool locked;                                  // between ets_intr_lock() and ets_intr_unlock()
    uint8_t beacon[300];                          // the last one heard, behind the MAC's 12 bytes
    uint32_t beaconLength;
  } s;

  void setClocks() {
    REG(macClock) = static_cast<uint32_t>(s.us);
    REG(tim + 0x248U) = static_cast<uint32_t>(s.us);
    REG(tim + 0x24cU) = static_cast<uint32_t>(s.us >> 32U);
    REG(0x60000700U + 0x1cU) = static_cast<uint32_t>(s.us / 6U);   // the RTC's counter
    REG(macRandom) = fuzzRandom();
  }

  void macInterrupt(uint32_t causes, uint32_t txStatus) {
    REG(mac + 0x220U) = causes;
    REG(mac + 0x284U) = txStatus;
    fillStack();
    s.isrs[0].fn(s.isrs[0].argument, nullptr);
    REG(mac + 0x220U) = 0U;
  }

  void endTransmit() {
    static const uint32_t codes[] = { 0U, 5U, 5U, 5U, 5U };
    s.sending.on = false;
    macInterrupt(1U << 19U, (codes[s.sending.code % 5U] << 28U) | (static_cast<uint32_t>(s.sending.queue) << 12U));
  }

  // Starts one transmit the driver has enabled, the way the MAC reports it.
  bool beginTransmit() {
    uint32_t queue = 0U;
    if((s.txPending & (1U << 10U)) != 0U) {
      queue = 10U;
    } else {
      while(queue < 8U && (s.txPending & (1U << queue)) == 0U) { queue++; }
      if(queue == 8U) { return false; }
    }
    s.txPending &= ~(1U << queue);
    uint32_t code = 0U;
    if(s.txCount != 0U) {
      s.txCount--;
      code = s.txCode;
    }
    if(code % 5U == 2U && queue < 8U) {             // no CTS: the RTS went out, the frame did not
      macInterrupt(1U << 16U, queue << 12U);
      macInterrupt(1U << 19U, (2U << 28U) | (queue << 12U));
      return true;
    }
    if(worldVerbose) { fprintf(stderr, "queue %u sends, result %u\n", queue, code); }
    macInterrupt(1U << 18U, queue << 12U);
    if(our_tx_eb == nullptr) { return true; }
    const EsfBuf* const sent = our_tx_eb;
    if(code == 0U) {                                // what the DMA reads; the MAC appends the FCS, counted in the length, and a MIC
      const size_t read = (sent->first->control >> 12U) & 0xfffU, whole = static_cast<size_t>(sent->headerLength) + sent->length;
      if(worldVerbose && read != whole) { fprintf(stderr, "tx: dma %zu, length %zu\n", read, whole); }
      const bool hardware = (controlOf(sent)->flags & 0x40U) != 0U && (sent->first->buffer[1] & 0x40U) != 0U;
      compareFrame(sent->first->buffer, read - (hardware ? 12U : 4U));
      onAir(sent->first->buffer, read - (hardware ? 12U : 4U), sent);
    }
    s.sending = { true, static_cast<uint8_t>(queue), static_cast<uint8_t>(code) };
    return true;
  }

  // Ends one transmit, started before or now.
  bool finishTransmit() {
    if(!s.sending.on && !beginTransmit()) { return false; }
    if(s.sending.on) { endTransmit(); }
    return true;
  }

  // --- Interrupts in the middle of a task ----------------------------------------------------------
  // The trap flag stops the processor after each instruction. Only those of the stack count, and
  // only behind one of them does the interrupt arrive: the harness and the C library are no part
  // of the chip and would not take it.
  volatile sig_atomic_t trapArmed;
  uint32_t trapAfter, trapsLeft;
  constexpr uint32_t trapFlag = 0x100U;
  constexpr uint32_t mostTraps = 200000U;            // of an input: a task that computes keys would take minutes

  bool receiveNow(const uint8_t* rx, const uint8_t* frame, size_t length, bool sniffed);

  uint32_t preemptRandom() {
    s.preemptSeed = s.preemptSeed * 1103515245U + 12345U;
    return s.preemptSeed >> 8U;
  }

  void onTrap(int, siginfo_t*, void* context) {
    greg_t* const regs = static_cast<ucontext_t*>(context)->uc_mcontext.gregs;
    if(trapArmed == 0 || trapsLeft == 0U) {
      regs[REG_EFL] &= ~static_cast<greg_t>(trapFlag);
      return;
    }
    trapsLeft--;
    const uint32_t at = static_cast<uint32_t>(regs[REG_EIP]);
    if(at < reinterpret_cast<uint32_t>(&stackTextFirst) || at >= reinterpret_cast<uint32_t>(&stackTextLast)) { return; }
    if(trapAfter != 0U) { trapAfter--; }
    if(trapAfter != 0U || s.locked) { return; }
    trapArmed = 0;
    regs[REG_EFL] &= ~static_cast<greg_t>(trapFlag);
    if(worldVerbose) { fprintf(stderr, "interrupt at %08x:%s%s\n", at, s.sending.on ? " sent" : "", s.beaconLength != 0U ? " a beacon" : ""); }
    if(s.sending.on) { endTransmit(); }
    // As sniffed ones: whether the sniffer is on can change between two instructions.
    if(s.beaconLength != 0U && (preemptRandom() & 1U) != 0U) { (void)receiveNow(s.beacon, s.beacon + 12, s.beaconLength, true); }
  }

  void armTrap() {
    if(s.preemptSeed == 0U || trapsLeft == 0U) { return; }
    if(!s.sending.on) { (void)beginTransmit(); }
    trapAfter = 1U + preemptRandom() % (1U << (4U + preemptRandom() % 9U));   // early more often than late
    trapArmed = 1;
    asm volatile("pushfl\n orl $0x100, (%%esp)\n popfl" ::: "cc", "memory");
  }
  void disarmTrap() {
    asm volatile("pushfl\n andl $-257, (%%esp)\n popfl" ::: "cc", "memory");
    trapArmed = 0;
  }

  bool runTask() {
    for(int32_t prio = 39; prio >= 0; prio--) {
      State::Queue& t = s.tasks[prio];
      if(!t.pending) { continue; }
      if(t.used == 0U) { die("a task runs whose queue was set up again with events in it"); }
      Event e = t.events[t.fetch];
      t.fetch++;
      if(t.fetch == t.length) { t.fetch = 0U; }
      t.used--;
      if(t.used == 0U) { t.pending = false; }
      fillStack();
      armTrap();
      t.fn(&e);
      disarmTrap();
      if(s.locked) { die("a task ends with the interrupts off"); }
      return true;
    }
    return false;
  }

  // --- Snapshots ---------------------------------------------------------------------------------
  struct Snapshot {
    uint8_t *data, *bss, *regs[6];
    State state;
    size_t blockCount;
    Block* blocks;
    uint8_t* contents;
    uint32_t top, liveBytes;
  };
  Snapshot* snaps[8];

  uint8_t flash[4U << 20U];
  struct {
    uint32_t deviceId, chipSize, blockSize, sectorSize, pageSize, statusMask;
  } chip = { 0x1640efU, 4U << 20U, 0x10000U, 4096U, 256U, 0xffffU };
  uint32_t gainTable[256];

  // The receive buffers of a frame: what lies behind the frame is poisoned until the driver
  // gives the buffer back.
  constexpr uint32_t rxBufferSize = 1600U;
}   // namespace

void worldSnapshot(int32_t slot) {
  if(snaps[slot] == nullptr) { snaps[slot] = static_cast<Snapshot*>(calloc(1U, sizeof(Snapshot))); }
  Snapshot& n = *snaps[slot];
  const size_t dataSize = static_cast<size_t>(stackDataLast - stackDataFirst), bssSize = static_cast<size_t>(stackBssLast - stackBssFirst);
  if(n.data == nullptr) {
    n.data = static_cast<uint8_t*>(malloc(dataSize));
    n.bss = static_cast<uint8_t*>(malloc(bssSize));
    for(size_t i = 0U; i < 6U; i++) { n.regs[i] = static_cast<uint8_t*>(malloc(regions[i].size)); }
  }
  rawCopy(n.data, stackDataFirst, dataSize);
  rawCopy(n.bss, stackBssFirst, bssSize);
  for(size_t i = 0U; i < 6U; i++) { rawCopy(n.regs[i], reinterpret_cast<void*>(regions[i].at), regions[i].size); }
  n.state = s;
  n.blockCount = blockCount;
  n.top = top;
  n.liveBytes = liveBytes;
  n.blocks = static_cast<Block*>(realloc(n.blocks, sizeof(Block) * (blockCount + 1U)));
  memcpy(n.blocks, blocks, sizeof(Block) * blockCount);
  n.contents = static_cast<uint8_t*>(realloc(n.contents, top - arena + 1U));
  rawCopy(n.contents, reinterpret_cast<void*>(arena), top - arena);
  if(worldVerbose) { fprintf(stderr, "snapshot %d: data %zu, bss %zu, %zu heap blocks\n", slot, dataSize, bssSize, blockCount); }
}

void worldRestore(int32_t slot) {
  const Snapshot& n = *snaps[slot];
  ASAN_POISON_MEMORY_REGION(reinterpret_cast<void*>(arena), top - arena);
  blockCount = n.blockCount;
  memcpy(blocks, n.blocks, sizeof(Block) * blockCount);
  top = n.top;
  liveBytes = n.liveBytes;
  rawCopy(reinterpret_cast<void*>(arena), n.contents, top - arena);
  for(size_t i = 0U; i < blockCount; i++) {
    if(!blocks[i].gone) { ASAN_UNPOISON_MEMORY_REGION(blocks[i].p, blocks[i].size); }
  }
  rawCopy(stackDataFirst, n.data, static_cast<size_t>(stackDataLast - stackDataFirst));
  rawCopy(stackBssFirst, n.bss, static_cast<size_t>(stackBssLast - stackBssFirst));
  for(size_t i = 0U; i < 6U; i++) { rawCopy(reinterpret_cast<void*>(regions[i].at), n.regs[i], regions[i].size); }
  s = n.state;
  for(DmaDescriptor *d = reinterpret_cast<DmaDescriptor*>(REG(dma + 0x280U)), *e = d + 6; d != e; d++) { ASAN_UNPOISON_MEMORY_REGION(d->buffer, rxBufferSize); }
  failNth = 0;
  trapsLeft = mostTraps;
}

void worldBoot() {
  __asan_set_error_report_callback([](const char*) { explain(); });
  struct sigaction trap = {};
  trap.sa_sigaction = onTrap;
  trap.sa_flags = SA_SIGINFO;
  if(sigaction(SIGTRAP, &trap, nullptr) != 0) { die("trap handler"); }
  for(const Region& r : regions) {
    if(mmap(reinterpret_cast<void*>(r.at), r.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != reinterpret_cast<void*>(r.at)) { die("register map"); }
  }
  if(mmap(reinterpret_cast<void*>(arena), arenaSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != reinterpret_cast<void*>(arena)) { die("heap map"); }
  ASAN_POISON_MEMORY_REGION(reinterpret_cast<void*>(arena), arenaSize);
  memset(flash, 0xff, sizeof(flash));
  memset(flash + sizeof(flash) - 4U * 4096U, 0, 128U);
  flash[sizeof(flash) - 4U * 4096U] = 5U;         // the RF data's version
  flash[3] = 0x4fU;                                 // the image header: 4 MB, 80 MHz
  REG(0x50f00050U) = 0x55000000U;
  REG(0x50f00054U) = 0x3344U;
  REG(0x50f00058U) = 0x8000U;
  s.random = 0x1234567U;
  s.us = 1000U;
  setClocks();
  call_user_start_local();
  worldRun();
}

void worldFill(uint8_t value) { fillByte = value; }
void worldCompare(bool second) {
  if(!second) { keptLength = 0U; }
  comparedLength = 0U;
  keeping = !second;
  comparing = second;
}
void worldCompareEnd() {
  if(comparing && comparedLength != keptLength) { die("frames depend on memory nobody has written: some were not sent"); }
  comparing = false;
}

void worldPreempt(uint32_t seed) { s.preemptSeed = seed; }
void worldInterruptible(bool on) {
  if(on) {
    armTrap();
  } else {
    disarmTrap();
  }
}

uint32_t worldNow() { return static_cast<uint32_t>(s.us); }
void worldFailAlloc(int32_t nth) { failNth = nth; }
void worldTxResult(uint8_t code, uint8_t count) {
  s.txCode = code;
  s.txCount = count;
}
size_t worldLiveBlocks() {
  size_t n = 0U;
  for(size_t i = 0U; i < blockCount; i++) { n += blocks[i].gone ? 0U : 1U; }
  return n;
}
size_t worldLiveBytes() { return liveBytes; }
void worldListBlocks(size_t since) {
  for(size_t i = since; i < blockCount; i++) {
    if(!blocks[i].gone) { fprintf(stderr, "block %zu: %u bytes\n", i, blocks[i].size); }
  }
}

void worldRun() {
  for(uint32_t n = 0U; n < 20000U; n++) {
    REG(macRandom) = fuzzRandom();
    if(runTask()) { continue; }
    if(!finishTransmit()) { return; }
  }
  die("20000 steps without an end");
}

void worldAdvance(uint32_t microseconds) {
  const uint64_t end = s.us + microseconds;
  for(uint32_t n = 0U;; n++) {
    if(worldVerbose && n > 199950U) { fprintf(stderr, "%llu us, alarm in %u of %u\n", (unsigned long long)s.us, REG(frc2Alarm) - REG(frc2Count), microseconds); }
    if(n > 200000U) { die("timers without an end"); }
    if(s.us >= end) { return; }                     // a task's own delay went past it
    // the FRC2 at 5 MHz, or 312.5 kHz
    const uint32_t perTick = timer2_ms_flag != 0U ? 16U : 1U;      // fifths of a microsecond
    const uint64_t left = (end - s.us) * 5U / perTick;
    const uint32_t ahead = REG(frc2Alarm) - REG(frc2Count);
    uint64_t step = left;
    bool alarm = false;
    uint32_t alarmAt = REG(frc2Alarm);            // the driver may have set another since a delay went past one
    if(s.passed) {
      step = 0U;
      alarm = true;
      alarmAt = s.passedAt;
      s.passed = false;
    } else if(!(s.fired && s.firedAt == REG(frc2Alarm)) && ahead <= left) {
      step = ahead;
      alarm = true;
    }
    // the MAC's timer 1
    bool mactimer = false;
    if((REG(tim + 0x2c8U) & 0x80000000U) != 0U) {
      const uint64_t at = (static_cast<uint64_t>(REG(tim + 0x2d0U)) << 32U) | REG(tim + 0x2ccU);
      const uint64_t ticks = at > s.us ? (at - s.us) * 5U / perTick : 0U;
      if(ticks <= step) {
        if(ticks < step) { alarm = false; }
        step = ticks;
        mactimer = true;
      }
    }
    REG(frc2Count) = REG(frc2Count) + static_cast<uint32_t>(step);
    const uint64_t fifths = step * perTick + s.tickRemainder;
    s.us += fifths / 5U;
    s.tickRemainder = static_cast<uint32_t>(fifths % 5U);
    if(!alarm && !mactimer) {
      s.us = end;
      setClocks();
      worldRun();
      return;
    }
    setClocks();
    if(mactimer) {
      REG(tim + 0x2c8U) = REG(tim + 0x2c8U) & 0x7fffffffU;
      macInterrupt(1U << 26U, 0U);
    }
    if(alarm) {
      s.fired = true;
      s.firedAt = alarmAt;
      fillStack();
      if(s.isrs[10].fn != nullptr) { s.isrs[10].fn(s.isrs[10].argument, nullptr); }
    }
    worldRun();
  }
}

// Which of the MAC's filters pass a frame: 28/30 the station's address and BSSID, 29/31 the soft AP's.
uint32_t worldFilterBits(const uint8_t* f, size_t length) {
  if(length < 10U) { return 0U; }
  uint32_t bits = 0U;
  const bool group = (f[4] & 1U) != 0U;
  const uint8_t* bssid = nullptr;
  if(length >= 24U) { bssid = (f[1] & 3U) == 0U ? f + 16 : ((f[1] & 3U) == 1U ? f + 4 : f + 10); }
  for(uint32_t i = 0U; i < 2U; i++) {
    uint8_t own[8], bss[8];
    const uint32_t a[2] = { REG(mac + 0x248U + i * 8U), REG(mac + 0x24cU + i * 8U) }, b[2] = { REG(mac + 0x228U + i * 8U), REG(mac + 0x22cU + i * 8U) };
    memcpy(own, a, 8U);
    memcpy(bss, b, 8U);
    const bool ownOn = (REG(mac + 0x25cU + i * 8U) & 0x10000U) != 0U, bssOn = (REG(mac + 0x23cU + i * 8U) & 0x10000U) != 0U;
    static const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 };
    if(ownOn && memcmp(own, f + 4, 6U) == 0) { bits |= 1U << (28U + i); }
    if(bssOn && group && (memcmp(bss, all, 6U) == 0 || (bssid != nullptr && memcmp(bss, bssid, 6U) == 0))) { bits |= 1U << (30U + i); }
  }
  if(group && (REG(dma + 0x26cU) & 0x10U) != 0U) { bits |= 1U << 30U; }   // scanning
  return bits;
}

bool worldReceive(const uint8_t* rx, const uint8_t* frame, size_t length, bool sniffed) {
  if(length >= 24U && frame[0] == 0x80U && length + 12U <= sizeof(s.beacon) && !sniffed) {
    memcpy(s.beacon, rx, 12U);
    memcpy(s.beacon + 12, frame, length);
    s.beaconLength = length;
  }
  return receiveNow(rx, frame, length, sniffed);
}

namespace {
  bool receiveNow(const uint8_t* rx, const uint8_t* frame, size_t length, bool sniffed) {
    if((REG(dma + 0x204U) & 0x80000000U) == 0U || (REG(mac + 0x218U) & 0x100U) == 0U) { return false; }
    DmaDescriptor* const d = reinterpret_cast<DmaDescriptor*>(REG(dma + 0x208U));   // where the MAC fills next
    if(d == nullptr || d->next == nullptr) { return false; }
    const size_t size = (d->control & 0xfffU);
    if(size != rxBufferSize) { return false; }     // the terminator
    if(length + 12U > size) { length = size - 12U; }
    memset(d->buffer, fillByte, size);
    memcpy(d->buffer, rx, 12U);
    memcpy(d->buffer + 12, frame, length);
    if(!sniffed) { ASAN_POISON_MEMORY_REGION(d->buffer + 12U + length, size - 12U - length); }
    d->control = (d->control & 0xff000fffU) | (static_cast<uint32_t>(length + 12U) << 12U);
    d->control = (d->control | (1U << 30U)) & 0x7fffffffU;
    REG(dma + 0x208U) = reinterpret_cast<uint32_t>(d->next);
    REG(dma + 0x214U) = reinterpret_cast<uint32_t>(d);
    REG(tim + 0x2fcU) = static_cast<uint32_t>(s.us);
    macInterrupt(1U << 8U, 0U);
    return true;
  }
}   // namespace

extern "C" {
uint32_t fuzzRandom() {
  uint32_t x = s.random;
  x ^= x << 13U;
  x ^= x >> 17U;
  x ^= x << 5U;
  return s.random = x;
}

// Hooks copy.py puts into the driver.
void fuzzGiveBack(uint8_t* buffer, uint32_t size) { ASAN_UNPOISON_MEMORY_REGION(buffer, size); }
void fuzzFill(uint8_t* buffer, uint32_t size) { memset(buffer, fillByte, size); }
void fuzzTransmit(uint32_t index) {
  if(worldVerbose) { fprintf(stderr, "queue %u on\n", index); }
  s.txPending |= 1U << index;
}
void fuzzNoTransmit(uint32_t index) {
  if(s.sending.on && s.sending.queue == index) { s.sending.on = false; }
  if(worldVerbose) { fprintf(stderr, "queue %u off\n", index); }
  s.txPending &= ~(1U << index);
}

unsigned long millis() { return static_cast<uint32_t>(s.us / 1000U); }
unsigned long micros() { return static_cast<uint32_t>(s.us); }
void delayMicroseconds(unsigned int) {}
void ets_delay_us(uint32_t us) {
  s.us += us;
  const uint32_t ticks = us * 5U / (timer2_ms_flag != 0U ? 16U : 1U);
  const uint32_t ahead = REG(frc2Alarm) - REG(frc2Count);
  if(ahead <= ticks && !(s.fired && s.firedAt == REG(frc2Alarm))) {
    s.passed = true;
    s.passedAt = REG(frc2Alarm);
  }
  REG(frc2Count) = REG(frc2Count) + ticks;
  setClocks();
}
void esp8266WpaRunOnStack(void (*fn)(void*), void* argument, void*) { fn(argument); }

void* pvPortMalloc(size_t n, const char* f, int32_t l) { return take(n, false, f, l, __builtin_return_address(0)); }
void* pvPortZalloc(size_t n, const char* f, int32_t l) { return take(n, true, f, l, __builtin_return_address(0)); }
void vPortFree(const void* p, const char*, int32_t) { give(p, __builtin_return_address(0)); }
size_t xPortGetFreeHeapSize() { return 40000U; }
size_t xPortWantedSizeAlign(size_t n) { return (n + 15U) & ~7U; }
void* fz_malloc(size_t n) { return take(n, false, nullptr, 0, __builtin_return_address(0)); }
void* fz_calloc(size_t a, size_t b) { return take(a * b, true, nullptr, 0, __builtin_return_address(0)); }
void fz_free(const void* p) { give(p, __builtin_return_address(0)); }
void* fz_new(size_t n, const void*) { return take(n, false, nullptr, 0, __builtin_return_address(0)); }
void fz_delete(const void* p, size_t) { give(p, __builtin_return_address(0)); }

void ets_intr_lock() { s.locked = true; }
void ets_intr_unlock() { s.locked = false; }
bool ets_task(Task fn, uint32_t prio, Event* events, uint32_t length) {
  const bool pending = s.tasks[prio & 0xffU].pending;
  s.tasks[prio & 0xffU] = { fn, events, static_cast<uint8_t>(length), 0U, 0U, 0U, pending };
  return true;
}
bool ets_post(uint32_t prio, uint32_t sig, uint32_t par) {
  State::Queue& t = s.tasks[prio & 0xffU];
  if(t.used >= t.length) { return true; }          // true: not posted
  t.events[t.post] = { sig, par };
  t.post++;
  if(t.post == t.length) { t.post = 0U; }
  t.used++;
  if(t.used == 1U) { t.pending = true; }
  return false;
}
void ets_isr_attach(int32_t i, Isr fn, void* argument) { s.isrs[i & 15] = { fn, argument }; }

void lldesc_build_chain(DmaDescriptor* d, uint32_t bytes, void* buffer, uint32_t bufferBytes, uint32_t block, uint32_t owner, DmaDescriptor** head, DmaDescriptor** tail) {
  uint32_t n = bufferBytes / block;
  if(n > bytes / sizeof(DmaDescriptor)) { n = bytes / sizeof(DmaDescriptor); }
  for(uint32_t i = 0U; i < n; i++) {
    d[i].control = block | (owner << 31U);
    d[i].buffer = static_cast<uint8_t*>(buffer) + i * block;
    d[i].next = i + 1U < n ? &d[i + 1U] : nullptr;
  }
  *head = d;
  *tail = &d[n - 1U];
}
DmaDescriptor* lldesc_num2link(DmaDescriptor* d, uint32_t n) {
  while(n-- != 0U) { d = d->next; }
  return d;
}
uint32_t roundup2(uint32_t v, uint32_t m) { return (v + m - 1U) & ~(m - 1U); }

int32_t ets_memcmp(const void* a, const void* b, size_t n) { return memcmp(a, b, n); }
void* ets_memcpy(void* a, const void* b, size_t n) { return memmove(a, b, n); }
void* ets_memset(void* a, int32_t c, size_t n) { return memset(a, c, n); }
void ets_bzero(void* a, size_t n) { memset(a, 0, n); }
char* ets_strcpy(char* a, const char* b) { return strcpy(a, b); }
size_t ets_strlen(const char* a) { return strlen(a); }
int32_t ets_strncmp(const char* a, const char* b, size_t n) { return strncmp(a, b, n); }

// "%s %u\n" is how every library reports an assertion before it stops for good.
int32_t ets_printf(const char* format, ...) {
  va_list v;
  va_start(v, format);
  if(strcmp(format, "%s %u\n") == 0 || strstr(format, "assert") != nullptr) {
    fprintf(stderr, "HALT ");
    vfprintf(stderr, format, v);
    abort();
  }
  if(worldVerbose) { vfprintf(stderr, format, v); }
  va_end(v);
  return 0;
}
int32_t ets_vprintf(void (*)(char), const char* format, va_list v) {
  static char line[2048];
  const int32_t n = vsnprintf(line, sizeof(line), format, v);
  if(worldVerbose) { fputs(line, stderr); }
  return n;
}
void ets_write_char(char) {}

int32_t SPIRead(uint32_t at, void* to, uint32_t n) {
  if(at + n > sizeof(flash)) { return 1; }
  memcpy(to, flash + at, n);
  return 0;
}
int32_t SPIWrite(uint32_t at, const void* from, uint32_t n) {
  if(at + n > sizeof(flash)) { return 1; }
  memcpy(flash + at, from, n);
  return 0;
}
int32_t SPIEraseSector(uint32_t sector) {
  if(sector >= sizeof(flash) / 4096U) { return 1; }
  memset(flash + sector * 4096U, 0xff, 4096U);
  return 0;
}
int32_t SPI_read_status(void*, uint32_t* status) {
  *status = 0U;
  return 0;
}
void* flashchip = &chip;

uint8_t ethbroadcast[6] = { 255, 255, 255, 255, 255, 255 };
uint8_t chip6_phy_init_ctrl[128];
uint32_t* phy_rx_gain_dc_table = gainTable;
uint8_t phy_rx_gain_dc_flag;
uint32_t adc_rand_noise;
void* netif_default;
static void phyFunction(uint32_t, uint32_t, uint32_t, uint32_t) {}
static void (*phyTable[64])(uint32_t, uint32_t, uint32_t, uint32_t);
void (**g_phyFuns)(uint32_t, uint32_t, uint32_t, uint32_t) = phyTable;
__attribute__((constructor)) static void phyInit() {
  for(void (*&f)(uint32_t, uint32_t, uint32_t, uint32_t) : phyTable) { f = phyFunction; }
}

uint32_t phy_get_rand() { return fuzzRandom(); }
int32_t read_hw_noisefloor() { return -380; }
uint32_t rtc_get_reset_reason() { return 1U; }
uint32_t ets_get_cpu_frequency() { return 160U; }
uint32_t user_rf_cal_sector_set() { return 1019U; }
uint32_t pm_rtc_clock_cali(uint32_t* p) { return p != nullptr ? p[1] = 23552U : 23552U; }
uint32_t pm_rtc2usec(uint32_t ticks, uint32_t period) { return static_cast<uint32_t>(static_cast<uint64_t>(ticks) * period >> 12U); }
uint64_t pm_usec2rtc_64(uint32_t us, uint32_t period) { return period == 0U ? 0U : (static_cast<uint64_t>(us) << 12U) / period; }

// lwIP 1.4's face: a pbuf has next, payload, tot_len, len, type, flags, ref and the SDK's frame.
struct Pbuf {
  Pbuf* next;
  uint8_t* payload;
  uint16_t total, length;
  uint8_t type, flags;
  uint16_t ref;
  void* eb;
};
void* pbuf_alloc(int32_t layer, uint16_t length, int32_t type) {
  const uint32_t room = layer == 3 ? 0U : 54U;
  const uint32_t link = 36U;                      // PBUF_LINK_HLEN, what the frame's 802.11 header grows into
  Pbuf* const p = static_cast<Pbuf*>(take(sizeof(Pbuf) + (type == 2 ? 0U : room + link + length), false));
  if(p == nullptr) { return nullptr; }
  *p = { nullptr, type == 2 ? nullptr : reinterpret_cast<uint8_t*>(p + 1) + room + link, length, length, static_cast<uint8_t>(type), 0U, 1U, nullptr };
  return p;
}
// As the lwIP 2 glue's: a pbuf in use elsewhere stays, and what one names as its frame goes to the
// receive chain, whatever kind of frame that is.
uint8_t pbuf_free(Pbuf* p) {
  if(p->ref == 0U) { die("pbuf_free of a freed pbuf"); }
  if(p->next != nullptr || p->ref != 1U || (p->type != 0U && p->type != 2U)) { return 0U; }
  if(p->eb != nullptr) {
    if(*static_cast<const EsfBuf*>(p->eb)->control != 0U && static_cast<const EsfBuf*>(p->eb)->pbuf == p && p->type == 0U) { die("a sent frame goes to the receive chain"); }
    ppRecycleRxPkt(p->eb);
  }
  p->ref = 0U;
  give(p);
  return 1U;
}
void pbuf_ref(Pbuf* p) { p->ref++; }
int32_t pbuf_copy(Pbuf* to, const Pbuf* from) {
  uint32_t at = 0U;
  for(; from != nullptr; from = from->next) {
    memcpy(to->payload + at, from->payload, from->length);
    at += from->length;
  }
  return 0;
}
uint32_t delivered;
int32_t ethernet_input(Pbuf* p, void*) {
  uint32_t sum = 0U;
  for(uint32_t i = 0U; i < p->length; i++) { sum += p->payload[i]; }
  delivered = delivered * 31U + sum;
  if(worldVerbose) { fprintf(stderr, "to lwIP: %u bytes, type %02x%02x\n", p->length, p->length > 13U ? p->payload[12] : 0, p->length > 13U ? p->payload[13] : 0); }
  pbuf_free(p);
  return 0;
}
void* netif_add(void* netif, const uint32_t*, const uint32_t*, const uint32_t*, void*, int32_t (*init)(void*), void* input) {
  *reinterpret_cast<void**>(static_cast<uint8_t*>(netif) + 0x10) = input;
  init(netif);
  return netif;
}
void netif_set_up(uint8_t* netif) { netif[0x39] |= 1U; }
void netif_set_down(uint8_t* netif) { netif[0x39] &= 0xfeU; }
void netif_set_default(void* netif) { netif_default = netif; }
int32_t pbkdf2_sha1(const char* passphrase, const uint8_t* ssid, size_t ssidLength, int32_t, uint8_t* out, size_t) {
  Esp8266Wpa::Crypto::pbkdf2Sha1(reinterpret_cast<const uint8_t*>(passphrase), strlen(passphrase), ssid, ssidLength, out);
  return 0;
}

asm(".globl _bss_start\n.globl _bss_end\n_bss_start:\n_bss_end:\n");
}
