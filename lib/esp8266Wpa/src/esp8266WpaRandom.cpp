#include "esp8266WpaRandom.hpp"

#include <bearssl/bearssl.h>

#include "esp8266WpaCrypto.hpp"

namespace Esp8266Wpa {

  void EntropyPool::generate(uint8_t* out, size_t length) {
    constexpr size_t batch = 16U;
    static_assert((wordsPerRequest % batch) == 0U, "whole batches only");
    uint32_t sample[2U * batch];
    br_hmac_drbg_context drbg;
    br_hmac_drbg_init(&drbg, &br_sha256_vtable, carried, sizeof(carried));
    for(size_t done = 0U; done < wordsPerRequest; done += batch) {
      for(size_t i = 0U; i < batch; i++) {
        sample[2U * i] = readWord();
        sample[(2U * i) + 1U] = readClock();
      }
      br_hmac_drbg_update(&drbg, sample, sizeof(sample));
    }
    br_hmac_drbg_generate(&drbg, out, length);
    br_hmac_drbg_generate(&drbg, carried, sizeof(carried));
    Crypto::secureZero(&drbg, sizeof(drbg));
    Crypto::secureZero(sample, sizeof(sample));
  }

}  // namespace Esp8266Wpa
