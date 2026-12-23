#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libmain eagle_lib.o, in source: every global it defines is defined here, so the linker
// never pulls that member in. A small vsnprintf and the string helpers around it, as the SDK has
// them: no precision, %o printed in hex (divide() knows bases 10 and 16 only), and the "<NULL>"
// string read from the boot ROM's data.
#ifndef NONOSDK22x_190703
#error "esp8266MainLib replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
size_t ets_strlen(const char* s);

uint32_t divide(uint32_t* n, int base);
int skip_atoi(const char** s);
int ets_vsnprintf(char* buf, size_t size, const char* fmt, va_list args);
int ets_vsprintf(char* buf, const char* fmt, va_list args);
int ets_sprintf(char* buf, const char* fmt, ...);
int ets_snprintf(char* buf, size_t size, const char* fmt, ...);
char* ets_strcat(char* dst, const char* src);
const char* ets_strrchr(const char* s, int c);
const char* ets_strchr(const char* s, int c);
uint8_t bit_popcount(uint32_t value);
}

namespace {

  constexpr uint32_t zeroPad = 1U;
  constexpr uint32_t sign = 2U;
  constexpr uint32_t plus = 4U;
  constexpr uint32_t space = 8U;
  constexpr uint32_t left = 0x10U;
  constexpr uint32_t special = 0x20U;
  constexpr uint32_t large = 0x40U;

  const char* const nullString = reinterpret_cast<const char*>(0x3fffd870U);

  // Writes one character at str when it is still inside the buffer; the caller moves str on.
  void put(char* str, const char* end, char c) {
    if(str <= end) { *str = c; }
  }

  // The digit of a value below 16, upper case when type asks for it.
  char digit(uint32_t value, uint32_t type) {
    if(value < 10U) { return static_cast<char>('0' + value); }
    return static_cast<char>((((type & large) != 0U) ? 'A' : 'a') + (value - 10U));
  }

  // The sign a signed conversion of num writes; a negative num is made its magnitude.
  char takeSign(uint32_t& num, uint32_t type) {
    if((type & sign) == 0U) { return '\0'; }
    if(static_cast<int32_t>(num) < 0) {
      num = 0U - num;
      return '-';
    }
    if((type & plus) != 0U) { return '+'; }
    return ((type & space) != 0U) ? ' ' : '\0';
  }

  // The flag characters from fmt on; fmt is left on the first character that is not one.
  uint32_t parseFlags(const char*& fmt) {
    uint32_t flags = 0U;
    for(;; ++fmt) {
      if(*fmt == '-') {
        flags |= left;
      } else if(*fmt == '+') {
        flags |= plus;
      } else if(*fmt == ' ') {
        flags |= space;
      } else if(*fmt == '#') {
        flags |= special;
      } else if(*fmt == '0') {
        flags |= zeroPad;
      } else {
        return flags;
      }
    }
  }

  // The field width from fmt on, -1 when none is given; a negative * width left-aligns.
  int parseWidth(const char*& fmt, va_list& args, uint32_t& flags) {
    if(*fmt >= '0' && *fmt <= '9') { return skip_atoi(&fmt); }
    if(*fmt != '*') { return -1; }
    ++fmt;
    const int width = va_arg(args, int);
    if(width >= 0) { return width; }
    flags |= left;
    return -width;
  }

  // A %c field: the character padded with spaces to width, on the left unless flags say left.
  char* charField(char* str, const char* end, char c, int width, uint32_t flags) {
    if((flags & left) == 0U) {
      while(--width > 0) { put(str++, end, ' '); }
    }
    put(str++, end, c);
    while(--width > 0) { put(str++, end, ' '); }
    return str;
  }

  // A %s field: the string, or the ROM's "<NULL>" for a null one, padded with spaces to width.
  char* stringField(char* str, const char* end, const char* s, int width, uint32_t flags) {
    if(s == nullptr) { s = nullString; }
    const int len = static_cast<int>(ets_strlen(s));
    if((flags & left) == 0U) {
      while(len < width--) { put(str++, end, ' '); }
    }
    for(int i = 0; i < len; ++i) { put(str++, end, *s++); }  // NOLINT(clang-analyzer-optin.core.FixedAddressDereference): "<NULL>" is the ROM's
    while(len < width) {
      put(str++, end, ' ');
      --width;
    }
    return str;
  }

  // The sign is counted out of the width only where it is written, so a field cut off by the end
  // of the buffer pads one more.
  char* number(char* str, const char* end, uint32_t num, int base, int size, uint32_t type) {
    if((type & left) != 0U) { type &= ~zeroPad; }
    const char signChar = takeSign(num, type);
    char tmp[16];
    int count = 0;
    do {
      tmp[count++] = digit(divide(&num, base), type);
    } while(num != 0U);
    size -= count;
    if((type & (zeroPad | left)) == 0U) {
      if(signChar != '\0' && size > 0) { --size; }
      while(size-- > 0) { put(str++, end, ' '); }
    }
    if(signChar != '\0') {
      if(str <= end) {
        --size;
        *str = signChar;
      }
      ++str;
    }
    if((type & left) == 0U) {
      const char pad = ((type & zeroPad) != 0U) ? '0' : ' ';
      while(size-- > 0) { put(str++, end, pad); }
    }
    while(count-- > 0) { put(str++, end, tmp[count]); }
    while(size > 0) {
      put(str++, end, ' ');
      --size;
    }
    return str;
  }

} // namespace

uint32_t divide(uint32_t* n, int base) {
  uint32_t remainder = 0U;
  if(base == 10) {
    remainder = *n % 10U;
    *n /= 10U;
  } else {
    remainder = *n & 0xfU;
    *n >>= 4U;
  }
  return remainder;
}

int skip_atoi(const char** s) {
  int value = 0;
  while(**s >= '0' && **s <= '9') { value = value * 10 + *((*s)++) - '0'; }
  return value;
}

int ets_vsnprintf(char* buf, size_t size, const char* fmt, va_list args) {
  char* str = buf;
  const char* end = buf + size - 1;
  if(end < buf) { end = reinterpret_cast<const char*>(UINTPTR_MAX); }
  for(; *fmt != '\0'; ++fmt) {
    if(*fmt != '%') {
      put(str++, end, *fmt);
      continue;
    }
    ++fmt;
    uint32_t flags = parseFlags(fmt);
    int fieldWidth = parseWidth(fmt, args, flags);
    char qualifier = '\0';
    if(*fmt == 'h' || *fmt == 'l') { qualifier = *fmt++; }

    int base = 10;
    switch(*fmt) {
      case 'c':
        str = charField(str, end, static_cast<char>(va_arg(args, int)), fieldWidth, flags);
        continue;
      case 's':
        str = stringField(str, end, va_arg(args, const char*), fieldWidth, flags);
        continue;
      case 'p':
        if(fieldWidth == -1) {
          fieldWidth = 8;
          flags |= zeroPad;
        }
        str = number(str, end, reinterpret_cast<uintptr_t>(va_arg(args, void*)), 16, fieldWidth, flags);
        continue;
      case '%':
        put(str++, end, '%');
        continue;
      case 'o':
        base = 8;
        break;
      case 'X':
        flags |= large;
        base = 16;
        break;
      case 'x':
        base = 16;
        break;
      case 'd':
      case 'i':
        flags |= sign;
        break;
      case 'u':
        break;
      default:
        put(str++, end, '%');
        if(*fmt != '\0') {
          put(str++, end, *fmt);
        } else {
          --fmt;
        }
        continue;
    }
    uint32_t num = 0U;
    if(qualifier == 'h') {
      num = static_cast<uint16_t>(va_arg(args, int));
      if((flags & sign) != 0U) { num = static_cast<uint32_t>(static_cast<int16_t>(num)); }
    } else {
      num = va_arg(args, uint32_t);
    }
    str = number(str, end, num, base, fieldWidth, flags);
  }
  if(str <= end) {
    *str = '\0';
  } else {
    *const_cast<char*>(end) = '\0';
  }
  return static_cast<int>(str - buf);
}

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
