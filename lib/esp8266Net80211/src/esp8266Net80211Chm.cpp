#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 wl_chm.o, in source: every global it defines is defined here, so the linker
// never pulls that member in, and one left out fails the link as a duplicate. This is the channel
// manager: the channel the radio is on, the home channel it returns to, and the one operation at
// a time (a scan dwell, a probe, a connect) that takes the radio elsewhere, under a lock the
// higher-priority requester can take over. Offsets and signatures are those of NONOSDK22x_190703
// (esp8266Net80211Output.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Chm replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include <ets_sys.h>

using OpCallback = void (*)(const void* argument, int status);
}

namespace {

  // Layouts used below, besides those esp8266Net80211Output.cpp lists: g_ic + 0x12c -> the home
  // channel's record, + 0x214 a mode (1: the home channel is channel 1), + 0x341 the soft AP's
  // channel.
  constexpr int lockTaken = 3;
  constexpr int statusCancelled = 4;
  constexpr uint8_t noIndex = 0xff;
  constexpr uint32_t channelCount = 14U;

  struct Operation {
    const uint8_t* channel;
    uint32_t firstMs;
    uint32_t lastMs;
    const void* argument;
    OpCallback start;
    OpCallback end;
  };

  // No member initialisers: the SDK runs chm_init() from its attach, before any constructor.
  // cppcheck-suppress-begin uninitMemberVarNoCtor
  struct ChannelManager {
    uint8_t* ic;
    Operation op;
    OpCallback lockCancelled;
    const void* lockArgument;
    ETSTimer firstTimer;
    ETSTimer lastTimer;
    const uint8_t* current;
    uint8_t locked;
    uint8_t holder;
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor

  ChannelManager chm;

  template<typename T>
  T& field(void* base, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset); }

  uint16_t frequencyOf(const uint8_t* channel) { return field<uint16_t>(const_cast<uint8_t*>(channel), 4); }

} // namespace

extern "C" {

extern uint8_t g_ic[];
extern uint8_t BcnEb_update;

void phy_change_channel(uint32_t frequency, int calibrate, int unused);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
void chm_set_current_channel(const uint8_t* channel);
void chm_end_op(int status);
void chm_cancel_op();

} // extern "C"

namespace {

  void endOpTimeout(void* /*argument*/) { chm_end_op(0); }

  // Tunes to the operation's channel, starts it, and ends it after its first time when that is the
  // shorter, else after its last; at once when it has neither.
  void changeChannel() {
    const OpCallback start = chm.op.start;
    const void* const argument = chm.op.argument;
    if(frequencyOf(chm.current) != frequencyOf(chm.op.channel)) { chm_set_current_channel(chm.op.channel); }
    if(start != nullptr) { start(argument, 0); }
    const uint32_t first = chm.op.firstMs;
    const uint32_t last = chm.op.lastMs;
    if(first == 0U && last == 0U) {
      memset(&chm.op, 0, sizeof(chm.op));
      return;
    }
    if(first != 0U && first < last) {
      ets_timer_disarm(&chm.firstTimer);
      ets_timer_arm_new(&chm.firstTimer, static_cast<int>(first), 0, 1);
    }
    ets_timer_disarm(&chm.lastTimer);
    ets_timer_arm_new(&chm.lastTimer, static_cast<int>(chm.op.lastMs), 0, 1);
  }

} // namespace

extern "C" {

// Interrupt handlers of the SDK ask for the channel, so it is read from IRAM.
const uint8_t* IRAM_ATTR chm_get_current_channel() { return chm.current; }

// Starts on the soft AP's channel, channel 1 in mode 1.
void chm_init(uint8_t* ic) {
  chm.ic = ic;
  const uint32_t index = (g_ic[0x214] != 1U) ? static_cast<uint8_t>(g_ic[0x341] - 1U) : 0U;
  ets_intr_lock();
  uint8_t* const home = ic + 0x84 + 12U * index;
  if(field<uint8_t*>(ic, 0x12c) != home) { BcnEb_update = 1U; }
  field<uint8_t*>(ic, 0x12c) = home;
  ets_intr_unlock();
  chm_set_current_channel(home);
  ets_timer_setfn(&chm.firstTimer, endOpTimeout, nullptr);
  ets_timer_setfn(&chm.lastTimer, endOpTimeout, nullptr);
}

// The lock for `requester`; one holding it with the same or a higher number loses it, its
// operation cancelled. 3 while a lower number holds it.
int chm_acquire_lock(uint32_t requester, OpCallback cancelled, const void* argument) {
  if(chm.locked != 0U) {
    if(chm.holder < requester) { return lockTaken; }
    chm_cancel_op();
  }
  chm.holder = static_cast<uint8_t>(requester);
  chm.lockCancelled = cancelled;
  chm.lockArgument = argument;
  chm.locked = 1U;
  return 0;
}

void chm_release_lock() {
  chm.lockArgument = nullptr;
  chm.lockCancelled = nullptr;
  chm.locked = 0U;
  chm.holder = 0U;
}

// 3 while another operation runs.
int chm_start_op(const uint8_t* channel, uint32_t firstMs, uint32_t lastMs, OpCallback start, OpCallback end, const void* argument) {
  if(chm.op.channel != nullptr) { return lockTaken; }
  chm.op.channel = channel;
  chm.op.firstMs = firstMs;
  chm.op.lastMs = lastMs;
  chm.op.start = start;
  chm.op.end = end;
  chm.op.argument = argument;
  changeChannel();
  return 0;
}

// The operation's end callback gets the status and no argument.
void chm_end_op(int status) {
  const OpCallback end = chm.op.end;
  memset(&chm.op, 0, sizeof(chm.op));
  if(end != nullptr) { end(nullptr, status); }
}

// Ends a running operation, and tells the lock's holder it is cancelled.
void chm_cancel_op() {
  if(chm.op.channel != nullptr) {
    ets_timer_disarm(&chm.firstTimer);
    ets_timer_disarm(&chm.lastTimer);
    chm_end_op(statusCancelled);
  }
  if(chm.lockCancelled != nullptr) { chm.lockCancelled(chm.lockArgument, statusCancelled); }
}

void chm_return_home_channel() {
  const uint8_t* const home = field<uint8_t*>(g_ic, 0x12c);
  if(frequencyOf(chm_get_current_channel()) != frequencyOf(home)) { chm_set_current_channel(home); }
}

void chm_set_current_channel(const uint8_t* channel) {
  phy_change_channel(frequencyOf(channel), 1, 0);
  ets_intr_lock();
  chm.current = channel;
  ets_intr_unlock();
}

uint8_t chm_freq2index(uint32_t frequency) {
  for(uint8_t i = 0U; i < channelCount; ++i) {
    if(field<uint16_t>(chm.ic, 0x88U + 12U * i) == frequency) { return i; }
  }
  return noIndex;
}

int chm_check_same_channel() { return (ieee80211_chan2ieee(field<uint8_t*>(g_ic, 0x12c)) == ieee80211_chan2ieee(chm_get_current_channel())) ? 1 : 0; }

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
