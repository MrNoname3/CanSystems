#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libmain eagle_lib.o, in source: the string helpers, and its vsnprintf by way of
// esp8266MainFormat.
#ifndef NONOSDK22x_190703
#error "esp8266MainLib replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "esp8266MainApi.hpp"
#include "esp8266MainFormat.hpp"

extern "C" {
uint32_t divide(uint32_t* n, int base);
int skip_atoi(const char** s);
int ets_vsprintf(char* buf, const char* fmt, va_list args);
int ets_snprintf(char* buf, size_t size, const char* fmt, ...);
char* ets_strcat(char* dst, const char* src);
const char* ets_strrchr(const char* s, int c);
const char* ets_strchr(const char* s, int c);
}

uint32_t divide(uint32_t* n, int base) { return Esp8266Main::Format::divide(n, base); }

int skip_atoi(const char** s) { return Esp8266Main::Format::skipAtoi(s); }

int ets_vsnprintf(char* buf, size_t size, const char* fmt, va_list args) { return Esp8266Main::Format::print(buf, size, fmt, args); }

int ets_vsprintf(char* buf, const char* fmt, va_list args) { return ets_vsnprintf(buf, SIZE_MAX, fmt, args); }

int ets_sprintf(char* buf, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  const int written = ets_vsprintf(buf, fmt, args);
  va_end(args);
  return written;
}

int ets_snprintf(char* buf, size_t size, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  const int written = ets_vsnprintf(buf, size, fmt, args);
  va_end(args);
  return written;
}

char* ets_strcat(char* dst, const char* src) {
  char* tail = dst;
  while(*tail != '\0') { ++tail; }
  do {
    *tail++ = *src;
  } while(*src++ != '\0');
  return dst;
}

// The search starts at the last character, so the terminator itself is never found.
const char* ets_strrchr(const char* s, int c) {
  const char* p = s;
  while(*p != '\0') { ++p; }
  for(--p; p >= s; --p) {
    if(static_cast<uint8_t>(*p) == static_cast<uint32_t>(c)) { return p; }
  }
  return nullptr;
}

const char* ets_strchr(const char* s, int c) {
  const char wanted = static_cast<char>(c);
  for(; *s != '\0'; ++s) {
    if(*s == wanted) { return s; }
  }
  return (wanted == '\0') ? s : nullptr;
}

uint8_t bit_popcount(uint32_t value) {
  uint8_t count = 0U;
  for(; value != 0U; value >>= 1U) { count = static_cast<uint8_t>(count + (value & 1U)); }
  return count;
}

#endif
