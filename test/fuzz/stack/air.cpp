// The air around the chip: an access point, a client and an ESP-NOW peer that do their cryptography
// right, and the fuzz input, a list of steps: frames raw, frames from a template with bytes
// changed, answers bent on their way, time, calls of the SDK, allocations and transmits that fail.
#include <Arduino.h>
#include <new>
#include <stdio.h>

#include "esp8266Espnow.hpp"
#include "esp8266PpTypes.hpp"
#include "esp8266Wpa.hpp"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaEapol.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266WpaSaeAuth.hpp"
#include "esp8266WpaSaeResponder.hpp"
#include "world.h"
extern "C" {
#include <espnow.h>
#include <simple_pair.h>
extern uint32_t delivered;
uint8_t* cnx_node_search(const uint8_t* address);
void cnx_csa_fn(void* candidate);
int32_t chm_check_same_channel();
void cnx_auth_timeout(void* arg);
uint32_t wDevKeyInterface(uint32_t entry);
extern ETSTimer* timer_list;
extern uint8_t g_ic[];
extern uint8_t pmc[];                             // nullOut, sleepNullOut and wakeNullOut from byte 54
void* eagle_lwip_getif(uint32_t index);
void* lwipAlloc(int32_t layer, uint16_t length, int32_t type) asm("pbuf_alloc");   // lwIP 2's headers rename the plain names
uint8_t lwipFree(void* p) asm("pbuf_free");
uint8_t* get_iav_key(const uint8_t* address, uint32_t index);
uint32_t simple_pair_get_state();
void* esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length);
void esf_buf_recycle(void* buffer, uint32_t type);
}
using namespace Esp8266Wpa;

namespace {
  using u8 = uint8_t;
  const u8 apMac[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 }, otherBssid[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x66 }, clientMac[6] = { 0x0a, 1, 2, 3, 4, 5 }, peerMac[6] = { 0x18, 0xfe, 0x34, 9, 8, 7 }, all[6] = { 255, 255, 255, 255, 255, 255 };
  const char ssid[] = "net", password[] = "password";
  constexpr u8 channelNumber = 6U;

  struct Frame {
    uint32_t n;
    u8 b[700];
  };
  struct Side {                                   // the far end of one link
    u8 akm;
    bool pmf, keyed, done;
    u8 pmk[32], aNonce[32], sNonce[32];
    Eapol::Ptk ptk;
    uint64_t replay, pn;
    u8 gtk[16], igtk[16];
    uint64_t ipn;
  };
  // Everything here is part of a snapshot, as the object lies between first.o and last.o.
  Side ap, client;
  u8 own[2][6];                                   // the chip's own addresses: station, soft AP
  Frame queue[24];
  uint32_t queueHead, queueCount;
  uint16_t sequence;
  u8 rssiByte;
  bool station, connected;                       // the scenario's side; events seen
  uint32_t disconnects, stationsLost;            // of the station; of the soft AP
  int32_t scenario;
  bool huntAndPeck;                               // the access point's SAE knows no hash-to-element
  bool answersQuery;                              // the far end answers an SA Query
  u8 commit[8 + 96], commitLength;                // the client's last SAE commit
  uint32_t espnowNumber;                          // the packet number of the peers' protected frames
  void* held[8];                                  // buffers a step keeps from the stack
  uint32_t heldBuffers;
  bool allocationsFail;                           // one may have, so a station may be told yes and get no place
  u8 welcomed[6];                                 // the station last told that it is authenticated
  bool sentFreely;                                // wifi_send_pkt_freedom() has sent bytes of any kind
  bool requireProtection;                         // of ESP-NOW's peers with a key
  bool pairProtected;                             // a frame under its key has been sent: a pairing may be past its plain steps
  bool peerProtected;                             // what has just been sent has an ESP-NOW peer's frame under its key
  bool peerForged;                                // or one that says so and is not
  struct {
    u8 kind, count;
    uint16_t at;
    u8 value;
  } bend;
  alignas(8) u8 responderMemory[sizeof(SaeResponder)], authMemory[sizeof(SaeAuth)];
  SaeResponder* responder;
  SaeAuth* auth;
  u8 pt[Sae::pointLength], huntedPwe[Sae::pointLength];
  uint32_t touched;
  u8 lastEapol[300];
  uint32_t lastEapolLength;

  [[noreturn]] void broken(const char* what) {
    fprintf(stderr, "INVARIANT %s\n", what);
    abort();
  }

  void touch(const void* p, size_t n) {
    for(size_t i = 0U; i < n; i++) { touched = touched * 31U + static_cast<const u8*>(p)[i]; }
  }

  struct In {
    const u8* p;
    size_t n;
    u8 byte() {
      if(n == 0U) { return 0U; }
      n--;
      return *p++;
    }
    u8 peek() const { return n == 0U ? 0U : *p; }
    size_t take(u8* to, size_t want) {
      if(want > n) { want = n; }
      if(want == 0U) { return 0U; }
      memcpy(to, p, want);
      p += want;
      n -= want;
      return want;
    }
  };

  // --- Building frames ---------------------------------------------------------------------------

  void add(Frame& f, const void* p, size_t n) {
    if(n == 0U || f.n + n > sizeof(f.b)) { return; }
    memcpy(f.b + f.n, p, n);
    f.n += n;
  }
  template<typename... T>
  void bytes(Frame& f, T... v) {
    const u8 b[] = { static_cast<u8>(v)... };
    add(f, b, sizeof(b));
  }
  void header(Frame& f, u8 fc0, u8 fc1, const u8* a1, const u8* a2, const u8* a3) {
    f.n = 0U;
    bytes(f, fc0, fc1, 0, 0);
    add(f, a1, 6);
    add(f, a2, 6);
    add(f, a3, 6);
    sequence = static_cast<uint16_t>(sequence + 16U);
    bytes(f, sequence, sequence >> 8U);
  }

  size_t rsnOf(const Side& s, u8* out) {
    Ie::RsnSelection sel;
    sel.akm = s.akm;
    sel.capabilities = s.pmf ? (s.akm == 8U && station ? 0xc0U : 0x80U) : 0U;
    size_t n = Ie::buildRsn(sel, out, 64U);
    if(s.akm == 8U && !(huntAndPeck && &s == &ap)) { n += Ie::buildRsnxH2e(out + n, 8U); }
    return n;
  }

  void capabilities(Frame& f, bool beacon, bool open = false) {
    bytes(f, 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24);
    if(beacon) { bytes(f, 3, 1, channelNumber); }
    bytes(f, 50, 4, 0x30, 0x48, 0x60, 0x6c);
    if(beacon && !open) {
      u8 rsn[80] = {};
      add(f, rsn, rsnOf(ap, rsn));
      bytes(f, 42, 1, 0);
    }
    const u8 zeros[24] = {};
    bytes(f, 45, 26, 0x2c, 0x01, 3, 0xff);
    add(f, zeros, 22);
    bytes(f, 61, 22, channelNumber);
    add(f, zeros, 21);
    bytes(f, 0xdd, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0);
  }

  // open: of another name and without security; other: under another BSSID, though the access point sent it.
  void beacon(Frame& f, bool probe, bool open = false, bool other = false) {
    header(f, probe ? 0x50 : 0x80, 0, probe ? own[0] : all, apMac, other ? otherBssid : apMac);
    const uint32_t t[2] = { worldNow(), 0U };
    add(f, t, 8);
    bytes(f, 100, 0, open ? 0x21 : 0x31, 0x04);
    bytes(f, 0, 3, 'n', 'e', open ? 'w' : 't');
    if(!probe) { bytes(f, 5, 4, 0, 1, 0, 0); }
    capabilities(f, true, open);
  }

  Frame* reserve() {
    if(queueCount == 24U) { return nullptr; }
    Frame* const f = &queue[(queueHead + queueCount) % 24U];
    queueCount++;
    f->n = 0U;
    return f;
  }

  // --- Sending to the chip --------------------------------------------------------------------------

  bool isEapol(const u8* f, size_t n) {
    if(n < 34U || (f[0] & 0x0cU) != 8U) { return false; }
    const size_t h = 24U + ((f[0] & 0x80U) != 0U ? 2U : 0U) + ((f[1] & 0x40U) != 0U ? 8U : 0U);
    return n >= h + 8U && f[h + 6U] == 0x88U && f[h + 7U] == 0x8eU;
  }

  // Whether an action frame is sealed under the key the chip holds for its sender in this slot, and
  // carries what that key is for.
  bool underPeerKey(const u8* frame, size_t n, uint32_t slot) {
    constexpr size_t keyOffset = 0xa0U, typeAt = 45U;
    if(frame[0] != 0xd0U || n <= typeAt + 8U || n > 600U || (frame[1] & 0x40U) == 0U || (frame[27] & 0xe0U) != 0xe0U) { return false; }
    const u8* const block = get_iav_key(frame + 10, slot);
    if(block == nullptr) { return false; }
    u8 open[600];
    memcpy(open, frame, n);
    uint64_t number = 0U;
    return Crypto::ccmpDecryptPeer(block + keyOffset, open, n, &number) && open[typeAt] == 4U + slot;
  }

  // filters: the MAC's filter bits when not zero; status: what it says of the frame.
  bool snifferOn = false;                         // it copies a fixed length out of the receive buffer
  bool openAccessPoint = false;                   // set so by a call: plain data is right then
  bool wasOpen = false;                           // it has been: what it sent then may still wait
  bool stationWasOpen = false;                    // the station has been set to join a network without a password
  uint32_t burst = 0U;                            // frames yet to arrive before the chip looks at any
  bool unseen = false;                            // some have, and it has not
  u8 modeInHandler = 0U;                          // the operating mode the next handler sets, and 4; + 8 it ends there

  // cppcheck-suppress constParameterPointer ; it points at a function
  bool timerRuns(ETSTimerFunc* fn) {
    const ETSTimer* t = timer_list;
    while(t != nullptr && t->timer_func != fn) { t = t->timer_next; }
    return t != nullptr;
  }

  // Whether the chip's soft AP has taken the client's message 4: the port of its node is open.
  bool clientAuthorized() {
    const bool up = *reinterpret_cast<u8* const*>(g_ic + 0x14) != nullptr;
    const u8* const node = !station && up ? cnx_node_search(clientMac) : nullptr;
    return node != nullptr && (node[8] & 1U) != 0U;
  }

  // Whether the station is associated, and not on its way to a new association.
  bool stationLinked() {
    constexpr uint32_t stateRun = 5U;
    const u8* const vif = *reinterpret_cast<u8* const*>(g_ic + 0x10);
    return vif != nullptr && *reinterpret_cast<const uint32_t*>(vif + 0x44) == stateRun && !timerRuns(cnx_auth_timeout);
  }

  bool send(const u8* frame, size_t n, u8 filters = 0U, u8 status = 0U) {
    u8 whole[1600];
    if(n > sizeof(whole) - 4U) { n = sizeof(whole) - 4U; }
    memcpy(whole, frame, n);
    memset(whole + n, 0xfc, 4U);                  // the FCS
    n += 4U;
    const uint32_t bits = filters != 0U ? static_cast<uint32_t>(filters & 15U) << 28U : worldFilterBits(whole, n);
    uint32_t rx[3] = { (rssiByte != 0U ? rssiByte : 45U) | ((n & 0xfffU) << 16U) | bits, 0U, status };
    if((frame[0] & 0x88U) == 0x88U && n > 200U) { // an HT frame has its length elsewhere
      rx[0] = (rx[0] & 0xf0000fffU) | 0x4000U;
      rx[1] = static_cast<uint32_t>(n) << 8U | 7U;
    }
    if(worldVerbose) { fprintf(stderr, "%u.%03u -> %02x%02x %zu bytes, to %02x..%02x from %02x..%02x, filters %x\n", worldNow() / 1000000U, worldNow() / 1000U % 1000U, frame[0], frame[1], n, n > 15U ? frame[4] : 0, n > 15U ? frame[9] : 0, n > 15U ? frame[10] : 0, n > 15U ? frame[15] : 0, bits >> 28U); }
    const uint32_t before = delivered, lost = disconnects, stations = stationsLost;
    const bool authorized = clientAuthorized();
    const bool linked = stationLinked();          // a new attempt has ended the link by itself
    if(!unseen) { peerProtected = peerForged = false; }
    if(n > 24U && frame[0] == 0xd0U && (frame[1] & 0x40U) != 0U) {
      const bool sealed = underPeerKey(frame, n - 4U, 0U);
      peerProtected = peerProtected || sealed;
      pairProtected = pairProtected || underPeerKey(frame, n - 4U, 1U);
      peerForged = !sealed && burst == 0U && !unseen && !ap.pmf && !client.pmf;   // a link's key covers such a frame too
    }
    memset(welcomed, 0, 6);                         // an answer the radio held back is not this frame's
    if(!worldReceive(reinterpret_cast<const u8*>(rx), whole, n, snifferOn)) { return false; }
    if(burst != 0U) {
      burst--;
      unseen = true;
      return true;
    }
    worldRun();
    if(unseen) {                                  // which of them did what cannot be told
      unseen = false;
      return true;
    }
    const bool data = (frame[0] & 0x0cU) == 8U, plain = (frame[1] & 0x40U) == 0U;
    if(data && delivered != before && (plain || status != 0U) && !(openAccessPoint && (!station || memcmp(frame + 4, own[1], 6) == 0))) { broken(plain ? "an unprotected data frame reached lwIP" : "a data frame the MAC rejected reached lwIP"); }
    if(station && ap.pmf && ap.done && linked && plain && (frame[0] == 0xc0U || frame[0] == 0xa0U) && disconnects != lost) { broken("an unprotected deauthentication ended a link with PMF"); }
    if(station && ap.pmf && ap.done && linked && (frame[0] == 0x80U || frame[0] == 0x50U) && disconnects != lost) { broken("a beacon ended a link with PMF"); }
    if(!station && client.pmf && client.done && authorized && plain && (frame[0] == 0xc0U || frame[0] == 0xa0U) && stationsLost != stations) { broken("an unprotected deauthentication ended a station's link with PMF"); }
    constexpr uint32_t pairDone = 6U, pairSendingKey = 11U, pairKeySent = 12U;   // esp8266EspnowSimplePair.cpp
    const uint32_t pair = simple_pair_get_state();
    if(!allocationsFail && welcomed[0] == 0x0aU && wifi_get_opmode() >= SOFTAP_MODE && cnx_node_search(welcomed) == nullptr) { broken("a station told that it is authenticated has no place"); }
    if(!pairProtected && (pair == pairDone || pair == pairSendingKey || pair == pairKeySent)) { broken("a plain frame passed for a pairing's protected step"); }
    return true;
  }

  void pump() {
    for(uint32_t steps = 0U; queueCount != 0U && steps < 40U; steps++) {
      static Frame f;
      f = queue[queueHead];
      queueHead = (queueHead + 1U) % 24U;
      queueCount--;
      if(bend.count != 0U && f.n != 0U) {
        bend.count--;
        const uint32_t at = bend.at % f.n;
        switch(bend.kind & 3U) {
          case 0U: f.b[at] ^= bend.value; break;
          case 1U: f.n = at < 10U ? 10U : at; break;
          case 2U: f.b[at] = bend.value; break;
          default:
            for(uint32_t i = 0U; i < bend.value && f.n < sizeof(f.b); i++) { f.b[f.n++] = static_cast<u8>(bend.at + i); }
            break;
        }
      }
      (void)send(f.b, f.n);
    }
    queueCount = 0U;
  }

  // --- The far end's key frames ------------------------------------------------------------------------

  void dataHeader(Frame& f, bool fromAp, bool protect, uint64_t& pn, const u8* to = nullptr) {
    if(fromAp) {
      header(f, 0x88, protect ? 0x42 : 0x02, to != nullptr ? to : own[0], apMac, apMac);
    } else {
      header(f, 0x88, protect ? 0x41 : 0x01, own[1], clientMac, to != nullptr ? to : own[1]);
    }
    bytes(f, 0, 0);
    if(protect) {
      pn++;
      bytes(f, pn, pn >> 8U, 0, 0x20, pn >> 16U, pn >> 24U, 0, 0);
    }
  }

  // An EAPOL-Key frame with a MIC that verifies.
  void key(Side& s, bool fromAp, uint16_t info, const u8* nonce, const u8* data, size_t n, bool wrap, bool mic, bool protect) {
    Frame* const f = reserve();
    if(f == nullptr) { return; }
    dataHeader(*f, fromAp, protect, s.pn);
    bytes(*f, 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e);
    const uint32_t at = f->n;
    u8 plain[320] = {}, wrapped[336] = {};
    if(n > 300U) { n = 300U; }
    if(n != 0U) { memcpy(plain, data, n); }
    if(wrap) {
      if(n % 8U != 0U || n < 16U) {
        plain[n++] = 0xdd;
        while(n % 8U != 0U || n < 16U) { plain[n++] = 0U; }
      }
      if(!Crypto::aesKeyWrap(s.ptk.kek, plain, n, wrapped)) { return; }
      n += 8U;
    } else {
      memcpy(wrapped, plain, sizeof(plain));
    }
    bytes(*f, 2, 3, (95U + n) >> 8U, 95U + n, 2, info >> 8U, info, 0, fromAp ? 16 : 0);
    for(int32_t i = 7; i >= 0; i--) { bytes(*f, s.replay >> (8 * i)); }
    add(*f, nonce, 32);
    const u8 zero[48] = {};
    add(*f, zero, 48);
    bytes(*f, n >> 8U, n);
    add(*f, wrapped, n);
    if(mic) { Eapol::writeMic(s.akm, s.ptk.kck, f->b + at, f->n - at); }
    if(protect) { add(*f, zero, 8); }
  }

  void groupKdes(Frame& kd, const Side& s) {
    bytes(kd, 0xdd, 22, 0, 0x0f, 0xac, 1, 1, 0);
    add(kd, s.gtk, 16);
    if(s.pmf) {
      bytes(kd, 0xdd, 28, 0, 0x0f, 0xac, 9, 4, 0, s.ipn, s.ipn >> 8U, 0, 0, 0, 0);
      add(kd, s.igtk, 16);
    }
  }

  uint16_t version(const Side& s) { return Eapol::descriptorVersion(s.akm); }
  void message1() {
    ap.replay++;
    for(u8& b : ap.aNonce) { b = static_cast<u8>(b + 17U); }
    key(ap, true, static_cast<uint16_t>(version(ap) | 0x88U), ap.aNonce, nullptr, 0, false, false, ap.done);
  }
  void message3() {
    static Frame kd;
    kd.n = 0U;
    u8 rsn[80] = {};
    add(kd, rsn, rsnOf(ap, rsn));
    groupKdes(kd, ap);
    ap.replay++;
    key(ap, true, static_cast<uint16_t>(version(ap) | 0x13c8U), ap.aNonce, kd.b, kd.n, true, true, false);
  }
  void groupMessage1() {
    static Frame kd;
    kd.n = 0U;
    for(u8& b : ap.gtk) { b = static_cast<u8>(b + 1U); }
    for(u8& b : ap.igtk) { b = static_cast<u8>(b + 1U); }
    groupKdes(kd, ap);
    kd.b[6] = static_cast<u8>(kd.b[6] ^ (ap.gtk[0] & 1U ? 3U : 0U));
    ap.replay++;
    const u8 none[32] = {};
    key(ap, true, static_cast<uint16_t>(version(ap) | 0x1380U), none, kd.b, kd.n, true, true, true);
  }

  // --- What the chip sends ---------------------------------------------------------------------------

  void answerAuth(const u8* a1, const u8* a2, const u8* body, size_t n, uint16_t sequenceNumber, uint16_t status) {
    Frame* const f = reserve();
    if(f == nullptr) { return; }
    header(*f, 0xb0, 0, a1, a2, a2 == apMac ? apMac : own[1]);
    if(body != nullptr) {
      add(*f, body, n);
    } else {
      bytes(*f, 0, 0, sequenceNumber, 0, status, status >> 8U);
    }
  }
  bool responderSend(void*, const u8* peer, const u8* body, size_t n) {
    answerAuth(peer, apMac, body, n, 0, 0);
    return true;
  }
  bool authSend(void*, const u8* body, size_t n) {
    if(huntAndPeck) {
      answerAuth(own[0], apMac, body, n, 0, 0);
      return true;
    }
    if(n >= 3U && body[2] == 1U && n <= sizeof(commit)) {
      memcpy(commit, body, n);
      commitLength = static_cast<u8>(n);
    }
    answerAuth(own[1], clientMac, body, n, 0, 0);
    return true;
  }
  void randomFill(u8* out, size_t n) {
    for(size_t i = 0U; i < n; i++) { out[i] = static_cast<u8>(fuzzRandom() >> 9U); }
  }

  void associate(u8 subtype = 0U) {
    Frame* const f = reserve();
    if(f == nullptr) { return; }
    header(*f, subtype, 0, own[1], clientMac, own[1]);
    bytes(*f, 0x31, 4, 3, 0);
    if(subtype == 0x20U) { add(*f, own[1], 6); }
    bytes(*f, 0, 5, 's', 'o', 'f', 't', 'a');
    capabilities(*f, false);
    u8 rsn[80] = {};
    add(*f, rsn, rsnOf(client, rsn));
  }
  void authenticate() {
    client.done = client.keyed = false;
    if(client.akm == 8U) {
      u8 pwe[Sae::pointLength];
      if(Sae::derivePweFromPt(pt, own[1], clientMac, pwe)) { (void)auth->start(pwe, true); }
    } else {
      answerAuth(own[1], clientMac, nullptr, 0, 1, 0);
    }
  }

  void eapolFromStation(const u8* e, size_t n) {  // the access point's side
    if(n < 99U) { return; }
    const uint16_t info = static_cast<uint16_t>((e[5] << 8U) | e[6]);
    if((info & 0x0108U) != 0x0108U) { return; }
    if((info & 0x0200U) != 0U) {                  // message 4
      ap.done = true;
      return;
    }
    memcpy(ap.sNonce, e + 17, 32);
    Eapol::derivePtk(ap.akm, ap.pmk, own[0], apMac, ap.sNonce, ap.aNonce, ap.ptk);
    if(!Eapol::micMatches(ap.akm, ap.ptk.kck, const_cast<u8*>(e), n)) { return; }
    ap.keyed = true;
    message3();
  }
  void eapolFromAccessPoint(const u8* e, size_t n) {   // the client's side
    if(n < 99U) { return; }
    const uint16_t info = static_cast<uint16_t>((e[5] << 8U) | e[6]);
    memcpy(&client.replay, e + 9, 8);
    client.replay = __builtin_bswap64(client.replay);
    const u8 none[32] = {};
    if((info & 0x0108U) == 0x0008U) {             // message 1
      memcpy(client.aNonce, e + 17, 32);
      randomFill(client.sNonce, 32);
      Eapol::derivePtk(client.akm, client.pmk, own[1], clientMac, client.aNonce, client.sNonce, client.ptk);
      client.keyed = true;
      u8 rsn[80] = {};
      const size_t m = rsnOf(client, rsn);
      key(client, false, static_cast<uint16_t>(version(client) | 0x108U), client.sNonce, rsn, m, false, true, false);
    } else if((info & 0x0108U) == 0x0108U) {      // message 3
      key(client, false, static_cast<uint16_t>(version(client) | 0x308U), none, nullptr, 0, false, true, false);
      client.done = true;
      client.pn = 0U;
    } else if((info & 0x0100U) != 0U) {           // group message 1
      key(client, false, static_cast<uint16_t>(version(client) | 0x300U), none, nullptr, 0, false, true, true);
    }
  }

  // What an application's handler may do: sets the operating mode and sets it back, so that the
  // interfaces go and come with frames on their way to lwIP and to the air. Or it thinks again.
  void changeMode() {
    if(modeInHandler == 0U) { return; }
    const u8 mode = modeInHandler & 3U, before = wifi_get_opmode();
    const bool again = (modeInHandler & 8U) != 0U;
    modeInHandler = 0U;
    (void)wifi_set_opmode_current(mode);
    (void)wifi_set_opmode_current(before);
    if(again) { (void)wifi_set_opmode_current(mode); }
  }

  void eventSeen(System_Event_t* e) {
    touch(e, 44);
    if(worldVerbose) { fprintf(stderr, "event %u\n", e->event); }
    if(e->event == EVENT_STAMODE_DISCONNECTED) {
      disconnects++;
      connected = false;
      if(worldVerbose) { fprintf(stderr, "  reason %u\n", e->event_info.disconnected.reason); }
    }
    if(e->event == EVENT_STAMODE_CONNECTED) { connected = true; }
    if(e->event == EVENT_SOFTAPMODE_STADISCONNECTED) { stationsLost++; }
    changeMode();
  }
  void scanSeen(void* list, STATUS status) {
    uint32_t n = 0U;
    for(bss_info* b = static_cast<bss_info*>(list); status == OK && b != nullptr; b = STAILQ_NEXT(b, next)) {
      touch(b->ssid, sizeof(b->ssid));
      touch(b->bssid, 6);
      n++;
    }
    if(worldVerbose) { fprintf(stderr, "scan done: %u found\n", n); }
  }
  void espnowReceived(u8* mac, u8* data, u8 n) {
    touch(mac, 6);
    touch(data, n);
    if(worldVerbose) { fprintf(stderr, "esp-now: %u bytes\n", n); }
    if(requireProtection && !peerProtected && get_iav_key(mac, 0U) != nullptr) { broken("a plain ESP-NOW frame passed for a protected one"); }
    if(peerForged && !peerProtected) { broken("an ESP-NOW frame passed as protected under no key"); }
    changeMode();
  }
  void espnowSent(u8* mac, u8 status) {
    touch(mac, 6);
    touch(&status, 1);
  }
  void sniffed(u8* data, uint16_t n) { touch(data, n); }
  void pairStatus(u8* mac, u8 status) {
    if(mac != nullptr) { touch(mac, 6); }
    touch(&status, 1);
  }

  // --- The steps of an input ----------------------------------------------------------------------------

  const u8* address(u8 which) {
    static u8 other[6];
    switch(which % 8U) {
      case 0U: return station ? own[0] : own[1];
      case 1U: return all;
      case 2U: return apMac;
      case 3U: return clientMac;
      case 4U: return peerMac;
      case 5U: return own[1];
      case 6U: return own[0];
      default:
        memset(other, which, 6);
        other[0] = static_cast<u8>(which & 0xfcU);
        return other;
    }
  }

  void changes(In& in, Frame& f, uint32_t from) {
    const u8 what = in.byte();
    for(uint32_t i = 0U; i < (what & 3U); i++) {
      const uint32_t at = in.byte() + ((what & 4U) != 0U ? 200U : 0U);
      const u8 v = in.byte();
      if(from + at < f.n) { f.b[from + at] = v; }
    }
    if((what & 8U) != 0U) {                       // bytes in the middle
      u8 more[64] = {};
      const uint32_t at = from + in.byte();
      const size_t m = in.take(more, in.byte() % 64U);
      if(at <= f.n && f.n + m <= sizeof(f.b)) {
        memmove(f.b + at + m, f.b + at, f.n - at);
        memcpy(f.b + at, more, m);
        f.n += m;
      }
    }
    if((what & 16U) != 0U) {                      // and at the end
      u8 more[255] = {};
      add(f, more, in.take(more, in.byte()));
    }
    if((what & 32U) != 0U) {
      const uint32_t n = in.byte() * 2U;
      if(n < f.n) { f.n = n < 10U ? 10U : n; }
    }
  }

  void call(In& in) {
    const u8 which = in.byte(), a = in.byte();
    switch(which % 32U) {
      case 0U: (void)wifi_station_disconnect(); break;
      case 1U: (void)wifi_station_connect(); break;
      case 2U: {
        scan_config c = {};
        u8 name[33] = "net", mac[6];
        memcpy(mac, apMac, 6);
        c.ssid = (a & 1U) != 0U ? name : nullptr;
        c.bssid = (a & 2U) != 0U ? mac : nullptr;
        c.channel = (a & 4U) != 0U ? channelNumber : 0U;
        c.show_hidden = (a >> 3U) & 1U;
        c.scan_type = (a & 16U) != 0U ? WIFI_SCAN_TYPE_PASSIVE : WIFI_SCAN_TYPE_ACTIVE;
        (void)wifi_station_scan(&c, scanSeen);
        break;
      }
      case 3U: (void)wifi_set_opmode_current(a & 3U); break;
      case 4U: (void)wifi_set_channel(a % 16U); break;
      case 5U:
        for(station_info* i = wifi_softap_get_station_info(); i != nullptr; i = STAILQ_NEXT(i, next)) { touch(i->bssid, 6); }
        wifi_softap_free_station_info();
        break;
      case 6U: (void)wifi_set_sleep_type(static_cast<sleep_type_t>(a % 3U)); break;
      case 7U: {
        u8 data[250], mac[6];
        memcpy(mac, address(in.byte()), 6);
        (void)esp_now_send((a & 1U) != 0U ? mac : nullptr, data, static_cast<int>(in.take(data, a % 251U)));
        break;
      }
      case 8U: {
        u8 data[300];
        const size_t n = in.take(data, a);
        sentFreely = true;
        (void)wifi_send_pkt_freedom(data, static_cast<int>(n), (a & 1U) != 0U);
        break;
      }
      case 9U:
      case 10U:
      case 11U:
      case 12U: {                                 // a packet from lwIP
        void* const netif = eagle_lwip_getif(which & 1U);
        const uint16_t n = static_cast<uint16_t>(34U + a * 5U);
        u8* const p = netif != nullptr ? static_cast<u8*>(lwipAlloc(2, n, 0)) : nullptr;
        if(p == nullptr) { break; }
        u8* const payload = *reinterpret_cast<u8**>(p + 4);
        memset(payload, 0, n);
        memcpy(payload, address(in.byte()), 6);
        memcpy(payload + 6, own[which & 1U], 6);
        payload[12] = 8U;
        payload[14] = 0x45U;
        payload[15] = in.byte();                  // the TOS picks the access category
        using Output = int32_t (*)(void*, void*);
        (void)(*reinterpret_cast<Output*>(static_cast<u8*>(netif) + 0x18))(netif, p);
        lwipFree(p);
        break;
      }
      case 13U: {
        softap_config c = {};
        memcpy(c.ssid, "softap", 6);
        memcpy(c.password, password, 8);
        c.ssid_len = static_cast<u8>(5U + (a & 1U));
        c.channel = static_cast<u8>(1U + (a >> 4U) % 13U);
        c.authmode = (a & 2U) != 0U ? AUTH_WPA2_PSK : AUTH_OPEN;
        c.ssid_hidden = (a >> 2U) & 1U;
        c.max_connection = (a >> 3U) % 9U;
        c.beacon_interval = 100U;
        if(wifi_softap_set_config_current(&c)) { wasOpen |= openAccessPoint = c.authmode == AUTH_OPEN; }
        break;
      }
      case 14U: {
        station_config c = {};
        memcpy(c.ssid, (a & 1U) != 0U ? "net" : "other", (a & 1U) != 0U ? 3U : 5U);
        memcpy(c.password, password, (a & 2U) != 0U ? 8U : 0U);
        c.bssid_set = (a >> 2U) & 1U;
        memcpy(c.bssid, apMac, 6);
        if(wifi_station_set_config_current(&c)) { stationWasOpen |= c.password[0] == 0U; }
        break;
      }
      case 15U: touched += static_cast<uint32_t>(wifi_station_get_rssi()); break;
      case 16U: {
        u8 mac[6], k[16];
        memcpy(mac, address(in.byte()), 6);
        memset(k, a, 16);
        (void)esp_now_add_peer(mac, a & 3U, a >> 4U, (a & 4U) != 0U ? k : nullptr, 16);
        break;
      }
      case 17U: {
        u8 mac[6];
        memcpy(mac, address(a), 6);
        (void)esp_now_del_peer(mac);
        break;
      }
      case 18U:
        if((a & 1U) != 0U) {
          (void)esp_now_deinit();
        } else {
          (void)esp_now_init();
          (void)esp_now_register_recv_cb(espnowReceived);
          (void)esp_now_register_send_cb(espnowSent);
        }
        break;
      case 19U:
        (void)simple_pair_init();
        (void)register_simple_pair_status_cb(pairStatus);
        break;
      case 20U: (void)simple_pair_ap_enter_announce_mode(); break;
      case 21U: (void)simple_pair_sta_enter_scan_mode(); break;
      case 22U: (void)simple_pair_sta_start_negotiate(); break;
      case 23U: (void)simple_pair_ap_start_negotiate(); break;
      case 24U: simple_pair_deinit(); break;
      case 25U: {
        u8 mac[6], k[16], x[16];
        memcpy(mac, address(a), 6);
        memset(k, 1, 16);
        memset(x, 2, 16);
        (void)simple_pair_set_peer_ref(mac, k, x);
        break;
      }
      case 26U: {
        wifi_country_t c = { { 'H', 'U', 0 }, 1, static_cast<u8>(1U + a % 13U), static_cast<u8>((a & 128U) != 0U ? WIFI_COUNTRY_POLICY_AUTO : WIFI_COUNTRY_POLICY_MANUAL) };
        (void)wifi_set_country(&c);
        break;
      }
      case 27U: {
        u8 oui[3] = { 1, 2, 3 }, ie[100];
        const size_t n = in.take(ie, a % 100U);
        (void)wifi_set_user_ie((a & 128U) == 0U, oui, 4, ie, static_cast<u8>(n));
        break;
      }
      case 28U: (void)wifi_set_phy_mode(static_cast<phy_mode_t>(1U + a % 3U)); break;
      case 29U:
        touched += wifi_station_get_connect_status();
        if((a & 192U) != 0U) {
          wifi_set_promiscuous_rx_cb(sniffed);
          wifi_promiscuous_enable(a & 1U);
          snifferOn = (a & 1U) != 0U;
          if((a & 2U) != 0U) { (void)wifi_promiscuous_set_mac(apMac); }
        }
        break;
      case 30U: (void)wifi_station_set_reconnect_policy((a & 1U) != 0U); break;
      default: {
        station_config c[5];
        if((a & 128U) != 0U) {
          requireProtection = (a & 64U) != 0U;
          Espnow::requireProtection(requireProtection);
        }
        touched += wifi_station_get_ap_info(c);
        break;
      }
    }
    worldRun();
  }

  void settle(uint32_t ms) {
    for(uint32_t t = 0U; t < ms; t += 50U) {
      if(station && t % 100U == 0U) {
        static Frame f;
        beacon(f, false);
        (void)send(f.b, f.n);
      }
      pump();
      worldAdvance(50000U);
      pump();
    }
  }

  // Steps for the scenarios from firstWithMore on: a byte at the end of the range starts them, which
  // the inputs kept from the earlier scenarios already use for others.
  constexpr int32_t firstWithMore = 6;
  constexpr u8 moreSteps = 240U;

  void espnowCall(In& in) {
    const u8 which = in.byte(), a = in.byte();
    u8 mac[6], k[16], length = 0U, count = 0U;
    memcpy(mac, address(in.byte()), 6);
    memset(k, a, 16);
    switch(which % 16U) {
      case 0U: touched += static_cast<uint32_t>(esp_now_set_self_role(a % 5U)); break;
      case 1U: touched += static_cast<uint32_t>(esp_now_get_self_role()); break;
      case 2U: touched += static_cast<uint32_t>(esp_now_set_peer_role(mac, a % 5U)); break;
      case 3U: touched += static_cast<uint32_t>(esp_now_get_peer_role(mac)); break;
      case 4U: touched += static_cast<uint32_t>(esp_now_set_peer_channel(mac, a % 16U)); break;
      case 5U: touched += static_cast<uint32_t>(esp_now_get_peer_channel(mac)); break;
      case 6U: touched += static_cast<uint32_t>(esp_now_set_peer_key(mac, (a & 1U) != 0U ? k : nullptr, 16)); break;
      case 7U:
        if(esp_now_get_peer_key(mac, k, &length) == 0) { touch(k, length); }
        break;
      case 8U:
        for(const u8* peer = esp_now_fetch_peer(true); peer != nullptr; peer = esp_now_fetch_peer(false)) { touch(peer, 6); }
        break;
      case 9U: touched += static_cast<uint32_t>(esp_now_is_peer_exist(mac)); break;
      case 10U:
        if(esp_now_get_cnt_info(&length, &count) == 0) { touched += length + count; }
        break;
      case 11U: touched += static_cast<uint32_t>(esp_now_set_kok(k, 16)); break;
      case 12U: (void)esp_now_unregister_recv_cb(); break;
      case 13U: (void)esp_now_unregister_send_cb(); break;
      case 14U: (void)simple_pair_ap_refuse_negotiate(); break;
      default: {
        u8 lasting[16];
        if(simple_pair_get_peer_ref(mac, k, lasting) == 0) {
          touch(mac, 6);
          touch(k, 16);
          touch(lasting, 16);
        }
        (void)simple_pair_state_reset();
        break;
      }
    }
    worldRun();
  }

  void moreStep(In& in) {
    static Frame f;
    const u8 which = in.byte(), a = in.byte();
    if(which >= 252U) {                           // the next frames arrive together
      burst = 1U + a % 4U;
      return;
    }
    if(which >= 248U) {                           // the next handler sets the operating mode
      modeInHandler = static_cast<u8>(4U | (a & 3U) | ((a & 4U) << 1U));
      return;
    }
    switch(which % 12U) {
      case 0U:                                    // a PS-Poll: a header of 16 bytes
        f.n = 0U;
        bytes(f, 0xa4, 0x10, 1U + (a & 7U), 0xc0);
        add(f, own[1], 6);
        add(f, address((a & 0x80U) != 0U ? a : 3U), 6);
        (void)send(f.b, f.n);
        break;
      case 1U:                                    // the client goes to sleep or wakes up
        header(f, (a & 2U) != 0U ? 0xc8 : 0x48, (a & 1U) != 0U ? 0x11 : 0x01, own[1], clientMac, own[1]);
        if((a & 2U) != 0U) { bytes(f, a >> 4U, 0); }
        (void)send(f.b, f.n);
        break;
      case 2U: {                                  // an association refused, for a while or for good
        header(f, (a & 1U) != 0U ? 0x30 : 0x10, 0, own[0], apMac, apMac);
        bytes(f, 0x31, 4, (a & 2U) != 0U ? in.byte() : 30, 0, 0, 0, 56, 5, 3, in.byte(), in.byte() & 31U, 0, 0);
        (void)send(f.b, f.n);
        break;
      }
      case 3U:                                    // an unprotected goodbye
        header(f, (a & 1U) != 0U ? 0xc0 : 0xa0, 0, station ? own[0] : own[1], station ? apMac : clientMac, station ? apMac : own[1]);
        bytes(f, (a & 2U) != 0U ? a >> 2U : 6U + ((a >> 2U) & 1U), 0);
        (void)send(f.b, f.n);
        break;
      case 4U: answersQuery = (a & 1U) != 0U; break;
      case 5U:                                    // the same commit from other stations
        for(u8 n = 0U; n < 1U + a % 8U; n++) {    // or, without one, open authentications
          const u8 mac[6] = { 0x0a, 9, 9, 9, a, n };
          answerAuth(own[1], mac, commitLength != 0U ? commit : nullptr, commitLength, 1, 0);
        }
        break;
      case 6U:                                    // past the group rekey's minute
        if(station) {
          settle(1000U + a * 20U);
        } else {
          worldAdvance(60000000U + a * 10000U);
        }
        break;
      case 7U:
        if(!station || scenario == 8) {
          if((a & 1U) != 0U && client.done) {
            associate((a & 2U) != 0U ? 0x20U : 0U);
          } else {
            authenticate();
          }
        }
        break;
      case 8U:
      case 9U: espnowCall(in); break;
      case 10U:                                   // the access point changes its channel
        beacon(f, false);
        bytes(f, 37, 3, a >> 7U, a & 15U, (a >> 4U) & 7U);
        (void)send(f.b, f.n);
        break;
      default: {                                  // a WPA network's beacon
        const u8 t[8] = {};
        header(f, 0x80, 0, all, address(a), address(a));
        add(f, t, 8);
        bytes(f, 100, 0, 0x31, 4, 0, 3, 'n', 'e', 't', 1, 4, 0x82, 0x84, 0x8b, 0x96, 3, 1, channelNumber);
        bytes(f, 0xdd, 22, 0, 0x50, 0xf2, 1, 1, 0, 0, 0x50, 0xf2, 2, 1, 0, 0, 0x50, 0xf2, 2, 1, 0, 0, 0x50, 0xf2, 2);
        changes(in, f, 42U);
        (void)send(f.b, f.n);
        break;
      }
    }
  }

  // Keeps `count` of the pool's buffers for frames up to 64 bytes from the stack, which has eight.
  void holdSmallBuffers(uint32_t count) {
    constexpr uint32_t typeSmall = 5U;
    while(heldBuffers != 0U) { esf_buf_recycle(held[--heldBuffers], typeSmall); }
    while(heldBuffers < count) {
      void* const buffer = esf_buf_alloc(nullptr, typeSmall, 0U);
      if(buffer == nullptr) { return; }
      held[heldBuffers++] = buffer;
    }
  }

  void step(In& in) {
    static Frame f;
    const u8 op = in.byte();
    if(scenario >= firstWithMore && op >= moreSteps) {
      moreStep(in);
      pump();
      return;
    }
    if(op == 236U) {                              // from now on interrupts do not wait for a task's end
      worldPreempt(1U + in.byte());
      return;
    }
    Side& s = station ? ap : client;
    switch(op % 20U) {
      case 0U: {                                  // a management frame of any kind and body
        static const u8 subtypes[16] = { 0x00, 0x10, 0x20, 0x30, 0x40, 0x50, 0x80, 0xa0, 0xb0, 0xc0, 0xd0, 0xe0, 0x90, 0x60, 0x70, 0xf0 };
        const u8 kind = in.byte(), who = in.byte();
        header(f, subtypes[kind & 15U], (kind & 0x40U) != 0U ? 0x40 : ((kind & 0x80U) != 0U ? 0x08 : 0), address(who & 7U), address((who >> 3U) & 7U), address(station ? 2U : 5U));
        if((who & 0xc0U) == 0xc0U) { memcpy(f.b + 16, address(in.byte()), 6); }
        u8 body[512] = {};
        const size_t n = in.take(body, in.byte() * ((kind & 0x20U) != 0U ? 2U : 1U));
        add(f, body, n);
        (void)send(f.b, f.n, (kind & 0x10U) != 0U ? in.byte() : 0U);
        break;
      }
      case 1U: {                                  // a data frame, hardware-decrypted or not
        const u8 kind = in.byte(), who = in.byte();
        header(f, (kind & 1U) != 0U ? 0x88 : ((kind & 2U) != 0U ? 0x48 : 0x08), 0, address(who & 7U), address((who >> 3U) & 7U), address(in.byte()));
        f.b[1] = static_cast<u8>((station ? 2U : 1U) | (kind & 0x40U) | ((kind & 0x20U) != 0U ? 4U : 0U) | ((kind & 0x80U) != 0U ? 8U : 0U));
        if((kind & 4U) != 0U) { f.b[1] |= 3U; }
        if((kind & 8U) != 0U) { f.b[22] = static_cast<u8>(f.b[22] | (in.byte() & 15U)); }
        u8 body[600] = {};
        const size_t n = in.take(body, in.byte() * 2U);
        add(f, body, n);
        (void)send(f.b, f.n, 0U, (kind & 0x10U) != 0U ? in.byte() : 0U);
        break;
      }
      case 2U:                                    // a beacon or probe response with changes
        beacon(f, (op & 128U) != 0U, (in.peek() & 64U) != 0U, (in.peek() & 128U) != 0U);
        changes(in, f, 24U);
        (void)send(f.b, f.n);
        break;
      case 3U:
        bend = { in.byte(), static_cast<u8>(1U + in.byte() % 4U), static_cast<uint16_t>(in.byte() * 2U + (op >> 7U)), in.byte() };
        break;
      case 4U:
      case 5U: {
        const u8 t = in.byte();
        worldAdvance(t < 128U ? t * 1000U : (t - 127U) * 50000U);
        break;
      }
      case 6U:                                    // time with beacons
        for(u8 n = static_cast<u8>(1U + in.byte() % 32U); n != 0U; n--) {
          beacon(f, false);
          (void)send(f.b, f.n);
          worldAdvance(102400U);
          pump();
        }
        break;
      case 7U:
      case 8U: {
        worldInterruptible(true);
        call(in);
        worldInterruptible(false);
        break;
      }
      case 9U: {                                  // a key frame that verifies, with any content
        const uint16_t info = static_cast<uint16_t>(in.byte() | (in.byte() << 8U));
        const u8 how = in.byte();
        static Frame kd;
        kd.n = 0U;
        if((how & 1U) != 0U) {
          u8 rsn[80] = {};
          add(kd, rsn, rsnOf(s, rsn));
        }
        if((how & 2U) != 0U) { groupKdes(kd, s); }
        u8 more[255] = {};
        add(kd, more, in.take(more, in.byte()));
        if((how & 4U) != 0U) { s.replay++; }
        if((how & 8U) != 0U) { message1(); }
        if(s.keyed || !((how & 16U) != 0U)) { key(s, station, info, station ? s.aNonce : s.sNonce, kd.b, kd.n, (how & 16U) != 0U, s.keyed, (how & 32U) != 0U); }
        break;
      }
      case 10U: {                                 // a protected management frame that verifies
        if(!s.keyed) { break; }
        static const u8 subtypes[4] = { 0xd0, 0xc0, 0xa0, 0xd0 };
        const u8 kind = in.byte();
        const bool group = (kind & 4U) != 0U && station;
        header(f, subtypes[kind & 3U], 0, group ? all : (station ? own[0] : own[1]), station ? apMac : clientMac, station ? apMac : own[1]);
        u8 body[256] = {};
        add(f, body, in.take(body, in.byte()));
        if(f.n + 24U > sizeof(f.b)) { break; }
        if(group) {
          f.n = Crypto::bipProtect(s.igtk, 4U, ++s.ipn, f.b, f.n);
        } else {
          f.n = Crypto::ccmpProtectManagement(s.ptk.tk, ++s.pn, 0U, f.b, f.n);
        }
        if(f.n >= 10U) { (void)send(f.b, f.n); }
        break;
      }
      case 11U: {                                 // a data frame the hardware has verified
        if(!s.done) { break; }
        const u8 kind = in.byte();
        const u8* to = (kind & 1U) != 0U ? all : nullptr;
        if((kind & 32U) != 0U && !station) { to = address(in.byte()); }   // passed on by the access point
        dataHeader(f, station, true, s.pn, to);
        if((kind & 1U) != 0U && station) { f.b[29] = 0x60U; }
        if((kind & 2U) != 0U) { f.b[24] = in.byte(); }
        if((kind & 4U) == 0U) { bytes(f, 0xaa, 0xaa, 3, 0, 0, 0, 8, (kind & 8U) != 0U ? 6 : 0); }
        u8 body[512] = {};
        add(f, body, in.take(body, in.byte() * 2U));
        if((kind & 16U) == 0U) { bytes(f, 0, 0, 0, 0, 0, 0, 0, 0); }
        (void)send(f.b, f.n);
        break;
      }
      case 12U:
        allocationsFail = true;
        if(op < 128U) {
          worldFailAlloc(1 + in.byte() % 32);
        } else {
          holdSmallBuffers(in.byte() % 9U);
        }
        break;
      case 13U: worldTxResult(in.byte() % 5U, static_cast<u8>(1U + in.byte() % 40U)); break;
      case 14U: {                                 // an ESP-NOW or pairing frame
        const u8 kind = in.byte();
        const bool isProtected = (kind & 64U) != 0U;   // under the key the stack holds for the peer, if any
        const u8* const encryptedPeer = (kind & 2U) != 0U ? peerMac : clientMac;
        header(f, 0xd0, isProtected ? 0x40 : 0, (kind & 1U) != 0U ? all : own[station ? 0 : 1], isProtected ? encryptedPeer : ((kind & 2U) != 0U ? apMac : peerMac), (kind & 4U) != 0U ? apMac : all);
        const bool forged = op == 234U;           // says it is protected, and has nobody's key
        if(isProtected) {
          espnowNumber++;
          bytes(f, espnowNumber, espnowNumber >> 8U, 0, forged ? in.byte() | 0x20U : 0xe0, espnowNumber >> 16U, 0, 0, 0);
        }
        bytes(f, 127, 0x18, 0xfe, 0x34, in.byte(), 1, 2, 3);
        u8 body[255] = {};
        const size_t n = in.take(body, in.byte());
        bytes(f, 0xdd, (kind & 8U) != 0U ? in.byte() : 5U + n, 0x18, 0xfe, 0x34, (kind & 16U) != 0U ? in.byte() : 4, 1);
        add(f, body, n);
        if(isProtected && !forged) {
          constexpr uint32_t keyOffset = 0xa0U;
          const bool pairs = f.n > 45U && f.b[45] == 5U, crossed = op == 194U;   // under the other one's key
          const u8* const block = get_iav_key(encryptedPeer, pairs != crossed ? 1U : 0U);
          if(block != nullptr && f.n + 8U <= sizeof(f.b)) { f.n = Crypto::ccmpEncryptPeer(block + keyOffset, f.b, f.n); }
        }
        if((kind & 32U) != 0U) { changes(in, f, 24U); }
        (void)send(f.b, f.n);
        break;
      }
      case 15U:
        if(station) {
          if((op & 32U) != 0U || !ap.keyed) {
            message1();
          } else {
            groupMessage1();
          }
        } else if((op & 64U) != 0U) {
          client.akm = (op & 128U) != 0U ? 8U : 2U;
          client.pmf = client.akm == 8U;
          authenticate();
        } else {
          associate((op & 32U) != 0U ? 0x20U : 0U);
        }
        break;
      case 16U: rssiByte = in.byte(); break;
      case 17U: {                                 // any bytes at all, any filter
        u8 raw[400] = {};
        const u8 filters = in.byte(), status = in.byte();
        const size_t n = in.take(raw, in.byte());
        if(n >= 2U) { (void)send(raw, n, filters, status); }
        break;
      }
      case 18U: {                                 // the last answer again, changed
        if(lastEapolLength == 0U) { break; }
        f.n = 0U;
        dataHeader(f, station, false, s.pn);
        bytes(f, 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e);
        const uint32_t at = f.n;
        add(f, lastEapol, lastEapolLength);
        changes(in, f, at);
        (void)send(f.b, f.n);
        break;
      }
      default: {                                  // the same frame twice in the receive chain
        beacon(f, true);
        for(u8 n = static_cast<u8>(in.byte() % 8U); n != 0U; n--) { (void)send(f.b, f.n); }
        break;
      }
    }
    pump();
  }

  void startStation(u8 akm) {
    station = true;
    wasOpen = openAccessPoint = true;             // the chip's own one, as long as nobody configures it
    ap.akm = akm;
    ap.pmf = akm == 8U;
    Crypto::pbkdf2Sha1(reinterpret_cast<const u8*>(password), 8, reinterpret_cast<const u8*>(ssid), 3, ap.pmk);
    (void)wifi_set_opmode_current(STATION_MODE);
    worldRun();
    station_config c = {};
    memcpy(c.ssid, ssid, 3);
    memcpy(c.password, password, 8);
    (void)wifi_station_set_config_current(&c);
    (void)wifi_station_connect();
    worldRun();
  }

  void startAccessPoint(u8 akm, bool beside) {
    station = beside;
    wasOpen = openAccessPoint = false;
    client.akm = akm;
    client.pmf = akm == 8U;
    Crypto::pbkdf2Sha1(reinterpret_cast<const u8*>(password), 8, reinterpret_cast<const u8*>("softa"), 5, client.pmk);
    SoftApSettings wanted;
    wanted.sae = true;
    if(scenario >= firstWithMore) { wanted.groupRekeyMinutes = 1U; }
    enableSoftApAuthenticator(wanted);
    (void)wifi_set_opmode_current(beside ? STATIONAP_MODE : SOFTAP_MODE);
    worldRun();
    softap_config c = {};
    memcpy(c.ssid, "softa", 5);
    memcpy(c.password, password, 8);
    c.ssid_len = 5U;
    c.channel = channelNumber;
    c.authmode = AUTH_WPA2_PSK;
    c.max_connection = 4U;
    c.beacon_interval = 100U;
    (void)wifi_softap_set_config_current(&c);
    worldRun();
    settle(500U);
    authenticate();
    settle(3000U);
  }
}   // namespace

namespace {
  // The far end's answer to an SA Query the chip has sent under the link's key.
  void answerQuery(const uint8_t* f, size_t n, bool toClient) {
    static Frame g;
    Side& s = toClient ? client : ap;
    if(!s.keyed || !s.pmf || n > sizeof(g.b)) { return; }
    memcpy(g.b, f, n);
    uint64_t pn = 0U;
    const size_t m = Crypto::ccmpUnprotectManagement(s.ptk.tk, g.b, n, &pn);
    if(m < 28U || g.b[24] != 8U || g.b[25] != 0U) { return; }
    const u8 id[2] = { g.b[26], g.b[27] };
    Frame* const r = reserve();
    if(r == nullptr) { return; }
    header(*r, 0xd0, 0, f + 10, f + 4, f + 16);
    bytes(*r, 8, 1, id[0], id[1]);
    r->n = Crypto::ccmpProtectManagement(s.ptk.tk, ++s.pn, 0U, r->b, r->n);
  }
}   // namespace

namespace {
  // Whether the station passes for connected to a network with a password before a handshake.
  bool linkUpEarly() {
    const uint8_t* const vif = *reinterpret_cast<uint8_t* const*>(g_ic + 0x10);
    const uint8_t* const node = vif == nullptr ? nullptr : *reinterpret_cast<uint8_t* const*>(vif + 0x90);
    return !stationWasOpen && node != nullptr && (*reinterpret_cast<const uint32_t*>(node + 8) & 1U) != 0U && !Esp8266Wpa::status().completed;
  }
}   // namespace

void onAir(const uint8_t* f, size_t n, const EsfBuf* buffer) {
  touch(f, n);
  if(linkUpEarly()) { broken("a protected network's link up without a handshake"); }
  if(n > 36U && f[0] == 0xd0U && (f[1] & 0x40U) != 0U && memcmp(f + 32, "\x7f\x18\xfe\x34", 4) == 0) {   // readable so far: the MAC is to encrypt it
    const uint32_t control = **reinterpret_cast<uint32_t* const*>(reinterpret_cast<const u8*>(buffer) + 0x24);
    const uint32_t interfaceCrypto = REG((control & 2U) != 0U ? 0x50f20804U : 0x50f20800U);
    if((control & 0x40U) == 0U || (interfaceCrypto & 1U) == 0U) { broken("a peer's protected frame left readable"); }
    const uint32_t key = (*reinterpret_cast<uint32_t* const*>(reinterpret_cast<const u8*>(buffer) + 0x24))[3] & 0x7fU;
    if(wDevKeyInterface(key) != ((control >> 1U) & 1U)) { broken("a peer's frame under a key of the other interface"); }
  }
  if(worldVerbose) { fprintf(stderr, "%u.%03u <- %02x%02x %zu bytes to %02x..%02x\n", worldNow() / 1000000U, worldNow() / 1000U % 1000U, f[0], f[1], n, f[4], f[9]); }
  if(n < 24U) { return; }
  const uint32_t told = (*reinterpret_cast<uint32_t* const*>(reinterpret_cast<const u8*>(buffer) + 0x24))[4];
  if((told & 1U) != 0U && f[0] != 0x40U) { broken("the end of another frame told as a probe request's"); }
  if(!sentFreely && memcmp(f + 10, own[0], 6) != 0 && memcmp(f + 10, own[1], 6) != 0) { broken("a frame sent under another's address"); }
  const u8 subtype = f[0];
  if(subtype == 0xb0U && n >= 30U && memcmp(f + 24, "\0\0\2\0\0\0", 6) == 0) { memcpy(welcomed, f + 4, 6); }
  if((subtype == 0xc0U || subtype == 0xa0U) && memcmp(welcomed, f + 4, 6) == 0) { memset(welcomed, 0, 6); }   // and told otherwise
  const bool toClient = memcmp(f + 4, clientMac, 6) == 0;
  if(subtype == 0xd0U && (f[1] & 0x40U) != 0U && answersQuery) {
    answerQuery(f, n, toClient);
    return;
  }
  if(isEapol(f, n)) {
    const size_t h = 24U + ((f[0] & 0x80U) != 0U ? 2U : 0U) + ((f[1] & 0x40U) != 0U ? 8U : 0U) + 8U;
    size_t m = n - h;
    const size_t said = 4U + ((f[h + 2U] << 8U) | f[h + 3U]);
    if(said < m) { m = said; }
    if(m > sizeof(lastEapol)) { return; }
    memcpy(lastEapol, f + h, m);
    lastEapolLength = static_cast<uint32_t>(m);
    if(station && !toClient) {
      eapolFromStation(lastEapol, m);
    } else {
      eapolFromAccessPoint(lastEapol, m);
    }
    return;
  }
  if(!sentFreely && (subtype & 0x4cU) == 8U && (f[1] & 0x40U) == 0U && !((f[1] & 3U) == 1U ? stationWasOpen : wasOpen)) { broken("data left unprotected"); }
  if(station && !toClient) {
    if(subtype == 0x40U) {
      Frame* const r = reserve();
      if(r != nullptr) { beacon(*r, true); }
    } else if(memcmp(f + 4, apMac, 6) != 0) {
      return;
    } else if(subtype == 0xb0U && n >= 30U) {
      ap.done = ap.keyed = false;
      if(f[24] == 3U && huntAndPeck) {
        if(f[26] == 1U) { (void)auth->start(huntedPwe, false); }
        (void)auth->receive(f + 24, n - 24U);
        if(auth->isAccepted()) { memcpy(ap.pmk, auth->pmk(), 32); }
      } else if(f[24] == 3U) {
        (void)responder->receive(own[0], f + 24, n - 24U, worldNow() / 1000U);
        while(responder->work(worldNow() / 1000U)) {}
        const u8 *pmk, *id;
        if(responder->pmkFor(own[0], &pmk, &id)) { memcpy(ap.pmk, pmk, 32); }
      } else {
        answerAuth(own[0], apMac, nullptr, 0, 2, 0);
      }
    } else if(subtype == 0x00U || subtype == 0x20U) {
      Frame* const r = reserve();
      if(r == nullptr) { return; }
      header(*r, subtype + 0x10, 0, own[0], apMac, apMac);
      bytes(*r, 0x31, 4, 0, 0, 1, 0xc0);
      capabilities(*r, false);
      ap.pn = 0U;
      message1();
    }
  } else if(toClient) {
    if(subtype == 0xb0U && n >= 30U) {
      if(f[24] == 3U) {
        (void)auth->receive(f + 24, n - 24U);
        if(auth->isAccepted()) {
          memcpy(client.pmk, auth->pmk(), 32);
          associate();
        }
      } else if(f[28] == 0U) {
        associate();
      }
    }
  }
}

extern "C" int LLVMFuzzerInitialize(int*, char***) {
  worldBoot();
  (void)wifi_get_macaddr(0, own[0]);
  (void)wifi_get_macaddr(1, own[1]);
  wifi_set_event_handler_cb(eventSeen);
  scenario = atoi(getenv("SCENARIO") != nullptr ? getenv("SCENARIO") : "0");
  const bool accessPoint = scenario == 3 || scenario == 5 || scenario == 6;
  const char* const name = accessPoint ? "softa" : "net";
  (void)Sae::derivePt(reinterpret_cast<const u8*>(name), strlen(name), reinterpret_cast<const u8*>(password), 8, nullptr, 0, pt);
  SaeResponder::Callbacks r;
  r.send = responderSend;
  r.random = randomFill;
  responder = new(responderMemory) SaeResponder(r);
  (void)responder->begin(apMac, pt);
  SaeAuth::Callbacks a;
  a.send = authSend;
  a.random = randomFill;
  auth = new(authMemory) SaeAuth(a);
  if(scenario == 7) {
    huntAndPeck = true;
    static Sae::HuntAndPeck hunt;
    (void)hunt.begin(own[0], apMac, reinterpret_cast<const u8*>(password), 8, randomFill);
    while(!hunt.step()) {}
    if(!hunt.finish(huntedPwe)) { broken("no password element"); }
  }
  if(accessPoint) {
    startAccessPoint(scenario == 6 ? 8U : 2U, false);
    if(!client.done) { broken("the client did not connect"); }
  } else {
    startStation(scenario == 2 || scenario == 7 ? 8U : 2U);
    if(scenario != 0) {
      settle(6000U);
      if(!ap.done || !connected) { broken("the station did not connect"); }
    }
    if(scenario == 8) {
      startAccessPoint(2U, true);
      if(!client.done || !connected) { broken("the client did not connect beside the station"); }
    }
  }
  if(scenario == 4 || scenario == 5 || scenario == 8) {
    (void)esp_now_init();
    (void)esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
    (void)esp_now_register_recv_cb(espnowReceived);
    (void)esp_now_register_send_cb(espnowSent);
    u8 mac[6], k[16];
    memcpy(mac, peerMac, 6);
    memset(k, 7, 16);
    (void)esp_now_add_peer(mac, ESP_NOW_ROLE_COMBO, 0, nullptr, 0);
    memcpy(mac, clientMac, 6);
    (void)esp_now_add_peer(mac, ESP_NOW_ROLE_COMBO, 0, k, 16);
    if(scenario == 5) {
      memcpy(mac, peerMac, 6);
      (void)simple_pair_init();
      (void)register_simple_pair_status_cb(pairStatus);
      (void)simple_pair_ap_enter_announce_mode();
      (void)simple_pair_set_peer_ref(mac, k, k);
    }
    worldRun();
  }
  worldSnapshot(0);
  return 0;
}

namespace {
  void runInput(const uint8_t* p, size_t n) {
    worldRestore(0);
    if(getenv("PREEMPT") != nullptr) { worldPreempt(strtoul(getenv("PREEMPT"), nullptr, 0)); }
    In in = { p, n };
    const uint32_t begun = worldNow();              // a quarter of an hour: the heap gives no address out twice, and runs out
    for(uint32_t steps = 0U; in.n != 0U && steps < 64U && worldNow() - begun < 900000000U; steps++) {
      step(in);
      if(unseen && in.n != 0U) { continue; }
      worldRun();
      if(pmc[54] != 0U || pmc[55] != 0U || pmc[56] != 0U) { broken("a null frame counted as out when none is"); }
      const uint8_t* const vif = *reinterpret_cast<uint8_t* const*>(g_ic + 0x10);
      if(Esp8266Wpa::status().completed && (vif == nullptr || *reinterpret_cast<uint8_t* const*>(vif + 0x90) == nullptr)) { broken("a link outlives its access point's node"); }
      if(linkUpEarly()) { broken("a protected network's link up without a handshake"); }
      const uint8_t* const softAp = *reinterpret_cast<uint8_t* const*>(g_ic + 0x14);
      if(softAp != nullptr && (softAp[0xd3] & 1U) != 0U && (wifi_get_opmode() & SOFTAP_MODE) == 0U) { broken("the soft AP runs in a mode without one"); }
      wifi_country_t country = {};
      (void)wifi_get_country(&country);
      if(country.schan == 0U || country.nchan == 0U || country.schan + country.nchan > 15U) { broken("a country in force without channels"); }
    }
    // A scan or a probe takes the radio off the home channel and brings it back: the longest, a
    // passive scan of all channels, within 5.1 seconds.
    for(uint32_t tenths = 0U; chm_check_same_channel() == 0; tenths++) {
      if(tenths == 60U) { broken("the radio is left off its home channel"); }
      worldAdvance(100000U);
    }
    if(g_ic[0x208] == 1U) {                         // a channel switch announced: its timer must be running
      if(!timerRuns(cnx_csa_fn)) { broken("a channel switch is pending for ever"); }
    }
  }
}   // namespace

// Twice, with other bytes in the memory nobody has written: what goes on the air is the same.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* p, size_t n) {
  worldFill(0xa5U);
  worldCompare(false);
  runInput(p, n);
  worldFill(0x3cU);
  worldCompare(true);
  runInput(p, n);
  worldCompareEnd();
  return 0;
}
