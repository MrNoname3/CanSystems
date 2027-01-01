#pragma once
#include "Arduino.h"

namespace esp8266::polledTimeout {
  /// @brief True from the moment the time is over.
  class oneShotMs final {
  public:
    explicit oneShotMs(uint32_t timeout) :
      timeout(timeout) {}
    operator bool() const { return (millis() - start) >= timeout; }

  private:
    uint32_t timeout;
    uint32_t start = millis();
  };
}  // namespace esp8266::polledTimeout
