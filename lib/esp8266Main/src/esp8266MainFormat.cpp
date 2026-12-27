#include "esp8266MainFormat.hpp"

namespace Esp8266Main::Format {

  namespace {

    constexpr uint32_t zeroPad = 1U;
    constexpr uint32_t sign = 2U;
    constexpr uint32_t plus = 4U;
    constexpr uint32_t space = 8U;
    constexpr uint32_t left = 0x10U;
    constexpr uint32_t special = 0x20U;
    constexpr uint32_t large = 0x40U;

    constexpr char nullString[] = "<NULL>";

    // Writes one character at str when it is still inside the buffer; the caller moves str on.
    void put(char* str, const char* end, char c) {
      if(str < end) { *str = c; }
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

    // The width a * takes from the arguments: a negative one left-aligns.
    int32_t argumentWidth(int32_t width, uint32_t& flags) {
      if(width >= 0) { return width; }
      flags |= left;
      return -width;
    }

    // The value of an h number: its low 16 bits, signed for a signed conversion.
    uint32_t shortNumber(uint32_t num, uint32_t flags) {
      if((flags & sign) != 0U) { return static_cast<uint32_t>(static_cast<int16_t>(num)); }
      return num & 0xffffU;
    }

    // The base of a number's conversion character, whose own flags are added; 0 for any other.
    int32_t numberBase(char conversion, uint32_t& flags) {
      switch(conversion) {
        case 'o': return 8;
        case 'X': flags |= large; return 16;
        case 'x': return 16;
        case 'd':
        case 'i': flags |= sign; return 10;
        case 'u': return 10;
        default: return 0;
      }
    }

    // A %c field: the character padded with spaces to width, on the left unless flags say left.
    char* charField(char* str, const char* end, char c, int32_t width, uint32_t flags) {
      if((flags & left) == 0U) {
        while(--width > 0) { put(str++, end, ' '); }
      }
      put(str++, end, c);
      while(--width > 0) { put(str++, end, ' '); }
      return str;
    }

    // A %s field: the string, or "<NULL>" for a null one, padded with spaces to width.
    char* stringField(char* str, const char* end, const char* s, int32_t width, uint32_t flags) {
      if(s == nullptr) { s = nullString; }
      int32_t len = 0;
      while(s[len] != '\0') { ++len; }
      if((flags & left) == 0U) {
        while(len < width--) { put(str++, end, ' '); }
      }
      for(int32_t i = 0; i < len; ++i) { put(str++, end, *s++); }
      while(len < width) {
        put(str++, end, ' ');
        --width;
      }
      return str;
    }

    // A %d, %u, %x or %p field: the number in base, padded to size.
    char* number(char* str, const char* end, uint32_t num, int32_t base, int32_t size, uint32_t type) {
      if((type & left) != 0U) { type &= ~zeroPad; }
      const char signChar = takeSign(num, type);
      char tmp[16];
      int32_t count = 0;
      do {
        tmp[count++] = digit(divide(&num, base), type);
      } while(num != 0U);
      size -= count;
      if((type & (zeroPad | left)) == 0U) {
        if(signChar != '\0' && size > 0) { --size; }
        while(size-- > 0) { put(str++, end, ' '); }
      }
      if(signChar != '\0') {
        --size;
        put(str++, end, signChar);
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

    // A %p field: hex, in eight digits when no width is given.
    char* pointerField(char* str, const char* end, uint32_t address, int32_t width, uint32_t flags) {
      return (width == -1) ? number(str, end, address, 16, 8, flags | zeroPad) : number(str, end, address, 16, width, flags);
    }

  }  // namespace

  uint32_t divide(uint32_t* n, int32_t base) {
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

  int32_t skipAtoi(const char** s) {
    int32_t value = 0;
    while(**s >= '0' && **s <= '9') { value = value * 10 + *((*s)++) - '0'; }
    return value;
  }

  int32_t print(char* buf, size_t size, const char* fmt, va_list args) {
    char* str = buf;
    // Past the last place; a size that reaches past the address space bounds nothing.
    const uintptr_t room = UINTPTR_MAX - reinterpret_cast<uintptr_t>(buf);
    const char* const end = (size > room) ? reinterpret_cast<const char*>(UINTPTR_MAX) : buf + size;
    for(; *fmt != '\0'; ++fmt) {
      if(*fmt != '%') {
        put(str++, end, *fmt);
        continue;
      }
      ++fmt;
      uint32_t flags = parseFlags(fmt);
      int32_t fieldWidth = -1;                      // none given
      if(*fmt >= '0' && *fmt <= '9') {
        fieldWidth = skipAtoi(&fmt);
      } else if(*fmt == '*') {
        ++fmt;
        fieldWidth = argumentWidth(va_arg(args, int32_t), flags);
      }
      char qualifier = '\0';
      if(*fmt == 'h' || *fmt == 'l') { qualifier = *fmt++; }

      switch(*fmt) {
        case 'c':
          str = charField(str, end, static_cast<char>(va_arg(args, int32_t)), fieldWidth, flags);
          continue;
        case 's':
          str = stringField(str, end, va_arg(args, const char*), fieldWidth, flags);
          continue;
        case 'p':
          str = pointerField(str, end, reinterpret_cast<uintptr_t>(va_arg(args, void*)), fieldWidth, flags);
          continue;
        case '%':
          put(str++, end, '%');
          continue;
        default:
          break;
      }
      const int32_t base = numberBase(*fmt, flags);
      if(base == 0) {
        put(str++, end, '%');
        if(*fmt == '\0') { break; }
        put(str++, end, *fmt);
        continue;
      }
      uint32_t num = va_arg(args, uint32_t);
      if(qualifier == 'h') { num = shortNumber(num, flags); }
      str = number(str, end, num, base, fieldWidth, flags);
    }
    if(size != 0U) { *((str < end) ? str : buf + size - 1) = '\0'; }  // NOLINT(clang-analyzer-optin.core.FixedAddressDereference): the caller's buffer
    return static_cast<int32_t>(str - buf);
  }

}  // namespace Esp8266Main::Format
