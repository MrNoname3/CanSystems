#include "esp8266Net80211Bytes.hpp"
#include "esp8266WpaCrypto.hpp"

#include <string.h>

#include <bearssl/bearssl.h>

using Esp8266Net80211::be32;

namespace Esp8266Wpa::Crypto {

  namespace {

    constexpr uint8_t keyWrapIv = 0xa6U;
    constexpr uint32_t fcRetry = 0x08U;           // second frame-control octet
    constexpr uint32_t fcPowerManagement = 0x10U;
    constexpr uint32_t fcMoreData = 0x20U;
    constexpr uint32_t fcProtected = 0x40U;
    constexpr size_t headerLength = 24U;
    constexpr uint8_t mmeElementId = 76U;
    constexpr uint8_t mmeBodyLength = 16U;

    void hmac(const br_hash_class* hash, const uint8_t* key, size_t keyLength, const Chunk* chunks, size_t count, uint8_t* out) {
      br_hmac_key_context keyContext;
      br_hmac_context context;
      br_hmac_key_init(&keyContext, hash, key, keyLength);
      br_hmac_init(&context, &keyContext, 0U);
      for(size_t i = 0U; i < count; i++) {
        br_hmac_update(&context, chunks[i].data, chunks[i].length);
      }
      (void)br_hmac_out(&context, out);
      secureZero(&keyContext, sizeof(keyContext));
      secureZero(&context, sizeof(context));
    }

    // Every forward AES-128 block goes through the constant-time CTR implementation that TLS
    // links anyway: the block to encrypt is the counter block, its keystream over zeros the result.
    void encryptBlock(const br_aes_ct_ctr_keys& keys, uint8_t block[aesBlock]) {
      uint8_t counter[aesBlock];
      memcpy(counter, block, aesBlock);
      memset(block, 0, aesBlock);
      (void)br_aes_ct_ctr_run(&keys, counter, be32(counter + 12), block, aesBlock);
      secureZero(counter, sizeof(counter));
    }

    // One AES-128 block through the constant-time implementation, forward or inverse.
    void aesBlock128(const uint8_t key[16], const uint8_t in[aesBlock], uint8_t out[aesBlock], bool decrypt) {
      memcpy(out, in, aesBlock);
      if(decrypt) {
        uint8_t iv[aesBlock] = { 0U };
        br_aes_ct_cbcdec_keys keys;
        br_aes_ct_cbcdec_init(&keys, key, 16U);
        br_aes_ct_cbcdec_run(&keys, iv, out, aesBlock);
        secureZero(&keys, sizeof(keys));
      } else {
        br_aes_ct_ctr_keys keys;
        br_aes_ct_ctr_init(&keys, key, 16U);
        encryptBlock(keys, out);
        secureZero(&keys, sizeof(keys));
      }
    }

    // A CBC-MAC that takes its input in pieces, each piece padded with zeros to a whole block.
    struct CbcMac {
      const br_aes_ct_ctr_keys& keys;
      uint8_t state[aesBlock];
      size_t filled;

      void absorb(const uint8_t* data, size_t length) {
        for(size_t i = 0U; i < length; i++) {
          state[filled] = static_cast<uint8_t>(state[filled] ^ data[i]);
          filled++;
          if(filled == aesBlock) {
            encryptBlock(keys, state);
            filled = 0U;
          }
        }
      }

      void pad() {
        if(filled != 0U) {
          encryptBlock(keys, state);
          filled = 0U;
        }
      }
    };

    void cmacSubkey(uint8_t k[aesBlock]) {
      const uint8_t carry = static_cast<uint8_t>(k[0] >> 7);
      for(size_t i = 0U; i + 1U < aesBlock; i++) {
        k[i] = static_cast<uint8_t>((static_cast<uint32_t>(k[i]) << 1U) | (static_cast<uint32_t>(k[i + 1U]) >> 7U));
      }
      k[aesBlock - 1U] = static_cast<uint8_t>((static_cast<uint32_t>(k[aesBlock - 1U]) << 1U) ^ ((carry != 0U) ? 0x87U : 0U));
    }

    constexpr uint32_t typeMask = 0x0cU;          // first frame-control octet
    constexpr uint32_t typeData = 0x08U;
    constexpr uint32_t subtypeQos = 0x80U;
    constexpr uint32_t dataSubtypeMask = 0x70U;   // masked in a data frame's AAD
    constexpr uint32_t fcToDs = 0x01U;            // second frame-control octet
    constexpr uint32_t fcFromDs = 0x02U;
    constexpr uint32_t fcOrder = 0x80U;
    constexpr size_t maxAad = 30U;                // FC, A1-A3, SC, A4 and QC

    bool isData(const uint8_t* frame) { return (frame[0] & typeMask) == typeData; }
    bool hasQos(const uint8_t* frame) { return isData(frame) && ((frame[0] & subtypeQos) != 0U); }
    bool hasFourthAddress(const uint8_t* frame) { return isData(frame) && ((frame[1] & (fcToDs | fcFromDs)) == (fcToDs | fcFromDs)); }

    // Which frame's rules the AAD and the nonce follow: the frame's own type's, or a data
    // frame's whatever it is, as the hardware computes them.
    enum class Rules : uint8_t {
      ByType,
      Data,
    };

    // The CCMP additional authentication data and nonce (12.5.3.3.3-4) of a data or management
    // frame whose MAC header is `macHeader` bytes long. @return The AAD's length.
    size_t ccmpAadNonce(Rules rules, const uint8_t* frame, size_t macHeader, const uint8_t pn[6], uint8_t aad[maxAad], uint8_t nonce[13]) {
      const bool qos = hasQos(frame);
      const bool asData = (rules == Rules::Data) || isData(frame);
      aad[0] = asData ? static_cast<uint8_t>(frame[0] & ~dataSubtypeMask) : frame[0];
      uint8_t fc1 = static_cast<uint8_t>((frame[1] & ~(fcRetry | fcPowerManagement | fcMoreData)) | fcProtected);
      if(qos) { fc1 = static_cast<uint8_t>(fc1 & ~fcOrder); }
      aad[1] = fc1;
      memcpy(aad + 2, frame + 4, 18U);              // A1, A2, A3
      aad[20] = static_cast<uint8_t>(frame[22] & 0x0fU);   // fragment number only
      aad[21] = 0U;
      size_t length = 22U;
      if(hasFourthAddress(frame)) {
        memcpy(aad + length, frame + 24, 6U);
        length += 6U;
      }
      uint8_t priority = 0U;
      if(qos) {
        const size_t qc = macHeader - (((frame[1] & fcOrder) != 0U) ? 6U : 2U);   // before an HT control field
        priority = static_cast<uint8_t>(frame[qc] & 0x0fU);
        aad[length] = priority;
        aad[length + 1U] = 0U;
        length += 2U;
      }
      nonce[0] = asData ? priority : 0x10U;  // 0x10: management frame
      memcpy(nonce + 1, frame + 10, 6U);            // A2
      for(size_t i = 0U; i < 6U; i++) {
        nonce[7U + i] = pn[5U - i];                 // PN5 first
      }
      return length;
    }

    // CCM (RFC 3610) as CCMP uses it: a 13-octet nonce, a 2-octet length field and an 8-octet MIC.
    // Two implementations: management frames take the one built on the CTR code TLS links anyway,
    // the soft access point's data frames BearSSL's, which runs CTR and CBC-MAC in one pass at
    // about two thirds of the time and is linked only with the access point.
    using CcmFunction = bool (*)(const uint8_t tk[16], const uint8_t* aad, size_t aadLength, const uint8_t nonce[13], uint8_t* data, size_t length, uint8_t* tag, bool encrypt);

    bool ccmSmall(const uint8_t tk[16], const uint8_t* aad, size_t aadLength, const uint8_t nonce[13], uint8_t* data, size_t length, uint8_t* tag, bool encrypt) {
      br_aes_ct_ctr_keys keys;
      br_aes_ct_ctr_init(&keys, tk, 16U);
      uint8_t counter[aesBlock] = { 0x01U };        // A0: flags L - 1, the nonce, counter 0
      memcpy(counter + 1, nonce, 13U);
      const uint32_t first = be32(counter + 12) + 1U;
      if(!encrypt) { (void)br_aes_ct_ctr_run(&keys, counter, first, data, length); }
      CbcMac mac = { keys, { 0x59U }, 0U };          // B0: flags Adata, (M - 2) / 2, L - 1
      memcpy(mac.state + 1, nonce, 13U);
      mac.state[14] = static_cast<uint8_t>(length >> 8U);
      mac.state[15] = static_cast<uint8_t>(length & 0xffU);
      encryptBlock(keys, mac.state);
      const uint8_t aadField[2] = { static_cast<uint8_t>(aadLength >> 8U), static_cast<uint8_t>(aadLength & 0xffU) };
      mac.absorb(aadField, sizeof(aadField));
      mac.absorb(aad, aadLength);
      mac.pad();
      mac.absorb(data, length);
      mac.pad();
      encryptBlock(keys, counter);                  // S0, which masks the MIC
      uint8_t mic[ccmpMicLength];
      for(size_t i = 0U; i < ccmpMicLength; i++) {
        mic[i] = static_cast<uint8_t>(mac.state[i] ^ counter[i]);
      }
      bool ok = true;
      if(encrypt) {
        memcpy(counter + 1, nonce, 13U);
        counter[0] = 0x01U;
        (void)br_aes_ct_ctr_run(&keys, counter, first, data, length);
        memcpy(tag, mic, ccmpMicLength);
      } else {
        ok = constantTimeEqual(mic, tag, ccmpMicLength);
      }
      secureZero(&keys, sizeof(keys));
      secureZero(&mac, sizeof(mac));
      secureZero(counter, sizeof(counter));
      secureZero(mic, sizeof(mic));
      return ok;
    }

    bool ccmFast(const uint8_t tk[16], const uint8_t* aad, size_t aadLength, const uint8_t nonce[13], uint8_t* data, size_t length, uint8_t* tag, bool encrypt) {
      br_aes_ct_ctrcbc_keys keys;
      br_ccm_context ccm;
      br_aes_ct_ctrcbc_init(&keys, tk, 16U);
      br_ccm_init(&ccm, &keys.vtable);
      bool ok = br_ccm_reset(&ccm, nonce, 13U, aadLength, length, ccmpMicLength) != 0;
      if(ok) {
        br_ccm_aad_inject(&ccm, aad, aadLength);
        br_ccm_flip(&ccm);
        br_ccm_run(&ccm, encrypt ? 1 : 0, data, length);
        if(encrypt) {
          (void)br_ccm_get_tag(&ccm, tag);
        } else {
          ok = br_ccm_check_tag(&ccm, tag) != 0;
        }
      }
      secureZero(&keys, sizeof(keys));
      secureZero(&ccm, sizeof(ccm));
      return ok;
    }

    // The PN of a CCMP header, PN0 first, or false without the ExtIV bit.
    bool ccmpHeaderPn(const uint8_t* header, uint8_t pn[6]) {
      if((header[3] & 0x20U) == 0U) { return false; }
      const uint8_t bytes[6] = { header[0], header[1], header[4], header[5], header[6], header[7] };
      memcpy(pn, bytes, sizeof(bytes));
      return true;
    }

    uint64_t pnValue(const uint8_t pn[6]) {
      uint64_t value = 0U;
      for(size_t i = 0U; i < 6U; i++) {
        value |= static_cast<uint64_t>(pn[i]) << (8U * i);
      }
      return value;
    }

  }  // namespace

  void sha256(const Chunk* chunks, size_t count, uint8_t out[sha256Length]) {
    br_sha256_context context;
    br_sha256_init(&context);
    for(size_t i = 0U; i < count; i++) { br_sha256_update(&context, chunks[i].data, chunks[i].length); }
    br_sha256_out(&context, out);
  }

  void hmacSha256(const uint8_t* key, size_t keyLength, const Chunk* chunks, size_t count, uint8_t out[sha256Length]) {
    hmac(&br_sha256_vtable, key, keyLength, chunks, count, out);
  }

  void hmacSha1(const uint8_t* key, size_t keyLength, const Chunk* chunks, size_t count, uint8_t out[sha1Length]) {
    hmac(&br_sha1_vtable, key, keyLength, chunks, count, out);
  }

  void kdfSha256(const uint8_t* key, size_t keyLength, const char* label, const uint8_t* data, size_t dataLength, uint8_t* out, size_t outLength) {
    const uint16_t bits = static_cast<uint16_t>(outLength * 8U);
    const uint8_t length[2] = { static_cast<uint8_t>(bits & 0xffU), static_cast<uint8_t>(bits >> 8) };
    size_t done = 0U;
    for(uint16_t i = 1U; done < outLength; i++) {
      const uint8_t counter[2] = { static_cast<uint8_t>(i & 0xffU), static_cast<uint8_t>(i >> 8) };
      const Chunk chunks[4] = {
        { counter, sizeof(counter) },
        { reinterpret_cast<const uint8_t*>(label), strlen(label) },
        { data, dataLength },
        { length, sizeof(length) },
      };
      uint8_t block[sha256Length];
      hmacSha256(key, keyLength, chunks, 4U, block);
      const size_t take = ((outLength - done) < sizeof(block)) ? (outLength - done) : sizeof(block);
      memcpy(out + done, block, take);
      done += take;
      secureZero(block, sizeof(block));
    }
  }

  void prfSha1(const uint8_t* key, size_t keyLength, const char* label, const uint8_t* data, size_t dataLength, uint8_t* out, size_t outLength) {
    const uint8_t zero = 0U;
    size_t done = 0U;
    for(uint8_t i = 0U; done < outLength; i++) {
      const Chunk chunks[4] = {
        { reinterpret_cast<const uint8_t*>(label), strlen(label) },
        { &zero, 1U },
        { data, dataLength },
        { &i, 1U },
      };
      uint8_t block[sha1Length];
      hmacSha1(key, keyLength, chunks, 4U, block);
      const size_t take = ((outLength - done) < sizeof(block)) ? (outLength - done) : sizeof(block);
      memcpy(out + done, block, take);
      done += take;
      secureZero(block, sizeof(block));
    }
  }

  void pbkdf2Sha1(const uint8_t* passphrase, size_t passphraseLength, const uint8_t* ssid, size_t ssidLength, uint8_t out[32]) {
    br_hmac_key_context keyContext;
    br_hmac_key_init(&keyContext, &br_sha1_vtable, passphrase, passphraseLength);
    size_t done = 0U;
    for(uint8_t block = 1U; done < 32U; block++) {
      const uint8_t index[4] = { 0U, 0U, 0U, block };
      uint8_t u[sha1Length];
      uint8_t t[sha1Length];
      br_hmac_context context;
      br_hmac_init(&context, &keyContext, 0U);
      br_hmac_update(&context, ssid, ssidLength);
      br_hmac_update(&context, index, sizeof(index));
      (void)br_hmac_out(&context, u);
      memcpy(t, u, sizeof(t));
      for(uint16_t iteration = 1U; iteration < 4096U; iteration++) {
        br_hmac_init(&context, &keyContext, 0U);
        br_hmac_update(&context, u, sizeof(u));
        (void)br_hmac_out(&context, u);
        for(size_t i = 0U; i < sizeof(t); i++) {
          t[i] ^= u[i];
        }
      }
      const size_t take = ((32U - done) < sizeof(t)) ? (32U - done) : sizeof(t);
      memcpy(out + done, t, take);
      done += take;
      secureZero(u, sizeof(u));
      secureZero(t, sizeof(t));
      secureZero(&context, sizeof(context));
    }
    secureZero(&keyContext, sizeof(keyContext));
  }

  void hkdfExtractSha256(const uint8_t* salt, size_t saltLength, const Chunk* ikm, size_t count, uint8_t prk[sha256Length]) {
    hmacSha256(salt, saltLength, ikm, count, prk);
  }

  void hkdfExpandSha256(const uint8_t prk[sha256Length], const char* info, uint8_t* out, size_t outLength) {
    uint8_t previous[sha256Length];
    size_t previousLength = 0U;
    size_t done = 0U;
    for(uint8_t i = 1U; done < outLength; i++) {
      const Chunk chunks[3] = {
        { previous, previousLength },
        { reinterpret_cast<const uint8_t*>(info), strlen(info) },
        { &i, 1U },
      };
      hmacSha256(prk, sha256Length, chunks, 3U, previous);
      previousLength = sizeof(previous);
      const size_t take = ((outLength - done) < sizeof(previous)) ? (outLength - done) : sizeof(previous);
      memcpy(out + done, previous, take);
      done += take;
    }
    secureZero(previous, sizeof(previous));
  }

  void aesCmac128(const uint8_t key[16], const Chunk* chunks, size_t count, uint8_t mac[16]) {
    br_aes_ct_ctr_keys keys;
    br_aes_ct_ctr_init(&keys, key, 16U);
    uint8_t k1[aesBlock] = { 0U };
    encryptBlock(keys, k1);                         // L = AES(K, 0)
    cmacSubkey(k1);
    uint8_t k2[aesBlock];
    memcpy(k2, k1, sizeof(k2));
    cmacSubkey(k2);

    size_t total = 0U;
    for(size_t i = 0U; i < count; i++) {
      total += chunks[i].length;
    }
    // CBC-MAC over all whole blocks but the last; the last is masked with K1 when whole, else
    // padded with 10* and masked with K2.
    uint8_t state[aesBlock] = { 0U };
    uint8_t block[aesBlock];
    size_t filled = 0U;
    for(size_t c = 0U; c < count; c++) {
      for(size_t i = 0U; i < chunks[c].length; i++) {
        if(filled == aesBlock) {
          for(size_t j = 0U; j < aesBlock; j++) {
            state[j] ^= block[j];
          }
          encryptBlock(keys, state);
          filled = 0U;
        }
        block[filled] = chunks[c].data[i];
        filled++;
      }
    }
    const bool lastWhole = (total != 0U) && (filled == aesBlock);
    if(!lastWhole) {
      block[filled] = 0x80U;
      for(size_t j = filled + 1U; j < aesBlock; j++) {
        block[j] = 0U;
      }
    }
    const uint8_t* const sub = lastWhole ? k1 : k2;
    for(size_t j = 0U; j < aesBlock; j++) {
      state[j] ^= static_cast<uint8_t>(block[j] ^ sub[j]);
    }
    encryptBlock(keys, state);
    memcpy(mac, state, aesBlock);
    secureZero(&keys, sizeof(keys));
    secureZero(k1, sizeof(k1));
    secureZero(k2, sizeof(k2));
    secureZero(block, sizeof(block));
    secureZero(state, sizeof(state));
  }

  bool aesKeyWrap(const uint8_t kek[16], const uint8_t* plain, size_t plainLength, uint8_t* out) {
    if((plainLength < 16U) || ((plainLength % 8U) != 0U)) { return false; }
    const size_t n = plainLength / 8U;
    uint8_t a[8];
    memset(a, keyWrapIv, sizeof(a));
    memmove(out + 8, plain, plainLength);
    for(uint32_t j = 0U; j <= 5U; j++) {
      for(size_t i = 1U; i <= n; i++) {
        uint8_t b[aesBlock];
        memcpy(b, a, 8U);
        memcpy(b + 8, out + 8U * i, 8U);
        aesBlock128(kek, b, b, false);
        const uint64_t t = static_cast<uint64_t>(n) * j + i;
        for(size_t k = 0U; k < 8U; k++) {
          a[k] = static_cast<uint8_t>(b[k] ^ static_cast<uint8_t>(t >> (56U - 8U * k)));
        }
        memcpy(out + 8U * i, b + 8, 8U);
        secureZero(b, sizeof(b));
      }
    }
    memcpy(out, a, sizeof(a));
    return true;
  }

  bool aesKeyUnwrap(const uint8_t kek[16], const uint8_t* cipher, size_t cipherLength, uint8_t* out) {
    if((cipherLength < 24U) || ((cipherLength % 8U) != 0U)) { return false; }
    const size_t n = (cipherLength / 8U) - 1U;
    uint8_t a[8];
    memcpy(a, cipher, sizeof(a));
    memmove(out, cipher + 8, cipherLength - 8U);
    for(uint32_t round = 6U; round > 0U; round--) {
      const uint32_t j = round - 1U;
      for(size_t i = n; i >= 1U; i--) {
        const uint64_t t = static_cast<uint64_t>(n) * j + i;
        uint8_t b[aesBlock];
        for(size_t k = 0U; k < 8U; k++) {
          b[k] = static_cast<uint8_t>(a[k] ^ static_cast<uint8_t>(t >> (56U - 8U * k)));
        }
        memcpy(b + 8, out + 8U * (i - 1U), 8U);
        aesBlock128(kek, b, b, true);
        memcpy(a, b, 8U);
        memcpy(out + 8U * (i - 1U), b + 8, 8U);
        secureZero(b, sizeof(b));
      }
    }
    uint8_t diff = 0U;
    for(const uint8_t k : a) {
      // cppcheck-suppress useStlAlgorithm ; every byte is looked at, in constant time
      diff |= static_cast<uint8_t>(k ^ keyWrapIv);
    }
    if(diff != 0U) {
      secureZero(out, cipherLength - 8U);
      return false;
    }
    return true;
  }

  size_t macHeaderLength(const uint8_t* frame) {
    size_t length = headerLength;
    if(hasFourthAddress(frame)) { length += 6U; }
    if(hasQos(frame)) {
      length += 2U;
      if((frame[1] & fcOrder) != 0U) { length += 4U; }
    }
    return length;
  }

  namespace {

    size_t ccmpSeal(const uint8_t tk[16], uint8_t* frame, size_t frameLength, CcmFunction ccm, Rules rules = Rules::ByType) {
      if(frameLength < headerLength) { return 0U; }
      const size_t macHeader = macHeaderLength(frame);
      if(frameLength < macHeader + ccmpHeaderLength) { return 0U; }
      uint8_t pnBytes[6];
      if(!ccmpHeaderPn(frame + macHeader, pnBytes)) { return 0U; }
      frame[1] = static_cast<uint8_t>(frame[1] | fcProtected);
      uint8_t aad[maxAad];
      uint8_t nonce[13];
      const size_t aadLength = ccmpAadNonce(rules, frame, macHeader, pnBytes, aad, nonce);
      uint8_t* const body = frame + macHeader + ccmpHeaderLength;
      const size_t bodyLength = frameLength - macHeader - ccmpHeaderLength;
      (void)ccm(tk, aad, aadLength, nonce, body, bodyLength, body + bodyLength, true);
      return frameLength + ccmpMicLength;
    }

    bool ccmpOpen(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn, CcmFunction ccm, Rules rules = Rules::ByType) {
      if((frameLength < headerLength) || ((frame[1] & fcProtected) == 0U)) { return false; }
      const size_t macHeader = macHeaderLength(frame);
      if(frameLength < macHeader + ccmpHeaderLength + ccmpMicLength) { return false; }
      uint8_t pnBytes[6];
      if(!ccmpHeaderPn(frame + macHeader, pnBytes)) { return false; }
      uint8_t aad[maxAad];
      uint8_t nonce[13];
      const size_t aadLength = ccmpAadNonce(rules, frame, macHeader, pnBytes, aad, nonce);
      uint8_t* const body = frame + macHeader + ccmpHeaderLength;
      const size_t bodyLength = frameLength - macHeader - ccmpHeaderLength - ccmpMicLength;
      uint8_t tag[ccmpMicLength];
      memcpy(tag, body + bodyLength, sizeof(tag));
      if(!ccm(tk, aad, aadLength, nonce, body, bodyLength, tag, false)) {
        return false;
      }
      *pn = pnValue(pnBytes);
      return true;
    }

  }  // namespace

  size_t ccmpProtectManagement(const uint8_t tk[16], uint64_t pn, uint8_t keyId, uint8_t* frame, size_t frameLength) {
    if(frameLength < headerLength) { return 0U; }
    const size_t bodyLength = frameLength - headerLength;
    uint8_t* const header = frame + headerLength;
    memmove(header + ccmpHeaderLength, header, bodyLength);
    header[0] = static_cast<uint8_t>(pn);
    header[1] = static_cast<uint8_t>(pn >> 8);
    header[2] = 0U;
    header[3] = static_cast<uint8_t>(0x20U | ((keyId & 3U) << 6));   // ExtIV
    header[4] = static_cast<uint8_t>(pn >> 16);
    header[5] = static_cast<uint8_t>(pn >> 24);
    header[6] = static_cast<uint8_t>(pn >> 32);
    header[7] = static_cast<uint8_t>(pn >> 40);
    frame[1] = static_cast<uint8_t>(frame[1] | fcProtected);
    return ccmpSeal(tk, frame, frameLength + ccmpHeaderLength, ccmSmall);
  }

  size_t ccmpUnprotectManagement(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn) {
    if(!ccmpOpen(tk, frame, frameLength, pn, ccmSmall)) { return 0U; }
    const size_t bodyLength = frameLength - headerLength - ccmpHeaderLength - ccmpMicLength;
    memmove(frame + headerLength, frame + headerLength + ccmpHeaderLength, bodyLength);
    frame[1] = static_cast<uint8_t>(frame[1] & ~fcProtected);
    return headerLength + bodyLength;
  }

  size_t ccmpEncryptPeer(const uint8_t tk[16], uint8_t* frame, size_t frameLength) { return ccmpSeal(tk, frame, frameLength, ccmSmall, Rules::Data); }

  bool ccmpDecryptPeer(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn) { return ccmpOpen(tk, frame, frameLength, pn, ccmSmall, Rules::Data); }

  size_t ccmpEncrypt(const uint8_t tk[16], uint8_t* frame, size_t frameLength) { return ccmpSeal(tk, frame, frameLength, ccmFast); }

  bool ccmpDecrypt(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn) { return ccmpOpen(tk, frame, frameLength, pn, ccmFast); }

  bool bipVerify(const uint8_t igtk[16], const uint8_t* frame, size_t frameLength, uint16_t* keyId, uint64_t* ipn) {
    if(frameLength < headerLength + mmeLength) { return false; }
    const uint8_t* const mme = frame + frameLength - mmeLength;
    if((mme[0] != mmeElementId) || (mme[1] != mmeBodyLength)) { return false; }
    uint8_t aad[20];
    aad[0] = frame[0];
    aad[1] = static_cast<uint8_t>(frame[1] & ~(fcRetry | fcPowerManagement | fcMoreData));
    memcpy(aad + 2, frame + 4, 18U);
    const uint8_t zeroMic[ccmpMicLength] = { 0U };
    const Chunk chunks[3] = {
      { aad, sizeof(aad) },
      { frame + headerLength, frameLength - headerLength - ccmpMicLength },
      { zeroMic, sizeof(zeroMic) },
    };
    uint8_t mac[16];
    aesCmac128(igtk, chunks, 3U, mac);
    const bool ok = constantTimeEqual(mac, mme + 10, ccmpMicLength);
    *keyId = static_cast<uint16_t>(mme[2] | (static_cast<uint32_t>(mme[3]) << 8U));
    uint64_t value = 0U;
    for(size_t i = 0U; i < 6U; i++) {
      value |= static_cast<uint64_t>(mme[4U + i]) << (8U * i);
    }
    *ipn = value;
    return ok;
  }

  size_t bipProtect(const uint8_t igtk[16], uint16_t keyId, uint64_t ipn, uint8_t* frame, size_t frameLength) {
    uint8_t* const mme = frame + frameLength;
    mme[0] = mmeElementId;
    mme[1] = mmeBodyLength;
    mme[2] = static_cast<uint8_t>(keyId & 0xffU);
    mme[3] = static_cast<uint8_t>(keyId >> 8);
    for(size_t i = 0U; i < 6U; i++) {
      mme[4U + i] = static_cast<uint8_t>(ipn >> (8U * i));
    }
    memset(mme + 10, 0, ccmpMicLength);
    const size_t length = frameLength + mmeLength;
    uint8_t aad[20];
    aad[0] = frame[0];
    aad[1] = static_cast<uint8_t>(frame[1] & ~(fcRetry | fcPowerManagement | fcMoreData));
    memcpy(aad + 2, frame + 4, 18U);
    const Chunk chunks[2] = {
      { aad, sizeof(aad) },
      { frame + headerLength, length - headerLength },
    };
    uint8_t mac[16];
    aesCmac128(igtk, chunks, 2U, mac);
    memcpy(mme + 10, mac, ccmpMicLength);
    return length;
  }

  bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t length) {
    uint8_t diff = 0U;
    for(size_t i = 0U; i < length; i++) {
      diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0U;
  }

  void secureZero(void* data, size_t length) {
    volatile uint8_t* p = static_cast<volatile uint8_t*>(data);
    for(size_t i = 0U; i < length; i++) {
      p[i] = 0U;
    }
  }

} // namespace Esp8266Wpa::Crypto
