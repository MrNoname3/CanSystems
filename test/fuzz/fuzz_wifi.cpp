// libFuzzer target over the esp8266Wpa and esp8266Net80211 libraries' pure frame parsers and state machines. FUZZ_TARGET picks
// one per binary; each frame is handed over in a heap block of its exact size, so that ASan sees a
// one-byte over-read. The state machines also get frames with a valid MIC, to reach what is behind it.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>
#include "esp8266WpaApCipher.hpp"
#include "esp8266WpaApSaQuery.hpp"
#include "esp8266WpaAuthenticator.hpp"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaDataFilter.hpp"
#include "esp8266WpaEapol.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266Net80211HostapRules.hpp"
#include "esp8266Net80211InputRules.hpp"
#include "esp8266Net80211ScanRules.hpp"
#include "esp8266Net80211StaRules.hpp"
#include "esp8266WpaPmf.hpp"
#include "esp8266WpaPolicy.hpp"
#include "esp8266WpaSaeAuth.hpp"
#include "esp8266WpaSaeResponder.hpp"
#include "esp8266Net80211ScanIe.hpp"
#include "esp8266WpaSupplicant.hpp"
using namespace Esp8266Wpa;
namespace Net80211Input = Esp8266Net80211::InputRules;
namespace Net80211Hostap = Esp8266Net80211::HostapRules;
namespace Net80211Scan = Esp8266Net80211::ScanRules;
namespace Net80211Sta = Esp8266Net80211::StaRules;
namespace ScanIe = Esp8266Net80211::ScanIe;
using Bytes = std::vector<uint8_t>;
#define CHECK(x)                                                       \
  do {                                                                 \
    if(!(x)) {                                                         \
      fprintf(stderr, "INVARIANT %s:%d %s\n", __FILE__, __LINE__, #x); \
      abort();                                                         \
    }                                                                  \
  } while(0)
namespace {
  const uint8_t sta[6] = { 0x40, 0xf5, 0x20, 1, 2, 3 }, ap[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };
  uint8_t seed;
  void rnd(uint8_t* o, size_t n) {
    while(n--) { *o++ = seed = static_cast<uint8_t>(seed * 5U + 113U); }
  }
  struct Exact {                                    // a copy that ends where its heap block ends
    std::unique_ptr<uint8_t[]> p;
    size_t n;
    Exact(const uint8_t* d, size_t len) :
      p(new uint8_t[len ? len : 1]),
      n(len) {
      if(len) memcpy(p.get(), d, len);
    }
    uint8_t* get() { return p.get(); }
  };
  struct In {
    const uint8_t* d;
    size_t n;
    uint8_t u8() {
      if(!n) return 0;
      n--;
      return *d++;
    }
    Bytes take(size_t k) {
      if(k > n) k = n;
      Bytes b(d, d + k);
      d += k;
      n -= k;
      return b;
    }
  };
  volatile uint32_t sink;
  void touch(const uint8_t* p, size_t n) {
    uint32_t s = 0;
    for(size_t i = 0; i < n; i++) s += p[i];
    sink = s;
  }
  void element(const uint8_t* ie) {
    if(ie) touch(ie, 2U + ie[1]);
  }
  void manufacturer(int32_t, const uint8_t* sa, const uint8_t* oui, const uint8_t* data, uint8_t n, int32_t) {
    touch(sa, 6);
    touch(oui, 3);
    touch(data, n);
  }
  void visitor(const uint8_t* e, void*) {
    CHECK(2U + e[1] >= Net80211Hostap::vendorHeader);
    element(e);
  }
}  // namespace

#if FUZZ_TARGET == 1                              // frames in the clear: the parsers as the glue calls them
static void run(In in) {
  const uint8_t kind = in.u8(), flag = in.u8();
  Exact f(in.d, in.n);
  uint8_t* const w = f.get();
  switch(kind % 6U) {
    case 0: {
      if(f.n < 24) return;
      Net80211Input::Beacon b{};
      Net80211Input::BeaconContext c{ static_cast<uint8_t>(flag & 15), (flag & 16) != 0, w, manufacturer, 0, -40 };
      const uint32_t r = Net80211Input::parseBeacon(w, static_cast<uint32_t>(f.n - 24), c, b);
      if(r & Net80211Input::badElementLength) return;
      for(const uint8_t* e : { b.country, b.ssid, b.rates, b.xrates, b.wpa, b.rsn, b.wme, b.htcap, b.htinfo, b.channelSwitch, b.wps, b.espElement, b.tim }) element(e);
      uint8_t profile[32] = {}, node[256] = {}, set[16];
      if(b.wpa) (void)Net80211Input::parseWpa(b.wpa, profile);
      if(b.rsn) (void)Net80211Input::parseRsn(b.rsn, profile);
      if(b.rates) {
        Net80211Input::setupRates(set, b.rates, b.xrates);
        CHECK(set[0] <= 15);
      }
      (void)Net80211Input::only11bRates(b.rates, b.xrates);
      if(b.wme) (void)Net80211Sta::parseWmeParams(node, b.wme);
      uint8_t ch, cnt;
      if(b.channelSwitch && Net80211Sta::parseChannelSwitch(b.channelSwitch, 1, 13, ch, cnt)) CHECK(ch >= 1 && ch <= 13);
      if(b.espElement) {
        size_t n = Net80211Scan::espElementLength(b.espElement);
        CHECK(n <= Net80211Scan::espElementSize);
        touch(b.espElement, n);
      }
      (void)Net80211Scan::entrySecurity(b);
      (void)Net80211Scan::securityOf(b);
      if(b.rates) (void)Net80211Scan::phyModes(b.rates, b.xrates, b.htcap);
      if(b.ssid && !(r & Net80211Input::ssidInvalid)) {
        Net80211Scan::Filter fl{};
        Net80211Scan::setProbe(fl, 0, b.ssid + 2, b.ssid[1], 1);
        (void)Net80211Scan::listAccepts(fl, b.ssid, w + 16);
        (void)Net80211Scan::matchesProbe(fl, b.ssid);
        (void)Net80211Scan::isHidden(b.ssid);
        const uint8_t name[4] = { 't', 'e', 's', 't' };
        const Net80211Scan::Target t{ 4, name, 1, w + 16 };
        (void)Net80211Scan::isCandidate(t, b.ssid, w + 16);
        (void)Net80211Scan::profileMatches(t, b, w + 16);
      }
      Policy::Settings s;
      s.havePassword = (flag & 32) != 0;
      const uint8_t* els = w + 36;
      const size_t en = f.n - 36;
      const uint8_t* rx = Ie::findElement(els, en, Ie::elementRsnx);
      (void)Policy::decide(s, b.rsn, b.rsn ? 2U + b.rsn[1] : 0U, rx, rx ? 2U + rx[1] : 0U, (flag & 64) != 0);
      break;
    }
    case 1: {
      if(f.n < 30) return;
      Net80211Input::BeaconContext c{ 6, (flag & 1) != 0, w, manufacturer, 0, -40 };
      Net80211Sta::AssocElements e{};
      if(!Net80211Sta::parseAssocElements(w, w + f.n, c, e) || !Net80211Sta::ratesFit(e.rates, e.xrates)) return;
      for(const uint8_t* p : { e.rates, e.xrates, e.htcap, e.htinfo, e.wme }) element(p);
      uint8_t set[16], node[256] = {};
      Net80211Input::setupRates(set, e.rates, e.xrates);
      if(e.wme) (void)Net80211Sta::parseWmeParams(node, e.wme);
      break;
    }
    case 2: {
      Net80211Hostap::Elements e;
      const bool ok = (flag & 1) ? Net80211Hostap::parseAssociation(w, f.n, e, visitor, nullptr) : Net80211Hostap::parseProbe(w, f.n, e, visitor, nullptr);
      if(!ok) return;
      for(const uint8_t* p : { e.ssid, e.rates, e.xrates, e.htcap, e.security, e.mesh }) element(p);
      if(Net80211Hostap::associationAcceptable(e)) {
        CHECK(e.ssid[1] <= 32);
        uint8_t set[16];
        Net80211Input::setupRates(set, e.rates, e.xrates);
        if(e.htcap) CHECK(e.htcap[1] >= 26);
      }
      (void)Net80211Hostap::probeAcceptable(e);
      if(e.security) CHECK(Net80211Hostap::keptElementLength(e.security) <= Net80211Hostap::nodeElementSize);
      break;
    }
    case 3: {
      ScanIe::Data d{};
      (void)ScanIe::parse(w, f.n, d);
      if(d.pmkid && d.pmkidCount > 0) touch(d.pmkid, 16U * static_cast<size_t>(d.pmkidCount));
      Ie::Rsn r;
      if(Ie::parseRsn(w, f.n, r) && r.pmkids) touch(r.pmkids, 16U * r.pmkidCount);
      (void)Ie::hasWmm(w, f.n);
      (void)Ie::rsnxHasH2e(w, f.n);
      Ie::KeyData k;
      if(Ie::parseKeyData(w, f.n, k)) {
        touch(k.rsn, k.rsn ? k.rsnLength : 0);
        touch(k.rsnx, k.rsnx ? k.rsnxLength : 0);
        touch(k.gtk, k.gtk ? k.gtkLength : 0);
        touch(k.igtk, k.igtk ? k.igtkLength : 0);
      }
      const uint8_t* ch = nullptr;
      if(Net80211Sta::findChallenge(w, w + f.n, ch)) element(ch);
      break;
    }
    case 4: {                                     // data: length checks, then the header rewrite in place
      if(f.n < 16) return;
      uint16_t body;
      const uint32_t h = Net80211Input::headerLengthOf(w);
      if(!Net80211Input::bodyLengthOf(w, static_cast<uint32_t>(f.n), body)) return;
      CHECK(h + body + 4U == f.n);
      CHECK(Net80211Input::sequenceRecord(w) <= 16);
      if(body >= 8) {
        uint8_t* e = Net80211Input::decap(w, w + h, body);
        CHECK(e >= w && e + body <= w + f.n);
        touch(e, body);
      }
      break;
    }
    case 5:
      if(f.n >= 24) {
        uint8_t bss[6] = {};
        memcpy(bss, w + 10, 6);
        (void)Net80211Input::dropAction(w, static_cast<uint32_t>(f.n - 24), (flag & 1) ? bss : nullptr);
      }
      break;
  }
}
#elif FUZZ_TARGET == 2                            // the station's supplicant against a hostile AP
static Bytes last;
static int32_t pairwise;
static bool onSend(void*, const uint8_t* f, size_t n, bool, bool) {
  last.assign(f, f + n);
  return true;
}
static void run(In in) {
  const uint8_t mode = in.u8();
  seed = mode;
  static const uint8_t akms[3] = { 2, 6, 8 };
  const uint8_t akm = akms[(mode & 3U) % 3U];
  const bool pmf = (mode & 4) != 0;
  pairwise = 0;
  last.clear();
  Supplicant::Callbacks c;
  c.send = onSend;
  c.random = rnd;
  c.installPairwise = [](void*, const uint8_t*) -> bool { pairwise++; return true; };
  c.installGroup = [](void*, uint8_t, uint8_t id, bool, const uint8_t* k, size_t n, const uint8_t* r) -> bool { CHECK(id <= 3 && n <= 32); touch(k, n); touch(r, 6); return true; };
  c.installIntegrityGroup = [](void*, uint16_t, const uint8_t* i, const uint8_t* k) -> bool { touch(i, 6); touch(k, 16); return true; };
  Supplicant s(c);
  uint8_t buf[64];
  Ie::RsnSelection sel;
  sel.akm = akm;
  sel.capabilities = pmf ? Ie::capabilityMfpc : 0;
  const Bytes rsn(buf, buf + Ie::buildRsn(sel, buf, sizeof buf));
  Supplicant::Association a;
  memcpy(a.ownAddress, sta, 6);
  memcpy(a.apAddress, ap, 6);
  a.akm = akm;
  a.groupCipher = (mode & 8) ? 2 : 4;
  a.pmf = pmf;
  memset(a.pmk, 0x5a, 32);
  a.ownRsn = rsn.data();
  a.ownRsnLength = rsn.size();
  Supplicant::apElementsDigest(rsn.data(), rsn.size(), nullptr, 0, a.apElements);
  if(!s.begin(a)) return;
  uint8_t anonce[32];
  memset(anonce, 0xa1, 32);
  uint64_t replay = 1;
  Eapol::Ptk ptk{};
  bool have = false, signedM3 = false;
  while(in.n) {
    const uint8_t op = in.u8();
    const uint8_t len = in.u8();
    if((op & 7) == 0) {
      s.transmitted();
      if(!signedM3) CHECK(pairwise == 0);
      continue;
    }
    if((op & 7) == 1) {
      const Bytes r = in.take(len + ((op & 8) ? 100U : 0U));
      Exact f(r.data(), r.size());
      (void)s.receive(ap, f.get(), f.n, (op & 16) != 0);
      if(!signedM3) CHECK(pairwise == 0);
      continue;
    }
    uint16_t info = static_cast<uint16_t>(Eapol::descriptorVersion(akm) | 0x80U);
    Bytes kd;
    const int32_t msg = (op & 7) < 4 ? 1 : ((op & 7) < 6 ? 3 : 5);
    if(msg == 1)
      info |= 8U;
    else {
      info |= (msg == 3) ? 0x1348U : 0x1300U;
      if((op & 32) && msg == 3) kd = rsn;
      const Bytes extra = in.take(len % 120U);
      if(op & 64) {
        const uint8_t g[] = { 0xdd, 22, 0, 0x0f, 0xac, 1, 1, 0 };
        kd.insert(kd.end(), g, g + 8);
        kd.insert(kd.end(), 16, len);
        if(pmf) {
          const uint8_t i[] = { 0xdd, 28, 0, 0x0f, 0xac, 9, 4, 0, 1, 0, 0, 0, 0, 0 };
          kd.insert(kd.end(), i, i + 14);
          kd.insert(kd.end(), 16, len);
        }
      }
      kd.insert(kd.end(), extra.begin(), extra.end());
      while(kd.size() % 8U || kd.size() < 16U) kd.push_back(0);
      if(!have) continue;
      Bytes w(kd.size() + 8U);
      if(!Crypto::aesKeyWrap(ptk.kek, kd.data(), kd.size(), w.data())) continue;
      kd = w;
    }
    Bytes f(99U + kd.size(), 0);
    f[0] = 2;
    f[1] = 3;
    Eapol::putBe16(&f[2], static_cast<uint16_t>(95U + kd.size()));
    uint8_t* k = &f[4];
    k[0] = 2;
    Eapol::putBe16(k + 1, info);
    k[4] = 16;
    for(int32_t i = 0; i < 8; i++) k[5 + i] = static_cast<uint8_t>(replay >> (56 - 8 * i));
    replay++;
    memcpy(k + 13, anonce, 32);
    Eapol::putBe16(k + 93, static_cast<uint16_t>(kd.size()));
    if(!kd.empty()) memcpy(k + 95, kd.data(), kd.size());
    if(msg != 1) Eapol::writeMic(akm, ptk.kck, f.data(), f.size());
    if(msg == 3) signedM3 = true;
    last.clear();
    Exact e(f.data(), f.size());
    const Supplicant::Outcome o = s.receive(ap, e.get(), e.n, (op & 16) != 0);
    if(msg == 1 && o == Supplicant::Outcome::Answered && last.size() >= 99) {
      Eapol::derivePtk(akm, a.pmk, sta, ap, &last[17], anonce, ptk);
      have = true;
    }
  }
}
#elif FUZZ_TARGET == 3                            // the soft AP's authenticator against a hostile station
static Bytes last;
static bool authorized;
static void run(In in) {
  const uint8_t mode = in.u8();
  seed = mode;
  authorized = false;
  last.clear();
  Authenticator::Callbacks c;
  c.random = rnd;
  c.send = [](void*, const Authenticator::Station&, const uint8_t* f, size_t n) -> bool { last.assign(f, f + n); return true; };
  c.installPairwise = [](void*, const Authenticator::Station&, const uint8_t* k) -> bool { touch(k, 16); return true; };
  c.installGroup = [](void*, uint8_t, const uint8_t* k) -> bool { touch(k, 16); return true; };
  c.groupSequence = [](void*, uint8_t* r) -> void { memset(r, 0, 6); };
  c.installIntegrityGroup = [](void*, uint16_t, const uint8_t* k) -> bool { touch(k, 16); return true; };
  c.integrityGroupSequence = [](void*, uint8_t* r) -> void { memset(r, 0, 6); };
  static uint8_t pmk[32], pmkid[16];
  memset(pmk, 0x5a, 32);
  memset(pmkid, 0x33, 16);
  c.saePmk = [](void*, const Authenticator::Station&, const uint8_t** p, const uint8_t** i) -> bool { *p = pmk; *i = pmkid; return true; };
  c.authorize = [](void*, const Authenticator::Station&) -> void { authorized = true; };
  c.deauthenticate = [](void*, const Authenticator::Station&, uint16_t) -> void {};
  Authenticator au(c);
  Authenticator::Config cfg;
  cfg.sae = (mode & 1) != 0;
  cfg.pmf = cfg.sae ? Authenticator::Pmf::Capable : Authenticator::Pmf::Disabled;
  if(!au.begin(ap, cfg, pmk)) return;
  Authenticator::Station st(sta, nullptr);
  uint32_t now = 0;
  bool provedM2 = false;
  uint8_t buf[64];
  Ie::RsnSelection sel;
  sel.akm = (mode & 2) && cfg.sae ? 8 : 2;
  sel.capabilities = sel.akm == 8 ? Ie::capabilityMfpc : 0;
  Bytes rsn(buf, buf + Ie::buildRsn(sel, buf, sizeof buf));
  if(mode & 4) {
    const Bytes r = in.take(in.u8() % 64U);
    Exact e(r.data(), r.size());
    (void)au.needsFreshSae(e.get(), e.n, pmkid);
    if(!au.admit(st, e.get(), e.n)) return;
    rsn = r;
  } else if(!au.admit(st, rsn.data(), rsn.size()))
    return;
  (void)au.start(st, now);
  uint8_t snonce[32];
  memset(snonce, 0xb2, 32);
  Eapol::Ptk ptk{};
  bool have = false;
  while(in.n) {
    const uint8_t op = in.u8(), len = in.u8();
    if((op & 7) == 0) {
      now += len * 16U;
      (void)au.tick(now);
      continue;
    }
    if((op & 7) == 1) {
      (void)au.rekeyGroup(now);
      continue;
    }
    if((op & 7) == 2) {
      const Bytes r = in.take(len + 40U);
      Exact f(r.data(), r.size());
      (void)au.receive(st, f.get(), f.n, now);
      if(!provedM2) CHECK(!authorized);
      continue;
    }
    if(last.size() < 99) continue;
    if(!have) {
      Eapol::derivePtk(st.akm(), pmk, ap, sta, &last[17], snonce, ptk);
      have = true;
    }
    const int32_t msg = (op & 7) < 5 ? 2 : ((op & 7) < 7 ? 4 : 6);
    Bytes kd;
    if(msg == 2) {
      kd = (op & 8) ? rsn : in.take(len);
      if((op & 16)) {
        const Bytes x = in.take(len % 32U);
        kd.insert(kd.end(), x.begin(), x.end());
      }
    }
    Bytes f(99U + kd.size(), 0);
    f[0] = 2;
    f[1] = 3;
    Eapol::putBe16(&f[2], static_cast<uint16_t>(95U + kd.size()));
    uint8_t* k = &f[4];
    k[0] = 2;
    Eapol::putBe16(k + 1, static_cast<uint16_t>(Eapol::descriptorVersion(st.akm()) | 0x100U | (msg == 2 ? 8U : (msg == 4 ? 0x208U : 0x200U))));
    memcpy(k + 5, &last[9], 8);
    if(msg == 2) memcpy(k + 13, snonce, 32);
    Eapol::putBe16(k + 93, static_cast<uint16_t>(kd.size()));
    if(!kd.empty()) memcpy(k + 95, kd.data(), kd.size());
    Eapol::writeMic(st.akm(), ptk.kck, f.data(), f.size());
    if(msg == 2) provedM2 = true;
    Exact e(f.data(), f.size());
    (void)au.receive(st, e.get(), e.n, now);
  }
  au.remove(st);
}
#elif FUZZ_TARGET == 4                            // SAE, both roles, raw bodies and each other's frames bent
static Bytes toAp, toSta;
static void run(In in) {
  static uint8_t pt[Sae::pointLength];
  static bool ready = Sae::derivePt(reinterpret_cast<const uint8_t*>("net"), 3, reinterpret_cast<const uint8_t*>("password"), 8, nullptr, 0, pt);
  CHECK(ready);
  const uint8_t mode = in.u8();
  seed = mode;
  toAp.clear();
  toSta.clear();
  uint8_t pwe[Sae::pointLength];
  (void)Sae::derivePweFromPt(pt, ap, sta, pwe);
  SaeAuth::Callbacks cs;
  cs.random = rnd;
  cs.send = [](void*, const uint8_t* b, size_t n) -> bool { toAp.assign(b, b + n); return true; };
  SaeResponder::Callbacks cr;
  cr.random = rnd;
  cr.send = [](void*, const uint8_t*, const uint8_t* b, size_t n) -> bool { toSta.assign(b, b + n); return true; };
  SaeAuth s(cs);
  SaeResponder r(cr);
  if(!r.begin(ap, pt)) return;
  (void)s.start(pwe, true);
  uint32_t now = 1000;
  bool bent = false;
  int32_t steps = 0;
  while(in.n && steps++ < 12) {
    const uint8_t op = in.u8(), at = in.u8(), v = in.u8();
    uint8_t peer[6];
    memcpy(peer, sta, 6);
    peer[5] = static_cast<uint8_t>(peer[5] + ((op >> 6) & 3));
    now += 300;
    Bytes b;
    switch(op & 7) {
      case 0:
        b = in.take(at);
        {
          Exact e(b.data(), b.size());
          (void)r.receive(peer, e.get(), e.n, now);
        }
        break;
      case 1:
        b = in.take(at);
        {
          Exact e(b.data(), b.size());
          (void)s.receive(e.get(), e.n);
        }
        break;
      case 2:
      case 3:
        b = toAp;
        if((op & 8) && !b.empty()) {
          b[at % b.size()] ^= v;
          if(v) bent = true;
        }
        if(op & 16) {
          const Bytes x = in.take(at % 80U);
          b.insert(b.end(), x.begin(), x.end());
        }
        if(op & 32) b.resize(b.size() > at ? b.size() - at : 0);
        {
          Exact e(b.data(), b.size());
          (void)r.receive(peer, e.get(), e.n, now);
        }
        break;
      case 4:
      case 5:
        b = toSta;
        if((op & 8) && !b.empty()) {
          b[at % b.size()] ^= v;
          if(v) bent = true;
        }
        if(op & 32) b.resize(b.size() > at ? b.size() - at : 0);
        {
          Exact e(b.data(), b.size());
          (void)s.receive(e.get(), e.n);
        }
        break;
      case 6:
        for(int32_t i = 0; i < 6; i++) (void)r.work(now);
        break;
      case 7:
        now += at * 16U;
        (void)r.tick(now);
        if(v & 1) (void)s.timeout();
        if(v & 2) r.forget(peer);
        break;
    }
    CHECK(r.openExchanges() <= SaeResponder::maxExchanges);
    const uint8_t *k, *id;
    if(!bent && s.isAccepted() && r.pmkFor(sta, &k, &id)) CHECK(memcmp(k, s.pmk(), 32) == 0);
  }
}
#elif FUZZ_TARGET == 5                            // protected management and data frames, both roles
static void run(In in) {
  const uint8_t mode = in.u8();
  seed = mode;
  uint8_t key[16];
  memset(key, 0x42, 16);
  uint32_t now = 0;
  Pmf::Callbacks cp;
  cp.random = rnd;
  cp.sendAction = [](void*, const uint8_t* b, size_t n) -> bool { touch(b, n); return true; };
  cp.disconnect = [](void*, uint16_t) -> void {};
  Pmf p(cp);
  p.begin(sta, ap, key);
  const uint8_t ipn[6] = {};
  (void)p.setIgtk(4, ipn, key);
  ApCipher a;
  (void)a.setPairwise(sta, key, true);
  (void)a.setGroup(1, key);
  (void)a.setIntegrityGroup(4, key);
  ApSaQuery::Callbacks cq;
  cq.random = rnd;
  cq.send = [](void*, const uint8_t*, const uint8_t* b, size_t n) -> bool { touch(b, n); return true; };
  cq.expired = [](void*, const uint8_t*) -> void {};
  ApSaQuery q(cq);
  uint64_t pn = 1;
  while(in.n) {
    const uint8_t op = in.u8(), len = in.u8();
    Bytes b = in.take(len);
    now += 50;
    if((op & 8) && b.size() >= 24) {
      memcpy(&b[4], (op & 1) ? sta : ap, 6);
      memcpy(&b[10], (op & 1) ? ap : sta, 6);
      memcpy(&b[16], ap, 6);
    }
    if((op & 16) && b.size() >= 24) {             // sealed by the other side, then maybe cut
      const size_t n = b.size();
      b.resize(n + 32);
      size_t m;
      if(op & 1) {
        b[0] &= 0xf3U;
        m = a.protectManagement(b.data(), n, b.size(), pn++);
      } else {
        Pmf o(cp);
        o.begin(sta, ap, key);
        m = o.protect(b.data(), n, b.size(), pn++);
      }
      b.resize(m ? m : n);
      if((op & 32) && !b.empty()) b.resize(b.size() - (len % b.size()));
    }
    Exact e(b.data(), b.size());
    size_t n = e.n;
    if(op & 1) {
      if(n >= 24) {
        const Pmf::Rx r = p.receive(e.get(), n, now);
        CHECK(n <= e.n);
        if(r != Pmf::Rx::Drop) touch(e.get(), n);
      }
      p.poll(now);
      (void)Pmf::isRobust(e.get(), e.n);
    } else if(n >= 24) {
      bool ok = true, prot = (e.get()[1] & 0x40U) != 0;
      if(prot) {
        ok = a.receive(e.get(), n);
        if(ok && (e.get()[0] & 0x0cU) == 0U) {
          n = ApCipher::stripManagement(e.get(), n);
          CHECK(n <= e.n);
        }
      } else
        ok = a.admitsPlain(e.get(), n);
      if(ok && (e.get()[0] & 0x0cU) == 0U) (void)q.receive(e.get(), n, true, now);
      (void)q.tick(now);
    }
  }
}
#elif FUZZ_TARGET == 6                            // the station's data filter, with the delivery behind it as the second opinion
static void run(In in) {
  DataFilter filter;
  bool pairwise = false, group[4] = {};
  std::map<uint32_t, uint64_t> last;                // the highest packet number delivered, by slot
  while(in.n) {
    const uint8_t op = in.u8(), len = in.u8();
    if((op & 0x0fU) == 1U) {
      filter.pairwiseInstalled();
      pairwise = true;
      for(uint32_t slot = 0; slot < 17U; slot++) last.erase(slot);
      continue;
    }
    if((op & 0x0fU) == 2U) {
      filter.groupInstalled(len & 3U, len >> 2U, false);
      group[len & 3U] = true;
      last[32U + (len & 3U)] = len >> 2U;
      continue;
    }
    const Bytes b = in.take(len);
    Exact f(b.data(), b.size());
    uint8_t* const w = f.get();
    if(f.n >= 24 && (op & 16)) {
      w[0] = static_cast<uint8_t>((w[0] & 0xb0U) | 8U);
      w[1] = static_cast<uint8_t>((w[1] & 0xfcU) | 2U);
      memcpy(w + 10, ap, 6);
      if(op & 32) memcpy(w + 4, sta, 6);
      if(op & 64) w[1] &= 0x7bU, w[22] &= 0xf0U;
    }
    if(filter.receive(w, f.n, ap, (op & 128) ? 1 : 0) != DataFilter::Verdict::Pass || (w[0] & 0x40U)) continue;
    const uint32_t header = Net80211Input::headerLengthOf(w);
    const uint32_t length = static_cast<uint32_t>(f.n) + 4U;
    uint16_t body = 0;
    CHECK(Net80211Input::bodyLengthOf(w, length, body));
    CHECK(memcmp(w + 10, ap, 6) == 0 && (w[1] & 3U) == 2U);
    if((w[1] & 0x40U) != 0U) {
      CHECK((op & 128) == 0);
      const uint8_t* const iv = w + header;
      const bool toGroup = (w[4] & 1U) != 0U;
      const uint32_t id = iv[3] >> 6U;
      CHECK(toGroup ? group[id] : (pairwise && id == 0U));
      const uint32_t slot = toGroup ? 32U + id : ((w[0] & 0x80U) ? (w[24] & 15U) : 16U);
      uint64_t pn = iv[0] | (static_cast<uint32_t>(iv[1]) << 8U);
      for(uint32_t i = 0; i < 4U; i++) pn |= static_cast<uint64_t>(iv[4U + i]) << (16U + 8U * i);
      CHECK(pn > last[slot]);
      last[slot] = pn;
      continue;
    }
    if(!Net80211Input::holdsWholeFrame(w, length, header, body)) continue;
    const uint8_t* const eh = Net80211Input::decap(w, w + header, body);
    CHECK(eh[12] == 0x88U && eh[13] == 0x8eU);
  }
}
#endif
extern "C" int32_t LLVMFuzzerTestOneInput(const uint8_t* d, size_t n) {
  run(In{ d, n });
  return 0;
}
