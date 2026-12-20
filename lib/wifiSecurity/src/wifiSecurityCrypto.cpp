#include "wifiSecurityCrypto.hpp"

#include <string.h>

#include <bearssl/bearssl.h>

namespace WifiSecurity::Crypto {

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

    // One AES-128 block through the constant-time implementation, forward or inverse.
    void aesBlock128(const uint8_t key[16], const uint8_t in[aesBlock], uint8_t out[aesBlock], bool decrypt) {
      uint8_t iv[aesBlock] = { 0U };
      memcpy(out, in, aesBlock);
      if(decrypt) {
        br_aes_ct_cbcdec_keys keys;
        br_aes_ct_cbcdec_init(&keys, key, 16U);
        br_aes_ct_cbcdec_run(&keys, iv, out, aesBlock);
        secureZero(&keys, sizeof(keys));
      } else {
        br_aes_ct_cbcenc_keys keys;
        br_aes_ct_cbcenc_init(&keys, key, 16U);
        br_aes_ct_cbcenc_run(&keys, iv, out, aesBlock);
        secureZero(&keys, sizeof(keys));
      }
    }

    void cmacSubkey(uint8_t k[aesBlock]) {
      const uint8_t carry = static_cast<uint8_t>(k[0] >> 7);
      for(size_t i = 0U; i + 1U < aesBlock; i++) {
        k[i] = static_cast<uint8_t>((static_cast<uint32_t>(k[i]) << 1U) | (static_cast<uint32_t>(k[i + 1U]) >> 7U));
      }
      k[aesBlock - 1U] = static_cast<uint8_t>((static_cast<uint32_t>(k[aesBlock - 1U]) << 1U) ^ ((carry != 0U) ? 0x87U : 0U));
    }

    // The CCMP additional authentication data and nonce of a management frame (12.5.3.3.3-4).
    void ccmpAadNonce(const uint8_t* frame, const uint8_t pn[6], uint8_t aad[22], uint8_t nonce[13]) {
      aad[0] = frame[0];
      aad[1] = static_cast<uint8_t>((frame[1] & ~(fcRetry | fcPowerManagement | fcMoreData)) | fcProtected);
      memcpy(aad + 2, frame + 4, 18U);              // A1, A2, A3
      aad[20] = static_cast<uint8_t>(frame[22] & 0x0fU);   // fragment number only
      aad[21] = 0U;
      nonce[0] = 0x10U;                             // management frame, priority 0
      memcpy(nonce + 1, frame + 10, 6U);            // A2
      for(size_t i = 0U; i < 6U; i++) {
        nonce[7U + i] = pn[5U - i];                 // PN5 first
      }
    }

    bool ccmRun(const uint8_t tk[16], const uint8_t aad[22], const uint8_t nonce[13], uint8_t* data, size_t length, uint8_t* tag, bool encrypt) {
      br_aes_ct_ctrcbc_keys keys;
      br_ccm_context ccm;
      br_aes_ct_ctrcbc_init(&keys, tk, 16U);
      br_ccm_init(&ccm, &keys.vtable);
      bool ok = br_ccm_reset(&ccm, nonce, 13U, 22U, length, ccmpMicLength) != 0;
      if(ok) {
        br_ccm_aad_inject(&ccm, aad, 22U);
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
    br_aes_ct_cbcenc_keys keys;
    br_aes_ct_cbcenc_init(&keys, key, 16U);
    uint8_t k1[aesBlock] = { 0U };
    uint8_t iv[aesBlock] = { 0U };
    br_aes_ct_cbcenc_run(&keys, iv, k1, sizeof(k1));    // L = AES(K, 0)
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
          memset(iv, 0, sizeof(iv));
          br_aes_ct_cbcenc_run(&keys, iv, state, sizeof(state));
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
    memset(iv, 0, sizeof(iv));
    br_aes_ct_cbcenc_run(&keys, iv, state, sizeof(state));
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

  size_t ccmpProtectManagement(const uint8_t tk[16], uint64_t pn, uint8_t keyId, uint8_t* frame, size_t frameLength) {
    if(frameLength < headerLength) { return 0U; }
    const size_t bodyLength = frameLength - headerLength;
    uint8_t pnBytes[6];
    for(size_t i = 0U; i < 6U; i++) {
      pnBytes[i] = static_cast<uint8_t>(pn >> (8U * i));    // PN0 first
    }
    uint8_t* const header = frame + headerLength;
    memmove(header + ccmpHeaderLength, header, bodyLength);
    header[0] = pnBytes[0];
    header[1] = pnBytes[1];
    header[2] = 0U;
    header[3] = static_cast<uint8_t>(0x20U | ((keyId & 3U) << 6));   // ExtIV
    header[4] = pnBytes[2];
    header[5] = pnBytes[3];
    header[6] = pnBytes[4];
    header[7] = pnBytes[5];
    frame[1] = static_cast<uint8_t>(frame[1] | fcProtected);
    uint8_t aad[22];
    uint8_t nonce[13];
    ccmpAadNonce(frame, pnBytes, aad, nonce);
    uint8_t* const body = header + ccmpHeaderLength;
    (void)ccmRun(tk, aad, nonce, body, bodyLength, body + bodyLength, true);
    return frameLength + ccmpHeaderLength + ccmpMicLength;
  }

  size_t ccmpUnprotectManagement(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn) {
    if(frameLength < headerLength + ccmpHeaderLength + ccmpMicLength) { return 0U; }
    if((frame[1] & fcProtected) == 0U) { return 0U; }
    const uint8_t* const header = frame + headerLength;
    if((header[3] & 0x20U) == 0U) { return 0U; }    // ExtIV must be set
    const uint8_t pnBytes[6] = { header[0], header[1], header[4], header[5], header[6], header[7] };
    uint64_t value = 0U;
    for(size_t i = 0U; i < 6U; i++) {
      value |= static_cast<uint64_t>(pnBytes[i]) << (8U * i);
    }
    uint8_t aad[22];
    uint8_t nonce[13];
    ccmpAadNonce(frame, pnBytes, aad, nonce);
    const size_t bodyLength = frameLength - headerLength - ccmpHeaderLength - ccmpMicLength;
    uint8_t* const body = frame + headerLength + ccmpHeaderLength;
    uint8_t tag[ccmpMicLength];
    memcpy(tag, body + bodyLength, sizeof(tag));
    if(!ccmRun(tk, aad, nonce, body, bodyLength, tag, false)) {
      return 0U;
    }
    memmove(frame + headerLength, body, bodyLength);
    frame[1] = static_cast<uint8_t>(frame[1] & ~fcProtected);
    *pn = value;
    return headerLength + bodyLength;
  }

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

} // namespace WifiSecurity::Crypto
