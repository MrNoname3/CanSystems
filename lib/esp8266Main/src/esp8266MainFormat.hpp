#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/// @brief The text formatting behind the SDK's ets_vsnprintf(): %c %s %p %d %i %u %x %X with the
/// flags - + space 0, a width and the qualifiers h and l. There is no precision, and %o prints hex,
/// as in the SDK.

namespace Esp8266Main::Format {

  /// @brief Writes at most size bytes, the terminator included; nothing at all for size 0. A size
  /// that reaches past the end of the address space, such as SIZE_MAX, is no bound.
  /// @return The length of the whole text, whether it fitted or not.
  int32_t print(char* buf, size_t size, const char* fmt, va_list args);

  /// @brief Takes the last digit off n in base 10, or 16 for any other base, and returns it.
  uint32_t divide(uint32_t* n, int32_t base);

  /// @brief Reads a decimal number and moves s past it.
  int32_t skipAtoi(const char** s);

}  // namespace Esp8266Main::Format
