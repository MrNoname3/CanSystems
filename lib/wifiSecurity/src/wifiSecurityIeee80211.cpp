#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_ets.o, in source: every global it defines is defined here, so
// the linker never pulls that member in, and one left out fails the link as a duplicate
// (ieee80211_getmgtframe is wifiSecurityEsp8266.cpp's, in front of net80211_getmgtframe).
// Offsets and signatures are those of NONOSDK22x_190703 (wifiSecurityOutput.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "wifiSecurityIeee80211 replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stdint.h>

extern "C" {

void* esf_buf_alloc(void* p, int type, int size);
uint32_t roundup2(uint32_t value, uint32_t multiple);   // the ROM's

// A management frame's buffer, `headroom` bytes for the header and `length` for the body, from
// the pool its size falls in; `*body` is where the body goes.
void* net80211_getmgtframe(uint8_t** body, int headroom, int length) {
  const uint32_t size = roundup2(static_cast<uint32_t>(headroom + length), 4U);
  int type = 5;                                   // up to 64 bytes
  if(size > 256U) {
    type = 6;
  } else if(size >= 65U) {
    type = 4;
  }
  uint8_t* const m = static_cast<uint8_t*>(esf_buf_alloc(nullptr, type, static_cast<int>(size)));
  if(m != nullptr) {
    uint8_t* const buffer = reinterpret_cast<uint8_t*>(reinterpret_cast<uint32_t* const*>(m + 4)[0][1]);
    *body = buffer + headroom;
  }
  return m;
}

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
