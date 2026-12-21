#include "wifiSecuritySae.hpp"

#include <pgmspace.h>
#include <string.h>

#include <bearssl/bearssl.h>

#include "wifiSecurityCrypto.hpp"

// BearSSL's i15 big-integer layer, the one every build of it carries (the ESP8266 build has no
// i31). Its header, src/inner.h, is internal and C only, so the functions used here are declared
// directly; libbearssl exports them.
extern "C" {
uint32_t br_i15_add(uint16_t* a, const uint16_t* b, uint32_t ctl);
uint32_t br_i15_sub(uint16_t* a, const uint16_t* b, uint32_t ctl);
uint32_t br_i15_iszero(const uint16_t* x);
void br_i15_decode(uint16_t* x, const void* src, size_t len);
uint32_t br_i15_decode_mod(uint16_t* x, const void* src, size_t len, const uint16_t* m);
void br_i15_decode_reduce(uint16_t* x, const void* src, size_t len, const uint16_t* m);
void br_i15_encode(void* dst, size_t len, const uint16_t* x);
uint16_t br_i15_ninv15(uint16_t x);
void br_i15_montymul(uint16_t* d, const uint16_t* x, const uint16_t* y, const uint16_t* m, uint16_t m0i);
void br_i15_to_monty(uint16_t* x, const uint16_t* m);
uint32_t br_i15_modpow_opt(uint16_t* x, const unsigned char* e, size_t elen, const uint16_t* m, uint16_t m0i, uint16_t* tmp, size_t twlen);
uint32_t br_i15_moddiv(uint16_t* x, const uint16_t* y, const uint16_t* m, uint16_t m0i, uint16_t* t);
}

namespace WifiSecurity::Sae {

  namespace {

    using Crypto::Chunk;
    using Crypto::secureZero;

    // A 256-bit value in BearSSL's i15 form: the announced bit length, then 15-bit words.
    constexpr size_t words = 19U;
    using Int = uint16_t[words];
    // modpow_opt rounds every temporary up to an even word count, and a 3-bit window needs
    // 2^3 + 1 of them.
    constexpr size_t powWords = 20U * 9U;

    // The curve's constants live in flash, which only takes aligned word reads: the arithmetic
    // reads a copy on the stack.
    struct FlashBytes {
      uint8_t bytes[32];
      explicit FlashBytes(const uint8_t* source) { memcpy_P(bytes, source, sizeof(bytes)); }
    };

    const uint8_t primeBytes[primeLength] PROGMEM = {
      0xff,
      0xff,
      0xff,
      0xff,
      0x00,
      0x00,
      0x00,
      0x01,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
    };
    const uint8_t orderBytes[scalarLength] PROGMEM = {
      0xff,
      0xff,
      0xff,
      0xff,
      0x00,
      0x00,
      0x00,
      0x00,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xbc,
      0xe6,
      0xfa,
      0xad,
      0xa7,
      0x17,
      0x9e,
      0x84,
      0xf3,
      0xb9,
      0xca,
      0xc2,
      0xfc,
      0x63,
      0x25,
      0x51,
    };
    // r - 1, the modulus hash-to-element reduces its scalar by.
    const uint8_t orderMinusOneBytes[scalarLength] PROGMEM = {
      0xff,
      0xff,
      0xff,
      0xff,
      0x00,
      0x00,
      0x00,
      0x00,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xbc,
      0xe6,
      0xfa,
      0xad,
      0xa7,
      0x17,
      0x9e,
      0x84,
      0xf3,
      0xb9,
      0xca,
      0xc2,
      0xfc,
      0x63,
      0x25,
      0x50,
    };
    const uint8_t curveB[primeLength] PROGMEM = {
      0x5a,
      0xc6,
      0x35,
      0xd8,
      0xaa,
      0x3a,
      0x93,
      0xe7,
      0xb3,
      0xeb,
      0xbd,
      0x55,
      0x76,
      0x98,
      0x86,
      0xbc,
      0x65,
      0x1d,
      0x06,
      0xb0,
      0xcc,
      0x53,
      0xb0,
      0xf6,
      0x3b,
      0xce,
      0x3c,
      0x3e,
      0x27,
      0xd2,
      0x60,
      0x4b,
    };
    // (p - 1) / 2, the Legendre exponent, and (p + 1) / 4, the square root exponent (p = 3 mod 4).
    const uint8_t legendreExp[primeLength] PROGMEM = {
      0x7f,
      0xff,
      0xff,
      0xff,
      0x80,
      0x00,
      0x00,
      0x00,
      0x80,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x7f,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
    };
    const uint8_t sqrtExp[primeLength] PROGMEM = {
      0x3f,
      0xff,
      0xff,
      0xff,
      0xc0,
      0x00,
      0x00,
      0x00,
      0x40,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x40,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
    };
    // The SSWU parameter Z of P-256 (RFC 9380 8.2) is -10; a is -3.
    constexpr uint16_t sswuZ = 10U;
    constexpr uint16_t curveMinusA = 3U;

    const br_ec_impl& ec = br_ec_p256_m15;

    // All-ones when ctl is 1, zero when it is 0.
    uint32_t maskOf(uint32_t ctl) {
      return static_cast<uint32_t>(0U) - ctl;
    }

    // dst = ctl ? src : dst, over whole words, without a branch on ctl.
    void select(uint16_t* dst, const uint16_t* src, uint32_t ctl) {
      const uint16_t mask = static_cast<uint16_t>(maskOf(ctl));
      for(size_t i = 0U; i < words; i++) {
        dst[i] = static_cast<uint16_t>(dst[i] ^ ((static_cast<uint32_t>(dst[i]) ^ src[i]) & mask));
      }
    }

    void selectBytes(uint8_t* dst, const uint8_t* src, size_t length, uint32_t ctl) {
      const uint8_t mask = static_cast<uint8_t>(maskOf(ctl));
      for(size_t i = 0U; i < length; i++) {
        dst[i] = static_cast<uint8_t>(dst[i] ^ ((static_cast<uint32_t>(dst[i]) ^ src[i]) & mask));
      }
    }

    // 1 when the two values are equal, else 0.
    uint32_t equal(const uint16_t* a, const uint16_t* b) {
      uint32_t diff = 0U;
      for(size_t i = 0U; i < words; i++) {
        diff |= static_cast<uint32_t>(a[i] ^ b[i]);
      }
      return ((diff | (static_cast<uint32_t>(0U) - diff)) >> 31) ^ 1U;
    }

    // The value v with the announced bit length of m.
    void small(uint16_t* x, const uint16_t* m, uint16_t v) {
      memset(x, 0, sizeof(Int));
      x[0] = m[0];
      x[1] = v;
    }

    struct Field {
      Int p;
      uint16_t p0i;
      Field() {
        br_i15_decode(p, FlashBytes(primeBytes).bytes, sizeof(primeBytes));
        p0i = br_i15_ninv15(p[1]);
      }
    };

    void addMod(uint16_t* a, const uint16_t* b, const uint16_t* m) {
      uint32_t carry = br_i15_add(a, b, 1U);
      carry |= br_i15_sub(a, m, 0U) ^ 1U;           // a >= m when the trial subtraction does not borrow
      (void)br_i15_sub(a, m, carry);
    }

    void subMod(uint16_t* a, const uint16_t* b, const uint16_t* m) {
      const uint32_t borrow = br_i15_sub(a, b, 1U);
      (void)br_i15_add(a, m, borrow);
    }

    // x = m - x for x in [1, m - 1]; zero stays m, which callers never feed.
    void negate(uint16_t* x, const uint16_t* m) {
      Int t;
      memcpy(t, m, sizeof(t));
      (void)br_i15_sub(t, x, 1U);
      memcpy(x, t, sizeof(t));
    }

    // d = a * b mod m, with a and b below m; d may alias either.
    void mulMod(uint16_t* d, const uint16_t* a, const uint16_t* b, const uint16_t* m, uint16_t m0i) {
      Int am;
      Int r;
      memcpy(am, a, sizeof(am));
      br_i15_to_monty(am, m);
      br_i15_montymul(r, am, b, m, m0i);
      memcpy(d, r, sizeof(r));
    }

    void powMod(uint16_t* x, const uint8_t exponent[primeLength], const Field& f) {
      uint16_t tmp[powWords];
      (void)br_i15_modpow_opt(x, exponent, primeLength, f.p, f.p0i, tmp, powWords);
    }

    // x = 1 / x mod p; zero stays zero.
    void invert(uint16_t* x, const Field& f) {
      Int one;
      uint16_t tmp[3U * 20U];
      small(one, f.p, 1U);
      const uint32_t ok = br_i15_moddiv(one, x, f.p, f.p0i, tmp);
      Int zero;
      small(zero, f.p, 0U);
      select(one, zero, ok ^ 1U);
      memcpy(x, one, sizeof(one));
    }

    // y2 = x^3 - 3x + b mod p.
    void curveRhs(uint16_t* y2, const uint16_t* x, const Field& f) {
      Int t;
      mulMod(t, x, x, f.p, f.p0i);
      mulMod(y2, t, x, f.p, f.p0i);
      memcpy(t, x, sizeof(t));
      addMod(t, x, f.p);
      addMod(t, x, f.p);
      subMod(y2, t, f.p);
      br_i15_decode_reduce(t, FlashBytes(curveB).bytes, sizeof(curveB), f.p);
      addMod(y2, t, f.p);
    }

    // 1 when v is a non-zero square mod p, with the value hidden behind a random square r^2 and
    // a random residue or non-residue picked by a random bit, so the exponentiation never sees v
    // itself (12.4.4.2.2, and hostap's dragonfly_is_quadratic_residue_blind).
    uint32_t isResidueBlind(const uint16_t* v, const uint16_t* qr, const uint16_t* qnr, const Field& f, RandomSource random) {
      uint8_t noise[primeLength + 1U];
      random(noise, sizeof(noise));
      Int r;
      br_i15_decode_reduce(r, noise, primeLength, f.p);
      const uint32_t odd = noise[primeLength] & 1U;
      Int num;
      mulMod(num, v, r, f.p, f.p0i);
      mulMod(num, num, r, f.p, f.p0i);
      Int factor;
      memcpy(factor, qnr, sizeof(factor));
      select(factor, qr, odd);
      mulMod(num, num, factor, f.p, f.p0i);
      powMod(num, FlashBytes(legendreExp).bytes, f);
      Int one;
      Int minusOne;
      small(one, f.p, 1U);
      memcpy(minusOne, f.p, sizeof(minusOne));
      minusOne[1] = static_cast<uint16_t>(minusOne[1] - 1U);    // p is odd, so no borrow
        // num * qr is a square exactly when v is; num * qnr is a non-square exactly when v is a
        // square. A zero v is neither.
      const uint32_t result = (equal(num, one) & odd) | (equal(num, minusOne) & (odd ^ 1U));
      secureZero(noise, sizeof(noise));
      secureZero(r, sizeof(r));
      secureZero(num, sizeof(num));
      return result & (br_i15_iszero(v) ^ 1U);
    }

    // A random value in [1, p - 1] whose Legendre symbol is want (1 or p - 1). Its timing depends
    // only on the random draws.
    void randomWithSymbol(uint16_t* out, bool wantResidue, const Field& f, RandomSource random) {
      Int one;
      small(one, f.p, 1U);
      for(;;) {
        uint8_t bytes[primeLength];
        random(bytes, sizeof(bytes));
        if(br_i15_decode_mod(out, bytes, sizeof(bytes), f.p) == 0U) { continue; }
        if(br_i15_iszero(out) != 0U) { continue; }
        Int symbol;
        memcpy(symbol, out, sizeof(symbol));
        powMod(symbol, FlashBytes(legendreExp).bytes, f);
        if((equal(symbol, one) != 0U) == wantResidue) { return; }
      }
    }

    // Decodes a scalar and checks 1 < s < r.
    bool decodeScalar(uint16_t* s, const uint8_t bytes[scalarLength], const uint16_t* r) {
      if(br_i15_decode_mod(s, bytes, scalarLength, r) == 0U) { return false; }
      Int two;
      small(two, r, 2U);
      Int t;
      memcpy(t, s, sizeof(t));
      return br_i15_sub(t, two, 1U) == 0U;          // s >= 2
    }

    void orderedAddresses(const uint8_t addr1[6], const uint8_t addr2[6], uint8_t out[12]) {
      const bool firstHigher = memcmp(addr1, addr2, 6U) > 0;
      memcpy(out, firstHigher ? addr1 : addr2, 6U);
      memcpy(out + 6, firstHigher ? addr2 : addr1, 6U);
    }

    // The point (x, y) with the y of the given parity, from the square y2 = x^3 + ax + b.
    void pointWithParity(const uint16_t* x, uint16_t* y2, uint32_t wantOdd, const Field& f, uint8_t out[pointLength]) {
      powMod(y2, FlashBytes(sqrtExp).bytes, f);                       // y2 now holds a root
      Int other;
      memcpy(other, y2, sizeof(other));
      negate(other, f.p);
      const uint32_t odd = static_cast<uint32_t>(y2[1] & 1U);
      select(y2, other, odd ^ wantOdd);
      out[0] = 0x04U;
      br_i15_encode(out + 1, primeLength, x);
      br_i15_encode(out + 1 + primeLength, primeLength, y2);
      secureZero(other, sizeof(other));
    }

    // Simplified SWU (RFC 9380 6.6.2) onto P-256, as 802.11-2020 12.4.4.2.3 and hostap's sswu()
    // compute it, every selection without a branch.
    void sswu(const uint8_t uBytes[48], uint8_t out[pointLength], const Field& f) {
      Int u;
      br_i15_decode_reduce(u, uBytes, 48U, f.p);
      Int z;
      small(z, f.p, sswuZ);
      negate(z, f.p);
      Int u2;
      Int zu2;
      Int m;
      mulMod(u2, u, u, f.p, f.p0i);
      mulMod(zu2, z, u2, f.p, f.p0i);
      mulMod(m, zu2, zu2, f.p, f.p0i);
      addMod(m, zu2, f.p);                          // m = z^2 u^4 + z u^2
      const uint32_t mIsZero = br_i15_iszero(m);
      Int t;
      memcpy(t, m, sizeof(t));
      invert(t, f);

      // x1a = b / (z a) = b / 30 and x1b = (-b / a) (1 + t) = (b / 3) (1 + t).
      Int b;
      br_i15_decode_reduce(b, FlashBytes(curveB).bytes, sizeof(curveB), f.p);
      Int c;
      small(c, f.p, static_cast<uint16_t>(sswuZ * curveMinusA));
      invert(c, f);
      Int x1;
      mulMod(x1, b, c, f.p, f.p0i);
      small(c, f.p, curveMinusA);
      invert(c, f);
      Int x1b;
      mulMod(x1b, b, c, f.p, f.p0i);
      Int onePlusT;
      small(onePlusT, f.p, 1U);
      addMod(onePlusT, t, f.p);
      mulMod(x1b, x1b, onePlusT, f.p, f.p0i);
      select(x1, x1b, mIsZero ^ 1U);

      Int gx1;
      curveRhs(gx1, x1, f);
      Int x2;
      mulMod(x2, zu2, x1, f.p, f.p0i);
      Int gx2;
      curveRhs(gx2, x2, f);

      Int symbol;
      memcpy(symbol, gx1, sizeof(symbol));
      powMod(symbol, FlashBytes(legendreExp).bytes, f);
      Int one;
      small(one, f.p, 1U);
      const uint32_t isResidue = equal(symbol, one) | br_i15_iszero(symbol);
      select(x2, x1, isResidue);
      select(gx2, gx1, isResidue);
      pointWithParity(x2, gx2, static_cast<uint32_t>(u[1] & 1U), f, out);

      secureZero(u, sizeof(u));
      secureZero(u2, sizeof(u2));
      secureZero(zu2, sizeof(zu2));
      secureZero(m, sizeof(m));
      secureZero(t, sizeof(t));
      secureZero(x1, sizeof(x1));
      secureZero(x1b, sizeof(x1b));
      secureZero(onePlusT, sizeof(onePlusT));
      secureZero(gx1, sizeof(gx1));
      secureZero(x2, sizeof(x2));
      secureZero(gx2, sizeof(gx2));
      secureZero(symbol, sizeof(symbol));
    }

    const uint8_t scalarOne[1] = { 1U };

  }  // namespace

    // --- Hunting and pecking ---------------------------------------------------------------

  bool HuntAndPeck::begin(const uint8_t addr1[6], const uint8_t addr2[6], const uint8_t* pass, size_t passLength, RandomSource source) {
    clear();
    if((passLength == 0U) || (passLength > maxPasswordLength) || (source == nullptr)) { return false; }
    orderedAddresses(addr1, addr2, addrs);
    memcpy(password, pass, passLength);
    passwordLength = passLength;
    random = source;
    random(stub, passwordLength);
    const Field f;
    randomWithSymbol(qr, true, f, random);
    randomWithSymbol(qnr, false, f, random);
    return true;
  }

  bool HuntAndPeck::step() {
    if((random == nullptr) || (counter >= maxRounds) || ((counter >= minRounds) && (found != 0U))) { return true; }
    counter++;
    const Field f;
    // After a hit, the rounds left run on the stub password so they cost the same and leave no
    // trace of the hit in the memory access pattern.
    uint8_t base[maxPasswordLength];
    memcpy(base, password, passwordLength);
    selectBytes(base, stub, passwordLength, found & 1U);
    uint8_t seed[Crypto::sha256Length];
    const Chunk chunks[2] = { { base, passwordLength }, { &counter, 1U } };
    Crypto::hmacSha256(addrs, sizeof(addrs), chunks, 2U, seed);
    uint8_t value[primeLength];
    Crypto::kdfSha256(seed, sizeof(seed), "SAE Hunting and Pecking", FlashBytes(primeBytes).bytes, sizeof(primeBytes), value, sizeof(value));
    Int candidate;
    const uint32_t inRange = br_i15_decode_mod(candidate, value, sizeof(value), f.p);
    Int y2;
    curveRhs(y2, candidate, f);
    const uint32_t take = inRange & isResidueBlind(y2, qr, qnr, f, random) & ((found & 1U) ^ 1U);
    uint8_t candidateBytes[primeLength];
    br_i15_encode(candidateBytes, sizeof(candidateBytes), candidate);
    selectBytes(x, candidateBytes, sizeof(x), take);
    const uint8_t parity = static_cast<uint8_t>(seed[sizeof(seed) - 1U] & 1U);
    selectBytes(&seedOdd, &parity, 1U, take);
    found = static_cast<uint8_t>(found | maskOf(take));
    secureZero(base, sizeof(base));
    secureZero(seed, sizeof(seed));
    secureZero(value, sizeof(value));
    secureZero(candidate, sizeof(candidate));
    secureZero(candidateBytes, sizeof(candidateBytes));
    secureZero(y2, sizeof(y2));
    return (counter >= maxRounds) || ((counter >= minRounds) && (found != 0U));
  }

  bool HuntAndPeck::finish(uint8_t pwe[pointLength]) {
    if((found == 0U) || (counter < minRounds)) {
      clear();
      return false;
    }
    const Field f;
    Int px;
    Int y2;
    br_i15_decode_reduce(px, x, sizeof(x), f.p);
    curveRhs(y2, px, f);
    pointWithParity(px, y2, seedOdd, f, pwe);
    secureZero(px, sizeof(px));
    secureZero(y2, sizeof(y2));
    clear();
    return true;
  }

  void HuntAndPeck::clear() {
    secureZero(addrs, sizeof(addrs));
    secureZero(password, sizeof(password));
    secureZero(stub, sizeof(stub));
    secureZero(qr, sizeof(qr));
    secureZero(qnr, sizeof(qnr));
    secureZero(x, sizeof(x));
    passwordLength = 0U;
    seedOdd = 0U;
    found = 0U;
    counter = 0U;
    random = nullptr;
  }

  // --- Hash to element ---------------------------------------------------------------------

  bool findRejectedGroups(const uint8_t* elements, const uint8_t* end, const uint8_t** salt, size_t* saltLength) {
    constexpr uint8_t elementExtension = 255U;
    constexpr uint8_t extRejectedGroups = 92U;
    const uint8_t* p = elements;
    while(end - p >= 2) {
      const size_t size = p[1];
      if(static_cast<size_t>(end - p) < 2U + size) { return false; }
      if((p[0] == elementExtension) && (size >= 1U) && (p[2] == extRejectedGroups)) {
        const size_t listLength = size - 1U;
        if((listLength == 0U) || ((listLength % 2U) != 0U)) { return false; }
        for(size_t i = 0U; i < listLength; i += 2U) {
          if(static_cast<uint16_t>(p[3 + i] | (static_cast<uint32_t>(p[4 + i]) << 8U)) == group19) { return false; }
        }
        *salt = p + 3;
        *saltLength = listLength;
      }
      p += 2U + size;
    }
    return true;
  }

  bool derivePt(const uint8_t* ssid, size_t ssidLength, const uint8_t* password, size_t passwordLength, const uint8_t* identifier, size_t identifierLength, uint8_t pt[pointLength]) {
    if((ssidLength == 0U) || (passwordLength == 0U)) { return false; }
    const Field f;
    // pwd-seed = HKDF-Extract(ssid, password [|| identifier])
    uint8_t seed[Crypto::sha256Length];
    const Chunk ikm[2] = { { password, passwordLength }, { identifier, (identifier != nullptr) ? identifierLength : 0U } };
    Crypto::hkdfExtractSha256(ssid, ssidLength, ikm, 2U, seed);
    // len = olen(p) + ceil(olen(p) / 2)
    uint8_t value[primeLength + primeLength / 2U];
    uint8_t p1[pointLength];
    uint8_t p2[pointLength];
    Crypto::hkdfExpandSha256(seed, "SAE Hash to Element u1 P1", value, sizeof(value));
    sswu(value, p1, f);
    Crypto::hkdfExpandSha256(seed, "SAE Hash to Element u2 P2", value, sizeof(value));
    sswu(value, p2, f);
    const uint32_t ok = ec.muladd(p1, p2, sizeof(p1), scalarOne, sizeof(scalarOne), scalarOne, sizeof(scalarOne), BR_EC_secp256r1);
    memcpy(pt, p1, pointLength);
    secureZero(seed, sizeof(seed));
    secureZero(value, sizeof(value));
    secureZero(p1, sizeof(p1));
    secureZero(p2, sizeof(p2));
    return ok != 0U;
  }

  bool derivePweFromPt(const uint8_t pt[pointLength], const uint8_t addr1[6], const uint8_t addr2[6], uint8_t pwe[pointLength]) {
    uint8_t addrs[12];
    orderedAddresses(addr1, addr2, addrs);
    const uint8_t zero[Crypto::sha256Length] = { 0U };
    uint8_t hash[Crypto::sha256Length];
    const Chunk ikm = { addrs, sizeof(addrs) };
    Crypto::hkdfExtractSha256(zero, sizeof(zero), &ikm, 1U, hash);
    // val = hash mod (r - 1) + 1
    Int qm1;
    br_i15_decode(qm1, FlashBytes(orderMinusOneBytes).bytes, sizeof(orderMinusOneBytes));
    Int val;
    br_i15_decode_reduce(val, hash, sizeof(hash), qm1);
    Int oneInt;
    small(oneInt, qm1, 1U);
    (void)br_i15_add(val, oneInt, 1U);
    uint8_t scalar[scalarLength];
    br_i15_encode(scalar, sizeof(scalar), val);
    memcpy(pwe, pt, pointLength);
    const uint32_t ok = ec.mul(pwe, pointLength, scalar, sizeof(scalar), BR_EC_secp256r1);
    secureZero(hash, sizeof(hash));
    secureZero(val, sizeof(val));
    secureZero(scalar, sizeof(scalar));
    return ok != 0U;
  }

  // --- Commit and confirm ------------------------------------------------------------------

  bool Exchange::makeCommit(const uint8_t element[pointLength], RandomSource random) {
    if(random == nullptr) { return false; }
    // rand and mask are drawn until each lies in [2, r - 1] and their sum mod r is above 1
    // (12.4.5, building a commit); a draw fails about once in 2^32.
    for(uint8_t attempt = 0U; attempt < 16U; attempt++) {
      uint8_t randBytes[scalarLength];
      uint8_t maskBytes[scalarLength];
      random(randBytes, sizeof(randBytes));
      random(maskBytes, sizeof(maskBytes));
      const bool ok = makeCommitWith(element, randBytes, maskBytes);
      secureZero(randBytes, sizeof(randBytes));
      secureZero(maskBytes, sizeof(maskBytes));
      if(ok) { return true; }
    }
    return false;
  }

  bool Exchange::makeCommitWith(const uint8_t element[pointLength], const uint8_t randBytes[scalarLength], const uint8_t maskBytes[scalarLength]) {
    clear();
    Int r;
    Int a;
    Int b;
    br_i15_decode(r, FlashBytes(orderBytes).bytes, sizeof(orderBytes));
    if(!decodeScalar(a, randBytes, r) || !decodeScalar(b, maskBytes, r)) { return false; }
    addMod(a, b, r);
    Int two;
    small(two, r, 2U);
    Int t;
    memcpy(t, a, sizeof(t));
    if(br_i15_sub(t, two, 1U) != 0U) {            // scalar must be above 1
      secureZero(a, sizeof(a));
      secureZero(b, sizeof(b));
      return false;
    }
    br_i15_encode(ownScalarBytes, sizeof(ownScalarBytes), a);
    memcpy(rand, randBytes, sizeof(rand));
    memcpy(pwe, element, sizeof(pwe));

    // The element is the inverse of mask * PWE: the same x, and p - y.
    uint8_t point[pointLength];
    memcpy(point, pwe, sizeof(point));
    const uint32_t ok = ec.mul(point, sizeof(point), maskBytes, scalarLength, BR_EC_secp256r1);
    const Field f;
    Int y;
    br_i15_decode_reduce(y, point + 1 + primeLength, primeLength, f.p);
    negate(y, f.p);
    memcpy(ownElementBytes, point + 1, primeLength);
    br_i15_encode(ownElementBytes + primeLength, primeLength, y);
    secureZero(a, sizeof(a));
    secureZero(b, sizeof(b));
    secureZero(point, sizeof(point));
    if(ok == 0U) {
      clear();
      return false;
    }
    return true;
  }

  bool Exchange::processPeerCommit(const uint8_t scalar[scalarLength], const uint8_t element[elementLength], const uint8_t* salt, size_t saltLength) {
    uint8_t partial[pointLength];
    const bool ok = startPeerCommit(scalar, element, partial) && finishPeerCommit(partial, salt, saltLength);
    secureZero(partial, sizeof(partial));
    return ok;
  }

  bool Exchange::startPeerCommit(const uint8_t scalar[scalarLength], const uint8_t element[elementLength], uint8_t partial[pointLength]) {
    Int r;
    Int peer;
    br_i15_decode(r, FlashBytes(orderBytes).bytes, sizeof(orderBytes));
    if(!decodeScalar(peer, scalar, r)) { return false; }
    // A reflected commit is refused (12.4.5, processing a peer's commit).
    if(Crypto::constantTimeEqual(scalar, ownScalarBytes, scalarLength) && Crypto::constantTimeEqual(element, ownElementBytes, elementLength)) {
      return false;
    }
    memcpy(peerScalar, scalar, scalarLength);
    memcpy(peerElement, element, elementLength);

    // K = rand * (peer-scalar * PWE + peer-element) = (rand * peer-scalar) * PWE + rand *
    // peer-element; this half is the first term.
    Int rnd;
    br_i15_decode_reduce(rnd, rand, scalarLength, r);
    const uint16_t r0i = br_i15_ninv15(r[1]);
    Int product;
    mulMod(product, rnd, peer, r, r0i);
    uint8_t factor[scalarLength];
    br_i15_encode(factor, sizeof(factor), product);
    memcpy(partial, pwe, pointLength);
    const uint32_t ok = ec.mul(partial, pointLength, factor, sizeof(factor), BR_EC_secp256r1);
    secureZero(rnd, sizeof(rnd));
    secureZero(product, sizeof(product));
    secureZero(factor, sizeof(factor));
    return ok != 0U;
  }

  bool Exchange::finishPeerCommit(const uint8_t partial[pointLength], const uint8_t* salt, size_t saltLength) {
    // K = 1 * partial + rand * peer-element. muladd decodes peer-element and fails when it is not
    // on the curve or the result is the point at infinity; the one-byte scalar keeps the first
    // product cheap.
    uint8_t k[pointLength];
    uint8_t peerPoint[pointLength];
    memcpy(k, partial, sizeof(k));
    peerPoint[0] = 0x04U;
    memcpy(peerPoint + 1, peerElement, elementLength);
    const uint32_t ok = ec.muladd(k, peerPoint, sizeof(k), scalarOne, sizeof(scalarOne), rand, scalarLength, BR_EC_secp256r1);
    if(ok == 0U) {
      secureZero(k, sizeof(k));
      return false;
    }

    Int r;
    Int peer;
    br_i15_decode(r, FlashBytes(orderBytes).bytes, sizeof(orderBytes));
    br_i15_decode_reduce(peer, peerScalar, scalarLength, r);
    // keyseed = H(salt, k); KCK || PMK = KDF-512(keyseed, "SAE KCK and PMK", (s1 + s2) mod r).
    const uint8_t zero[Crypto::sha256Length] = { 0U };
    uint8_t keyseed[Crypto::sha256Length];
    const Chunk ikm = { k + 1, primeLength };
    if(salt != nullptr) {
      Crypto::hkdfExtractSha256(salt, saltLength, &ikm, 1U, keyseed);
    } else {
      Crypto::hkdfExtractSha256(zero, sizeof(zero), &ikm, 1U, keyseed);
    }
    Int sum;
    br_i15_decode_reduce(sum, ownScalarBytes, scalarLength, r);
    addMod(sum, peer, r);
    uint8_t context[scalarLength];
    br_i15_encode(context, sizeof(context), sum);
    uint8_t kckAndPmk[2U * keyLength];
    Crypto::kdfSha256(keyseed, sizeof(keyseed), "SAE KCK and PMK", context, sizeof(context), kckAndPmk, sizeof(kckAndPmk));
    memcpy(kckBytes, kckAndPmk, keyLength);
    memcpy(pmkBytes, kckAndPmk + keyLength, keyLength);
    memcpy(pmkidBytes, context, pmkidLength);
    secureZero(k, sizeof(k));
    secureZero(keyseed, sizeof(keyseed));
    secureZero(kckAndPmk, sizeof(kckAndPmk));
    keyed = true;
    return true;
  }

  void Exchange::confirmHmac(uint16_t sendConfirm, const uint8_t* scalar1, const uint8_t* element1, const uint8_t* scalar2, const uint8_t* element2, uint8_t out[keyLength]) const {
    const uint8_t sc[2] = { static_cast<uint8_t>(sendConfirm & 0xffU), static_cast<uint8_t>(sendConfirm >> 8) };
    const Chunk chunks[5] = {
      { sc, sizeof(sc) },
      { scalar1, scalarLength },
      { element1, elementLength },
      { scalar2, scalarLength },
      { element2, elementLength },
    };
    Crypto::hmacSha256(kckBytes, sizeof(kckBytes), chunks, 5U, out);
  }

  void Exchange::makeConfirm(uint16_t sendConfirm, uint8_t confirm[keyLength]) const {
    confirmHmac(sendConfirm, ownScalarBytes, ownElementBytes, peerScalar, peerElement, confirm);
  }

  bool Exchange::checkConfirm(uint16_t peerSendConfirm, const uint8_t confirm[keyLength]) const {
    // Unkeyed, every input of the HMAC is zero or public, so anyone could produce the confirm.
    if(!keyed) { return false; }
    uint8_t expected[keyLength];
    confirmHmac(peerSendConfirm, peerScalar, peerElement, ownScalarBytes, ownElementBytes, expected);
    const bool ok = Crypto::constantTimeEqual(expected, confirm, keyLength);
    secureZero(expected, sizeof(expected));
    return ok;
  }

  void Exchange::clear() {
    secureZero(pwe, sizeof(pwe));
    secureZero(rand, sizeof(rand));
    secureZero(ownScalarBytes, sizeof(ownScalarBytes));
    secureZero(ownElementBytes, sizeof(ownElementBytes));
    secureZero(peerScalar, sizeof(peerScalar));
    secureZero(peerElement, sizeof(peerElement));
    secureZero(kckBytes, sizeof(kckBytes));
    secureZero(pmkBytes, sizeof(pmkBytes));
    secureZero(pmkidBytes, sizeof(pmkidBytes));
    keyed = false;
  }

} // namespace WifiSecurity::Sae
