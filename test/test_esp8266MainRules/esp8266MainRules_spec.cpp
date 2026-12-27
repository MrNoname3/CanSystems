#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "BDDTest.h"
#include "esp8266MainFormat.hpp"
#include "esp8266MainTimerRules.hpp"

namespace {

  namespace Format = Esp8266Main::Format;
  namespace Timer = Esp8266Main::TimerRules;

  char buffer[64];

  int32_t print(size_t size, const char* fmt, ...) {
    memset(buffer, '#', sizeof(buffer));
    va_list args;
    va_start(args, fmt);
    const int32_t length = Format::print(buffer + 1, size, fmt, args);
    va_end(args);
    return length;
  }

  // The length alone, asked for without a buffer.
  int32_t measure(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int32_t length = Format::print(nullptr, 0U, fmt, args);
    va_end(args);
    return length;
  }

  // Whether nothing but the size bytes from buffer + 1 on was written.
  bool inside(size_t size) {
    if(buffer[0] != '#') { return false; }
    for(size_t i = size + 1U; i < sizeof(buffer); i++) {
      if(buffer[i] != '#') { return false; }
    }
    return true;
  }

  bool prints(const char* wanted, int32_t length) { return strcmp(buffer + 1, wanted) == 0 && length == static_cast<int32_t>(strlen(wanted)); }

}  // namespace

bool test_format_as_libc() {
  IT("prints numbers as the C library does, over flags, widths and values");
  const char* const flags[] = { "", "-", "0", "+", " ", "+0", "-+", " 0" };
  const char* const widths[] = { "", "1", "5", "12" };
  const char* const kinds[] = { "d", "u", "x", "X", "hd", "hu" };
  const uint32_t values[] = { 0U, 1U, 9U, 10U, 255U, 65535U, 0x7fffffffU, 0x80000000U, 0xffffffffU };
  for(const char* flag : flags) {
    for(const char* width : widths) {
      for(const char* kind : kinds) {
        const bool isSigned = kind[strlen(kind) - 1U] == 'd';
        if(!isSigned && (strchr(flag, '+') != nullptr || strchr(flag, ' ') != nullptr)) { continue; }
        char fmt[16];
        (void)snprintf(fmt, sizeof(fmt), "%%%s%s%s", flag, width, kind);
        // cppcheck-suppress useStlAlgorithm ; each value is its own assertion
        for(const uint32_t value : values) {
          char wanted[32];
          (void)snprintf(wanted, sizeof(wanted), fmt, value);
          IS_TRUE(prints(wanted, print(40U, fmt, value)));
        }
      }
    }
  }
  END_IT
}

bool test_format_text() {
  IT("prints characters, strings, a star width, percent signs and unknown conversions");
  IS_TRUE(prints("a|  b|c  |", print(40U, "%c|%3c|%-3c|", 'a', 'b', 'c')));
  IS_TRUE(prints("ab|   ab|ab   |", print(40U, "%s|%5s|%-5s|", "ab", "ab", "ab")));
  IS_TRUE(prints("   7|7   |", print(40U, "%*d|%*d|", 4, 7, -4, 7)));
  IS_TRUE(prints("<NULL>", print(40U, "%s", static_cast<const char*>(nullptr))));
  IS_TRUE(prints("100%", print(40U, "%d%%", 100)));
  IS_TRUE(prints("%q", print(40U, "%q")));
  IS_TRUE(prints("%", print(40U, "%")));
  END_IT
}

bool test_format_bounds() {
  IT("never writes past the size it is given, and returns the whole length");
  for(size_t size = 1U; size < 30U; size++) {
    IS_EQUAL(print(size, "%s %08x %-6d|", "text", 0xbeefU, -5), 21);
    IS_TRUE(inside(size));
    IS_TRUE(strlen(buffer + 1) == ((size < 22U) ? size - 1U : 21U));
  }
  END_IT
}

bool test_format_no_room() {
  IT("writes nothing at all for size 0, with a buffer or without");
  IS_EQUAL(print(0U, "%s", "text"), 4);
  IS_TRUE(inside(0U));
  IS_EQUAL(measure("%s %*d", "text", 6, -5), 11);
  END_IT
}

bool test_format_unbounded() {
  IT("takes SIZE_MAX as no bound");
  IS_TRUE(prints("0000002a", print(SIZE_MAX, "%08x", 42U)));
  END_IT
}

bool test_timer_ticks() {
  IT("turns times into ticks exactly, below half the counter's range");
  for(uint64_t us = 0U; us <= Timer::maxUs; us += (us < 5000U) ? 1U : 104729U) { IS_TRUE(Timer::ticksOfUs(static_cast<uint32_t>(us)) == us * 5U); }
  for(uint64_t ms = 0U; ms <= Timer::maxMsSlow; ms += (ms < 20000U) ? 1U : 1009U) { IS_TRUE(Timer::slowTicksOfMs(static_cast<uint32_t>(ms)) == ms * 625U / 2U); }
  IS_TRUE(Timer::ticksOfUs(Timer::maxUs) < 0x80000000U);
  IS_TRUE(Timer::ticksOfUs(Timer::maxMs * 1000U) < 0x80000000U);
  IS_EQUAL(Timer::slowTicksOfMs(Timer::maxMsSlow), 2147170937U);
  END_IT
}

bool test_timer_due() {
  IT("finds a time due from its tick on, across the counter's wrap");
  IS_FALSE(Timer::due(101U, 100U));
  IS_TRUE(Timer::due(100U, 100U));
  IS_TRUE(Timer::due(99U, 100U));
  IS_FALSE(Timer::due(5U, 0xfffffff0U));
  IS_TRUE(Timer::due(0xfffffff0U, 5U));
  END_IT
}

int main() {
  SUITE("Esp8266MainRules");
  test_format_as_libc();
  test_format_text();
  test_format_bounds();
  test_format_no_room();
  test_format_unbounded();
  test_timer_ticks();
  test_timer_due();
  FINISH
}
