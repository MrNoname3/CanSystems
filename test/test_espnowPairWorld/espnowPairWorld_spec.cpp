// Two boards that pair, each with the library's own source, and a stranger who knows their
// addresses: the radio loses, doubles, holds back and brings back frames, acknowledgments get lost,
// transmit reports come late, the applications begin anew at any moment. Whatever happens, no key
// goes out readable or to the wrong one, a board that reports success has the other's key, and a
// radio that is good again lets the next pairing through. Every run is the same: a failure names
// the seed and the step.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

#include "BDDTest.h"
#include "esp8266EspnowKey.hpp"
#include "esp8266EspnowSdk.hpp"

extern "C" {
alignas(8) uint8_t g_ic[1704];                    // of the board that runs
uint8_t ccmp[24];
uint8_t BcnEb_update;
}

// The same source for each board: its names in C are the board's own.
#define BOARD(name) station_##name
#define simple_pair_deinit BOARD(deinit)
#define simple_pair_enter_state BOARD(enter_state)
#define simple_pair_get_state BOARD(get_state)
#define simple_pair_get_peer_mac BOARD(get_peer_mac)
#define simple_pair_init BOARD(init)
#define simple_pair_state_reset BOARD(state_reset)
#define simple_pair_ap_enter_announce_mode BOARD(ap_enter_announce_mode)
#define simple_pair_sta_enter_scan_mode BOARD(sta_enter_scan_mode)
#define simple_pair_sta_start_negotiate BOARD(sta_start_negotiate)
#define simple_pair_ap_start_negotiate BOARD(ap_start_negotiate)
#define simple_pair_ap_refuse_negotiate BOARD(ap_refuse_negotiate)
#define simple_pair_set_peer_ref BOARD(set_peer_ref)
#define simple_pair_get_peer_ref BOARD(get_peer_ref)
#define register_simple_pair_status_cb BOARD(register_status_cb)
#define unregister_simple_pair_status_cb BOARD(unregister_status_cb)
#define simple_pair_get_version BOARD(get_version)
namespace StationBoard {
#include "../../lib/esp8266Espnow/src/esp8266EspnowSimplePair.cpp"   // NOLINT(bugprone-suspicious-include)
}
#undef BOARD
#define BOARD(name) accessPoint_##name
namespace AccessPointBoard {
#include "../../lib/esp8266Espnow/src/esp8266EspnowSimplePair.cpp"   // NOLINT(bugprone-suspicious-include)
}

namespace {
  using Bytes = std::vector<uint8_t>;

  uint32_t state = 1U;
  uint32_t random32() {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return state;
  }
  bool onceIn(uint32_t steps) { return (steps != 0U) && ((random32() % steps) == 0U); }

  const char* broken = nullptr;                   // the first rule found broken
  void rule(bool kept, const char* name) {
    if(!kept && (broken == nullptr)) { broken = name; }
  }

  constexpr uint8_t frameKey = 5U;
  constexpr uint8_t finished = 0U, requestReceived = 1U;
  constexpr size_t frameOffset = 7U, keyDataOffset = 11U;

  struct Frame {
    Bytes to;
    Bytes from;
    Bytes element;
    Bytes key;                                    // what it is encrypted under; empty: readable
  };
  struct Entry {
    bool used = false;
  };
  struct Report {
    uint32_t due = 0U;
    bool acknowledged = false;
    Frame frame;
  };
  struct Board {
    uint8_t ic[sizeof(g_ic)] = { 0U };
    uint8_t vif[4] = { 0U };
    Bytes mac;
    VendorReceive receive = nullptr;
    VendorGetKey keyOf = nullptr;
    void (*transmitted)(void* m) = nullptr;
    Entry entries[25];
    std::map<ETSTimer*, uint32_t> timers;
    std::deque<Report> reports;
    std::vector<uint8_t> statuses;
    Bytes requester;                              // who asked last
  };
  Board boards[2];
  Board* running = nullptr;
  constexpr size_t station = 0U, accessPoint = 1U;
  uint32_t now = 0U;
  std::deque<Frame> air;
  std::vector<Frame> heard;
  uint32_t lossRate = 0U;

  template<typename Run>
  void on(Board& board, Run run) {
    Board* const before = running;
    if(before != nullptr) { memcpy(before->ic, g_ic, sizeof(g_ic)); }
    running = &board;
    memcpy(g_ic, board.ic, sizeof(g_ic));
    run();
    memcpy(board.ic, g_ic, sizeof(g_ic));
    running = before;
    if(before != nullptr) { memcpy(g_ic, before->ic, sizeof(g_ic)); }
  }

  Bytes keyBytes(const uint8_t* block) {
    if(block == nullptr) { return {}; }
    const uint8_t* const bytes = Espnow::VendorKey::bytes(block);
    return Bytes(bytes, bytes + 16);
  }

  // What ieee80211_recv_action_vendor_spec() lets through for simple pair.
  void arrive(Board& board, const Frame& frame) {
    if((frame.to != board.mac) || (board.receive == nullptr)) { return; }
    on(board, [&]() -> void {
      const Bytes key = keyBytes((board.keyOf == nullptr) ? nullptr : board.keyOf(frame.from.data()));
      if(frame.key != key) { return; }
      Bytes element = frame.element;
      board.receive(frame.from.data(), element.data(), static_cast<uint8_t>(element[1] + 2U));
    });
  }

  size_t usedEntries(const Board& board) {
    return static_cast<size_t>(std::count_if(std::begin(board.entries), std::end(board.entries), [](const Entry& e) -> bool { return e.used; }));
  }

  void onStatus(uint8_t* mac, uint8_t status) {
    running->statuses.push_back(status);
    if(status == requestReceived) { running->requester.assign(mac, mac + 6); }
  }
}   // namespace

extern "C" {
void* pvPortZalloc(size_t size, const char* /*file*/, int /*line*/) { return calloc(1U, size); }
void vPortFree(void* pointer, const char* /*file*/, int /*line*/) { free(pointer); }
int register_ieee80211_action_vendor_spec_cb(uint32_t /*index*/, VendorReceive callback) {
  running->receive = callback;
  return (callback == nullptr) ? -1 : 0;
}
void unregister_ieee80211_action_vendor_spec_cb(uint32_t /*index*/) { running->receive = nullptr; }
int register_ieee80211_action_vendor_get_key_cb(uint32_t /*index*/, VendorGetKey callback) {
  running->keyOf = callback;
  return (callback == nullptr) ? -1 : 0;
}
void unregister_ieee80211_action_vendor_get_key_cb(uint32_t /*index*/) { running->keyOf = nullptr; }
void ieee80211_action_vendor_require_protection(uint32_t /*index*/, bool /*required*/) {}
// cppcheck-suppress constParameterPointer ; the stack's prototype
int ieee80211_send_action_vendor_spec(uint8_t* vif, const uint8_t* da, const uint8_t* data, uint32_t length, uint32_t /*callbackId*/, uint32_t /*keyIndex*/) {
  rule(vif == running->vif, "a frame leaves through the board's own interface");
  if(onceIn(lossRate * 2U)) { return 1; }         // no buffer
  Frame f = { Bytes(da, da + 6), running->mac, Bytes(data, data + length), keyBytes(running->keyOf(da)) };
  rule((f.element[frameOffset] != frameKey) || !f.key.empty(), "the lasting key goes out encrypted");
  const bool arrives = !onceIn(lossRate);
  if(arrives) { air.push_back(f); }
  heard.push_back(f);
  running->reports.push_back({ now + ((lossRate != 0U) ? random32() % 300U : 0U), arrives && !onceIn(lossRate), f });
  return 0;
}
uint8_t* ieee80211_add_ie_vendor_esp_now(uint8_t* frm, const uint8_t* /*data*/, uint8_t /*length*/) { return frm; }
uint8_t* ieee80211_add_ie_vendor_esp_simple_pair(uint8_t* frm, uint8_t b7, uint8_t b8, uint8_t b9, uint8_t b10, const uint8_t* data, uint8_t length) {
  const uint8_t head[11] = { 221U, static_cast<uint8_t>(length + 9U), 0x18U, 0xfeU, 0x34U, 5U, 1U, b7, b8, b9, b10 };
  memcpy(frm, head, sizeof(head));
  if(data != nullptr && length != 0U) { memcpy(frm + 11, data, length); }
  return frm + 11 + length;
}
int ieee80211_avs_fetch_key_idx() {
  for(int32_t i = 24; i >= 8; i--) {
    if(!running->entries[i].used) { return i; }
  }
  return -1;
}
void ieee80211_avs_clear_key_idx(int /*index*/) {}
int ic_set_key(uint32_t /*interface*/, uint32_t /*algorithm*/, uint32_t /*keyIndex*/, const uint8_t* /*address*/, uint32_t entry, const uint8_t* /*key*/, uint8_t /*keyLength*/) {
  running->entries[entry].used = true;
  return 0;
}
void ic_remove_key(uint32_t entry) { running->entries[entry].used = false; }
uint32_t phy_get_rand() { return random32(); }
int wDev_Is_Mac_Key_Exist(const uint8_t* /*mac*/, uint32_t /*keyIndex*/) { return (usedEntries(*running) != 0U) ? 1 : 0; }
int ppRegisterTxCallback(void (*callback)(void* m), int /*id*/) {
  running->transmitted = callback;
  return 0;
}
int ppUnregisterTxCallback(int /*id*/) {
  running->transmitted = nullptr;
  return 0;
}
void ets_timer_setfn(ETSTimer* timer, ETSTimerFunc* function, void* argument) {
  timer->timer_func = function;
  timer->timer_arg = argument;
}
void ets_timer_disarm(ETSTimer* timer) { running->timers.erase(timer); }
void ets_timer_arm_new(ETSTimer* timer, int time, int /*repeat*/, int /*isMilliseconds*/) { running->timers[timer] = now + static_cast<uint32_t>(time); }
void ets_delay_us(uint32_t /*microseconds*/) {}
}

namespace {
  Bytes lasting;                                  // what the access point's application gives out
  std::vector<Bytes> givenOut;                    // every lasting key so far
  uint32_t pairings = 0U;
  bool keyAcknowledged = false;                   // the station's radio has the key of this pairing

  void begin() {
    memset(g_ic, 0, sizeof(g_ic));
    for(size_t i = 0U; i < 2U; i++) {
      Board& b = boards[i];
      b = Board();
      b.mac = { 2U, 0U, 0U, 0U, 0U, static_cast<uint8_t>(i + 1U) };
      b.ic[0x214] = static_cast<uint8_t>(i + 1U);
    }
    for(size_t i = 0U; i < 2U; i++) {
      const uint8_t* const vif = boards[i].vif;
      memcpy(boards[i].ic + (i == 0U ? 0x10 : 0x14), &vif, sizeof(vif));
    }
    air.clear();
    heard.clear();
    givenOut.clear();
    on(boards[station], []() -> void {
      (void)StationBoard::station_init();
      (void)StationBoard::station_register_status_cb(onStatus);
    });
    on(boards[accessPoint], []() -> void {
      (void)AccessPointBoard::accessPoint_init();
      (void)AccessPointBoard::accessPoint_register_status_cb(onStatus);
    });
  }
  void end() {
    on(boards[station], StationBoard::station_deinit);
    on(boards[accessPoint], AccessPointBoard::accessPoint_deinit);
    for(const Board& b : boards) { rule(usedEntries(b) == 0U, "no key entry is left when it stops"); }
  }

  // The applications: the access point's announces, and accepts the board it knows; the station's
  // scans and asks.
  void announce() {
    on(boards[accessPoint], []() -> void { (void)AccessPointBoard::accessPoint_ap_enter_announce_mode(); });
  }
  void ask() {
    on(boards[station], []() -> void {
      uint8_t temporary[16];
      memset(temporary, 0x3c, sizeof(temporary));
      (void)StationBoard::station_sta_enter_scan_mode();
      (void)StationBoard::station_set_peer_ref(boards[accessPoint].mac.data(), temporary, nullptr);
      (void)StationBoard::station_sta_start_negotiate();
    });
  }
  void applications() {
    for(const uint8_t status : std::vector<uint8_t>(std::move(boards[accessPoint].statuses))) {
      if(status == requestReceived && boards[accessPoint].requester == boards[station].mac && AccessPointBoard::accessPoint_get_state() == 7U) {
        std::generate(lasting.begin(), lasting.end(), []() -> uint8_t { return static_cast<uint8_t>(random32() >> 9U); });
        givenOut.push_back(lasting);
        keyAcknowledged = false;
        on(boards[accessPoint], []() -> void {
          uint8_t temporary[16];
          memset(temporary, 0x3c, sizeof(temporary));
          (void)AccessPointBoard::accessPoint_set_peer_ref(boards[station].mac.data(), temporary, lasting.data());
          (void)AccessPointBoard::accessPoint_ap_start_negotiate();
        });
      }
      if(status == finished) { rule(keyAcknowledged, "the access point reports success only when the station's radio has the key"); }
    }
    boards[accessPoint].statuses.clear();
    for(const uint8_t status : boards[station].statuses) {
      if(status != finished) { continue; }
      uint8_t key[16];
      on(boards[station], [&]() -> void { (void)StationBoard::station_get_peer_ref(nullptr, nullptr, key); });
      // Nothing in the protocol is fresh but the temporary key, which stays the same here: while
      // the radio brings back old frames, the key may be that of an earlier pairing.
      const Bytes taken(key, key + 16);
      rule((lossRate != 0U) ? std::find(givenOut.begin(), givenOut.end(), taken) != givenOut.end() : taken == lasting, "a station that reports success has the access point's key");
      pairings++;
    }
    boards[station].statuses.clear();
  }

  // The stranger has both addresses and everything it has heard, and no key.
  void stranger() {
    Frame f;
    if(!heard.empty() && onceIn(2U)) {
      f = heard[random32() % heard.size()];
    } else {
      const size_t to = random32() % 2U;
      f.to = boards[to].mac;
      f.from = onceIn(4U) ? Bytes{ 2U, 9U, 9U, 9U, 9U, 9U } : boards[1U - to].mac;
      f.element = { 221U, 9U, 0x18U, 0xfeU, 0x34U, 5U, 1U, static_cast<uint8_t>(1U + random32() % 5U), static_cast<uint8_t>(random32() & 1U), 0U, static_cast<uint8_t>(random32() & 1U) };
      if(onceIn(2U)) {
        f.element[1] = 25U;
        f.element.resize(keyDataOffset + 16U, 0xeeU);
      }
    }
    for(Board& b : boards) { arrive(b, f); }
    uint8_t key[16];
    on(boards[station], [&]() -> void { (void)StationBoard::station_get_peer_ref(nullptr, nullptr, key); });
    rule(Bytes(key, key + 16) != Bytes(16U, 0xeeU), "the stranger's key is not taken");
  }

  void run() {
    now += 1U + random32() % 40U;
    // A good radio reports a frame before its answer can arrive.
    for(Board& b : boards) {
      if(!b.reports.empty() && static_cast<int32_t>(now - b.reports.front().due) >= 0) {
        const bool ok = b.reports.front().acknowledged;
        const Frame frame = b.reports.front().frame;
        const Bytes& element = frame.element;
        b.reports.pop_front();
        if(ok && element.size() >= keyDataOffset + 16U && Bytes(element.begin() + keyDataOffset, element.begin() + keyDataOffset + 16) == lasting) { keyAcknowledged = true; }
        alignas(8) uint8_t m[64] = { 0U };
        uint8_t control[16] = { 0U };
        control[15] = ok ? 1U : 2U;
        uint8_t header[80] = { 0U };
        header[1] = frame.key.empty() ? 0U : 0x40U;
        memcpy(header + 4, frame.to.data(), 6U);
        memcpy(header + (frame.key.empty() ? 32 : 40), element.data(), element.size());
        const uint8_t* pointer = control;
        memcpy(m + 0x24, &pointer, sizeof(pointer));
        pointer = header;
        memcpy(m + 0x10, &pointer, sizeof(pointer));
        on(b, [&]() -> void { b.transmitted(m); });
      }
      for(const std::pair<ETSTimer* const, uint32_t>& t : std::map<ETSTimer*, uint32_t>(b.timers)) {
        if(static_cast<int32_t>(now - t.second) < 0 || b.timers.count(t.first) == 0U) { continue; }
        b.timers.erase(t.first);
        on(b, [&]() -> void { t.first->timer_func(t.first->timer_arg); });
      }
    }
    if(!air.empty() && !onceIn(3U)) {
      const size_t at = (lossRate != 0U && onceIn(8U)) ? random32() % air.size() : 0U;
      const Frame f = air[at];
      if(lossRate == 0U || !onceIn(lossRate)) { air.erase(air.begin() + static_cast<std::ptrdiff_t>(at)); }
      arrive((f.to == boards[station].mac) ? boards[station] : boards[accessPoint], f);
    }
    applications();
  }
}   // namespace

bool test_any_pairing() {
  IT("gives the key to the board that is meant, encrypted, and recovers from any interruption");
  lasting.resize(16U);
  for(uint32_t seed = 1U; (seed <= 300U) && (broken == nullptr); seed++) {
    state = seed * 2654435761U;
    static constexpr uint32_t rates[] = { 50U, 10U, 5U, 3U };
    begin();
    lossRate = rates[seed % 4U];
    uint32_t step = 0U;
    for(; (step < 6000U) && (broken == nullptr); step++) {
      // Every other 1500 steps the applications leave alone what they began.
      const bool restless = (step % 3000U) < 1500U;
      if(onceIn(restless ? 200U : 1400U)) { announce(); }
      if(onceIn(restless ? 200U : 1400U)) { ask(); }
      if(onceIn(20U)) { stranger(); }
      run();
    }
    // The radio is good again and the stranger gone: what is under way ends, and the next goes through.
    lossRate = 0U;
    for(uint32_t i = 0U; (i < 8000U) && (broken == nullptr); i++) { run(); }
    for(const Board& b : boards) { rule(usedEntries(b) == 0U, "the temporary key goes when the pairing ends"); }
    for(uint32_t round = 0U; (round < 4U) && (broken == nullptr); round++) {
      // One that is left halfway, its last frame lost, does not stand in the way of the next.
      announce();
      ask();
      for(uint32_t i = random32() % 24U; i != 0U; i--) { run(); }
      air.clear();
      run();
      air.clear();
      run();
      const uint32_t before = pairings;
      announce();
      ask();
      for(uint32_t i = 0U; (i < 1000U) && (broken == nullptr); i++) { run(); }
      rule(pairings == before + 1U, "the next pairing succeeds");
    }
    end();
    if(broken != nullptr) { printf("\n   seed %u, step %u: %s\n", seed, step, broken); }
  }
  IS_TRUE(broken == nullptr);
  IS_TRUE(pairings > 600U);
  END_IT
}

int main() {
  SUITE("ESP-NOW pairing: any world");
  test_any_pairing();
  FINISH
}
