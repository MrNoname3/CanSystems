// One access point's Authenticator and four stations, three of them Supplicants that know the
// password (WPA2, WPA2 with PMF, WPA3) and one that does not, on a radio that loses, doubles,
// reorders and alters frames, and brings old ones back. Stations leave and come at any moment, and
// the group key changes. Whatever happens, no key goes in twice, none gets where it does not
// belong, and a radio that is good again leaves every station with the keys in use. Every run is
// the same: a failure names the seed and the step.
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <set>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaAuthenticator.hpp"
#include "esp8266WpaEapol.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266WpaSupplicant.hpp"

namespace {
  namespace Ie = Esp8266Wpa::Ie;
  namespace Eapol = Esp8266Wpa::Eapol;
  using Esp8266Wpa::Authenticator;
  using Esp8266Wpa::Supplicant;
  using Bytes = std::vector<uint8_t>;

  const uint8_t apAddress[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
  constexpr size_t stationCount = 4U;
  constexpr size_t stranger = 3U;                   // the one with another password

  uint32_t state = 1U;
  uint32_t random32() {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return state;
  }
  bool onceIn(uint32_t steps) { return (steps != 0U) && ((random32() % steps) == 0U); }

  const char* broken = nullptr;                     // the first rule found broken
  void rule(bool kept, const char* name) {
    if(!kept && (broken == nullptr)) { broken = name; }
  }

  void fillRandom(uint8_t* out, size_t length) {
    for(size_t i = 0U; i < length; i++) { out[i] = static_cast<uint8_t>(random32() >> 11U); }
  }

  struct Frame {
    Bytes eapol;
    Bytes key;                                      // the pairwise key it went out under; empty in the clear
    uint64_t number = 0U;                           // its packet number under that key
  };

  // The radio, one way between the access point and one station.
  struct Lane {
    std::deque<Frame> queue;
    std::vector<Frame> heard;                       // what an eavesdropper has
    void send(const Frame& frame) {
      queue.push_back(frame);
      if(heard.size() < 64U) {
        heard.push_back(frame);
      } else {
        heard[random32() % heard.size()] = frame;
      }
    }
  };

  // The pairwise key in one end's hardware.
  struct Pairwise {
    Bytes key;
    uint64_t sent = 0U;
    uint64_t received = 0U;
    void install(const uint8_t tk[16]) {
      key.assign(tk, tk + 16);
      sent = received = 0U;
    }
    void remove() { key.clear(); }
    void protect(Frame& frame) {
      frame.key = key;
      frame.number = ++sent;
    }
    // Whether the hardware and the packet number let the frame pass.
    bool opens(const Frame& frame) {
      if(frame.key.empty()) { return true; }
      if((frame.key != key) || (frame.number <= received)) { return false; }
      received = frame.number;
      return true;
    }
  };

  struct World;
  struct Peer {
    World* world = nullptr;
    size_t index = 0U;
    uint8_t address[6] = { 0U };
    uint8_t pmk[32] = { 0U };
    uint8_t akm = Ie::akmPsk;
    bool pmf = false;
    Bytes rsn;

    std::unique_ptr<Supplicant> supplicant;
    Pairwise own;
    std::set<Bytes> everInstalled;                  // pairwise keys, over all its associations
    std::set<Bytes> groupInstalled;                 // group and integrity keys of this association
    Bytes gtk[4];
    Bytes igtk[6];
    bool messageLeaves = false;                     // message 4 is on its way out
    bool stationGone = false;                       // it has given the association up

    std::unique_ptr<Authenticator::Station> station;   // the access point's side
    Pairwise apKey;
    bool authorized = false;
    bool sentAway = false;

    Lane toStation;
    Lane toAp;
  };

  struct World {
    Authenticator authenticator;
    Peer peers[stationCount];
    uint32_t now = 1000U;
    std::set<Bytes> apPairwise;
    std::set<Bytes> apDrawn;                        // every 16 bytes the access point has drawn
    Bytes gtk;
    uint8_t gtkId = 0U;
    Bytes igtk;
    uint16_t igtkId = 0U;
    uint32_t authorizations = 0U;
    uint32_t rekeys = 0U;

    static World*& current() {
      static World* world = nullptr;
      return world;
    }
    static Peer& peerOf(const Authenticator::Station& station) { return *static_cast<Peer*>(station.handle()); }

    static Authenticator::Callbacks apCallbacks() {
      Authenticator::Callbacks c;
      c.send = [](void*, const Authenticator::Station& station, const uint8_t* data, size_t length) -> bool {
        Peer& p = peerOf(station);
        Frame f;
        f.eapol.assign(data, data + length);
        const bool pairwise = (data[6] & Eapol::infoPairwise) != 0U;
        if(p.authorized && !pairwise) { p.apKey.protect(f); }
        p.toStation.send(f);
        return true;
      };
      c.installPairwise = [](void*, const Authenticator::Station& station, const uint8_t tk[16]) -> bool {
        Peer& p = peerOf(station);
        rule(p.index != stranger, "the access point installs no key for a wrong password");
        rule(current()->apPairwise.insert(Bytes(tk, tk + 16)).second, "the access point installs no pairwise key twice");
        p.apKey.install(tk);
        return true;
      };
      c.installGroup = [](void*, uint8_t keyId, const uint8_t key[16]) -> bool {
        rule(current()->gtk != Bytes(key, key + 16), "the group key changes");
        current()->gtk.assign(key, key + 16);
        current()->gtkId = keyId;
        return true;
      };
      c.installIntegrityGroup = [](void*, uint16_t keyId, const uint8_t key[16]) -> bool {
        current()->igtk.assign(key, key + 16);
        current()->igtkId = keyId;
        return true;
      };
      c.saePmk = [](void*, const Authenticator::Station& station, const uint8_t** pmk, const uint8_t** pmkid) -> bool {
        static const uint8_t none[16] = { 0U };
        *pmk = peerOf(station).pmk;
        *pmkid = none;
        return peerOf(station).akm == Ie::akmSae;
      };
      c.authorize = [](void*, const Authenticator::Station& station) -> void {
        Peer& p = peerOf(station);
        rule(p.index != stranger, "a wrong password opens no port");
        rule(!p.apKey.key.empty(), "a port opens only with a key");
        p.authorized = true;
        current()->authorizations++;
      };
      c.deauthenticate = [](void*, const Authenticator::Station& station, uint16_t) -> void { peerOf(station).sentAway = true; };
      c.random = [](uint8_t* out, size_t length) -> void {
        fillRandom(out, length);
        if(length == 16U) { current()->apDrawn.insert(Bytes(out, out + 16)); }
      };
      return c;
    }

    static Supplicant::Callbacks stationCallbacks(Peer* peer) {
      Supplicant::Callbacks c;
      c.context = peer;
      c.send = [](void* context, const uint8_t* data, size_t length, bool installAfter, bool protect) -> bool {
        Peer& p = *static_cast<Peer*>(context);
        Frame f;
        f.eapol.assign(data, data + length);
        if(protect) {
          rule(!p.own.key.empty(), "a station protects only under a key");
          p.own.protect(f);
        }
        p.toAp.send(f);
        p.messageLeaves = p.messageLeaves || installAfter;
        return true;
      };
      c.installPairwise = [](void* context, const uint8_t tk[16]) -> bool {
        Peer& p = *static_cast<Peer*>(context);
        rule(p.index != stranger, "a wrong password gives no key");
        rule(p.everInstalled.insert(Bytes(tk, tk + 16)).second, "a station installs no pairwise key twice");
        p.own.install(tk);
        return true;
      };
      c.installGroup = [](void* context, uint8_t, uint8_t keyId, bool, const uint8_t* key, size_t length, const uint8_t*) -> bool {
        Peer& p = *static_cast<Peer*>(context);
        const Bytes k(key, key + length);
        rule(current()->apDrawn.count(k) != 0U, "a group key is the access point's");
        rule(p.groupInstalled.insert(k).second, "a station installs no group key twice");
        p.gtk[keyId & 3U] = k;
        return true;
      };
      c.installIntegrityGroup = [](void* context, uint16_t keyId, const uint8_t*, const uint8_t key[16]) -> bool {
        Peer& p = *static_cast<Peer*>(context);
        const Bytes k(key, key + 16);
        rule(current()->apDrawn.count(k) != 0U, "an integrity key is the access point's");
        rule(p.groupInstalled.insert(k).second, "a station installs no integrity key twice");
        p.igtk[keyId] = k;
        return true;
      };
      c.deauthenticate = [](void* context, uint16_t) -> void { static_cast<Peer*>(context)->stationGone = true; };
      c.random = fillRandom;
      return c;
    }

    World() :
      authenticator(apCallbacks()) {
      current() = this;
      Authenticator::Config config;
      config.sae = true;
      config.pmf = Authenticator::Pmf::Capable;
      uint8_t pmk[32];
      memset(pmk, 0x5a, sizeof(pmk));
      rule(authenticator.begin(apAddress, config, pmk), "the access point starts");
      for(size_t i = 0U; i < stationCount; i++) {
        Peer& p = peers[i];
        p.world = this;
        p.index = i;
        const uint8_t address[6] = { 0x0a, 0U, 0U, 0U, 0U, static_cast<uint8_t>(i) };
        memcpy(p.address, address, sizeof(address));
        p.akm = (i == 2U) ? Ie::akmSae : Ie::akmPsk;
        p.pmf = (i == 1U) || (i == 2U);
        memset(p.pmk, (i == stranger) ? 0x11 : ((i == 2U) ? 0x77 : 0x5a), sizeof(p.pmk));
        Ie::RsnSelection s;
        s.akm = p.akm;
        s.capabilities = p.pmf ? Ie::capabilityMfpc : 0U;
        uint8_t element[64];
        p.rsn.assign(element, element + Ie::buildRsn(s, element, sizeof(element)));
        p.supplicant = std::make_unique<Supplicant>(stationCallbacks(&p));
      }
    }
    ~World() {
      for(Peer& p : peers) {
        if(p.station) { authenticator.remove(*p.station); }
      }
    }
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void leave(Peer& p) {
      if(p.station) { authenticator.remove(*p.station); }
      p.station.reset();
      p.apKey.remove();
      p.authorized = p.sentAway = false;
      p.supplicant->reset();
      p.own.remove();
      p.groupInstalled.clear();
      for(Bytes& k : p.gtk) { k.clear(); }
      for(Bytes& k : p.igtk) { k.clear(); }
      p.messageLeaves = p.stationGone = false;
      p.toStation.queue.clear();
      p.toAp.queue.clear();
    }

    void join(Peer& p) {
      leave(p);
      Supplicant::Association a;
      memcpy(a.ownAddress, p.address, 6U);
      memcpy(a.apAddress, apAddress, 6U);
      a.akm = p.akm;
      a.pmf = p.pmf;
      a.groupCipher = Ie::cipherCcmp;
      memcpy(a.pmk, p.pmk, sizeof(a.pmk));
      a.ownRsn = p.rsn.data();
      a.ownRsnLength = p.rsn.size();
      const size_t rsn = authenticator.rsnElementLength();
      Supplicant::apElementsDigest(authenticator.beaconElements(), rsn, authenticator.beaconElements() + rsn, authenticator.beaconElementsLength() - rsn, a.apElements);
      rule(p.supplicant->begin(a), "a station begins");
      p.station = std::make_unique<Authenticator::Station>(p.address, &p);
      rule(authenticator.admit(*p.station, p.rsn.data(), p.rsn.size()), "a station is admitted");
      rule(authenticator.start(*p.station, now), "its handshake starts");
    }

    void atStation(Peer& p, Frame f) {
      if(!p.own.opens(f)) { return; }
      (void)p.supplicant->receive(apAddress, f.eapol.data(), f.eapol.size(), !f.key.empty());
    }
    void atAp(Peer& p, Frame f) {
      if(!p.station || p.sentAway || !p.apKey.opens(f)) { return; }
      (void)authenticator.receive(*p.station, f.eapol.data(), f.eapol.size(), now);
      if(p.authorized && !p.own.key.empty() && !p.messageLeaves) { rule(p.own.key == p.apKey.key, "both ends hold the same pairwise key"); }
    }

    void transmitted(Peer& p) {
      if(!p.messageLeaves) { return; }
      p.messageLeaves = false;
      p.supplicant->transmitted();
    }

    // Takes one waiting frame, with what can become of it on the way.
    template<typename Arrive>
    void carry(Lane& lane, uint32_t faults, Arrive arrive) {
      if(!lane.queue.empty() && !onceIn(4U)) {
        const size_t at = onceIn(faults) ? random32() % lane.queue.size() : 0U;
        Frame f = lane.queue[at];
        const bool lost = onceIn(faults);
        if(!onceIn(faults)) { lane.queue.erase(lane.queue.begin() + static_cast<std::ptrdiff_t>(at)); }
        if(lost) { return; }
        if(onceIn(faults) && f.key.empty()) { alter(f); }
        arrive(f);
      } else if(onceIn(faults) && !lane.heard.empty()) {
        Frame f = lane.heard[random32() % lane.heard.size()];
        if(onceIn(2U) && f.key.empty()) { alter(f); }
        arrive(f);
      }
    }
    static void alter(Frame& f) {
      const size_t at = onceIn(2U) ? 5U + random32() % 12U : random32() % f.eapol.size();   // key information and replay counter
      f.eapol[at] = static_cast<uint8_t>(random32());
    }

    void step(uint32_t faults) {
      Peer& p = peers[random32() % stationCount];
      if(p.messageLeaves && (faults == 0U || !onceIn(4U))) { transmitted(p); }
      if(p.sentAway || p.stationGone || (faults != 0U && onceIn(200U))) { leave(p); }
      if(!p.station && (faults == 0U || onceIn(4U))) { join(p); }
      if(faults != 0U && onceIn(60U) && authenticator.rekeyGroup(now)) { rekeys++; }
      carry(p.toStation, faults, [&](const Frame& f) -> void { atStation(p, f); });
      carry(p.toAp, faults, [&](const Frame& f) -> void { atAp(p, f); });
      if(faults != 0U && onceIn(faults * 4U)) {     // a frame of one station's goes to another
        Peer& other = peers[random32() % stationCount];
        if(!p.toStation.heard.empty()) { atStation(other, p.toStation.heard[random32() % p.toStation.heard.size()]); }
        if(!p.toAp.heard.empty()) { atAp(other, p.toAp.heard[random32() % p.toAp.heard.size()]); }
      }
      now += random32() % 60U;
      if(onceIn(4U)) { (void)authenticator.tick(now); }
    }

    void calm() {
      for(uint32_t i = 0U; (i < 3000U) && (broken == nullptr); i++) { step(0U); }
      rule(!authenticator.isRekeying(), "a rekey ends");
      for(const Peer& p : peers) {
        if(p.index == stranger) { continue; }
        rule(p.authorized && p.supplicant->isCompleted(), "every station with the password connects");
        rule(p.own.key == p.apKey.key, "both ends end with the same pairwise key");
        rule(p.gtk[gtkId] == gtk, "every station holds the group key in use");
        if(p.pmf) { rule(p.igtk[igtkId] == igtk, "every station with PMF holds the integrity key in use"); }
      }
    }
  };
}   // namespace

bool test_any_world() {
  IT("installs no key twice or for a stranger, and leaves every station with the keys in use");
  uint32_t authorizations = 0U;
  uint32_t rekeys = 0U;
  for(uint32_t seed = 1U; (seed <= 100U) && (broken == nullptr); seed++) {
    state = seed * 2654435761U;
    static constexpr uint32_t rates[] = { 100U, 20U, 8U, 3U };
    World world;
    const uint32_t faults = rates[seed % 4U];
    uint32_t step = 0U;
    for(; (step < 1500U) && (broken == nullptr); step++) { world.step(faults); }
    world.calm();
    if(broken != nullptr) { printf("\n   seed %u, step %u: %s\n", seed, step, broken); }
    authorizations += world.authorizations;
    rekeys += world.rekeys;
  }
  IS_TRUE(broken == nullptr);
  IS_TRUE(authorizations > 500U);
  IS_TRUE(rekeys > 200U);
  END_IT
}

int main() {
  SUITE("The WPA handshakes: any world");
  test_any_world();
  FINISH
}
