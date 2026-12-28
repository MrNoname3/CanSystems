#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Esp8266Wpa {

  /// @brief Condenses a source of uncertain quality into random bytes, with an HMAC-DRBG.
  /// @details Each request reads far more words than a seed needs, with the time of each. A part of
  /// the generator's output goes into the seed of the next request, so every seed also depends on
  /// all the earlier ones. The generator itself is wiped, and the kept part does not tell what
  /// was given out before.
  class EntropyPool {
  public:
    using Reader = uint32_t (*)();

    static constexpr size_t wordsPerRequest = 128U;

    /// @param source One word of the source.
    /// @param counter A fast counter.
    constexpr EntropyPool(Reader source, Reader counter) :
      readWord(source),
      readClock(counter) {}

    void generate(uint8_t* out, size_t length);

  private:
    Reader readWord;
    Reader readClock;
    uint8_t carried[32]{};
  };

  /// @brief Fills a buffer from an EntropyPool over the hardware generator.
  void randomBytes(uint8_t* out, size_t length);

}  // namespace Esp8266Wpa
