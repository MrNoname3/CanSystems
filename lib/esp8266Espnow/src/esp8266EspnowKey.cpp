#include "esp8266EspnowKey.hpp"

#include <pgmspace.h>

#include "esp8266EspnowSdk.hpp"

namespace {

  // The block: + 0 the hardware entry (16 bits), + 8 / + 0x0c the receive packet number, + 0x90 /
  // + 0x94 the transmit one, + 0x98 -> the cipher's operations, + 0xa0 the key, + 0xb0 its length,
  // + 0xb1 the key id, + 0xb2 the hardware entry again.
  constexpr size_t blockSize = 184U;
  constexpr size_t sendNumberOffset = 0x90U;
  constexpr size_t cipherOffset = 0x98U;
  constexpr size_t keyOffset = 0xa0U;
  constexpr size_t lengthOffset = 0xb0U;
  constexpr size_t keyIdOffset = 0xb1U;
  constexpr size_t entryOffset = 0xb2U;
  constexpr uint8_t keyId = 3U;
  constexpr uint32_t algorithmCcmp = 3U;

  alignas(4) const char sourceFile[] PROGMEM = "esp8266EspnowKey.cpp";

  void program(uint8_t* block, uint8_t interface, const uint8_t* mac, const uint8_t* key) {
    memcpy(block + keyOffset, key, Espnow::VendorKey::keyLength);
    (void)ic_set_key(interface, algorithmCcmp, keyId, mac, block[entryOffset], block + keyOffset, Espnow::VendorKey::keyLength);
  }

}  // namespace

namespace Espnow::VendorKey {

  Result install(uint8_t*& block, uint8_t interface, const uint8_t* mac, const uint8_t key[keyLength]) {
    block = static_cast<uint8_t*>(pvPortZalloc(blockSize, sourceFile, __LINE__));
    if(block == nullptr) { return Result::noMemory; }
    const int32_t entry = ieee80211_avs_fetch_key_idx();
    if(entry < 0) {
      vPortFree(block, sourceFile, __LINE__);
      block = nullptr;
      return Result::noEntry;
    }
    Espnow::setField<const uint8_t*>(block, cipherOffset, ccmp);
    block[0] = static_cast<uint8_t>(entry);
    block[entryOffset] = static_cast<uint8_t>(entry);
    block[lengthOffset] = keyLength;
    block[keyIdOffset] = keyId;
    // The packet number is the cipher's nonce, and the key outlives a restart: counting from zero
    // each time would encrypt other data under the same nonces. Receivers take any number; the top
    // two of its 48 bits stay clear, so that it cannot wrap.
    Espnow::setField<uint32_t>(block, sendNumberOffset, phy_get_rand());
    Espnow::setField<uint32_t>(block, sendNumberOffset + 4U, phy_get_rand() & 0x3fffU);
    program(block, interface, mac, key);
    return Result::ok;
  }

  void replace(uint8_t* block, uint8_t interface, const uint8_t* mac, const uint8_t key[keyLength]) {
    ic_remove_key(block[entryOffset]);
    program(block, interface, mac, key);
  }

  void remove(uint8_t*& block) {
    if(block == nullptr) { return; }
    ic_remove_key(block[entryOffset]);
    ieee80211_avs_clear_key_idx(block[entryOffset]);
    wipe(block, blockSize);
    vPortFree(block, sourceFile, __LINE__);
    block = nullptr;
  }

  // Through a volatile pointer, so that the compiler keeps the writes.
  void wipe(void* data, size_t length) {
    volatile uint8_t* const target = static_cast<volatile uint8_t*>(data);
    for(size_t i = 0U; i < length; i++) { target[i] = 0U; }
  }

  const uint8_t* bytes(const uint8_t* block) { return block + keyOffset; }

}  // namespace Espnow::VendorKey
