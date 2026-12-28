#include <array>
#include <set>

#include "BDDTest.h"
#include "esp8266WpaRandom.hpp"

namespace {

  using Esp8266Wpa::EntropyPool;
  using Key = std::array<uint8_t, 32>;

  size_t reads;
  size_t oddRead;                                 // This word, or this time, has one bit set; the rest are 0.
  uint32_t now;

  uint32_t stuckWord() { return (reads++ == oddRead) ? 1U : 0U; }
  uint32_t stuckClock() { return now; }

  Key request(EntropyPool& pool) {
    Key key{};
    pool.generate(key.data(), key.size());
    return key;
  }

  Key firstRequest(size_t odd, uint32_t time) {
    reads = 0U;
    oddRead = odd;
    now = time;
    EntropyPool pool(stuckWord, stuckClock);
    return request(pool);
  }

  bool test_repeated_requests_differ() {
    IT("gives new bytes each time, even from a source that is stuck");
    oddRead = SIZE_MAX;
    now = 0U;
    EntropyPool pool(stuckWord, stuckClock);
    std::set<Key> keys;
    for(size_t i = 0U; i < 50U; i++) { keys.insert(request(pool)); }
    IS_TRUE(keys.size() == 50U);
    END_IT
  }

  bool test_history_matters() {
    IT("depends on what the source gave to earlier requests");
    reads = 0U;
    oddRead = 5U;
    now = 0U;
    EntropyPool one(stuckWord, stuckClock);
    EntropyPool other(stuckWord, stuckClock);
    (void)request(one);
    oddRead = SIZE_MAX;
    (void)request(other);
    IS_TRUE(request(one) != request(other));
    END_IT
  }

  bool test_every_word_matters() {
    IT("uses every word that it reads, and the time");
    std::set<Key> keys{ firstRequest(SIZE_MAX, 0U), firstRequest(SIZE_MAX, 1U) };
    IS_TRUE(reads == EntropyPool::wordsPerRequest);
    for(size_t i = 0U; i < EntropyPool::wordsPerRequest; i++) { keys.insert(firstRequest(i, 0U)); }
    IS_TRUE(keys.size() == EntropyPool::wordsPerRequest + 2U);
    END_IT
  }

}  // namespace

int main() {
  SUITE("Esp8266WpaRandom");
  test_repeated_requests_differ();
  test_history_matters();
  test_every_word_matters();
  FINISH
}
