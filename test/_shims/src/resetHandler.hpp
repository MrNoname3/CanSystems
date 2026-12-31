#pragma once
// Native-test shim for resetHandler (lib_ignored for native_test). restartMCU() must NOT actually
// terminate the test process, so it records the call instead; tests assert on restartCount.
#include <stdint.h>

class ResetHandler {
public:
  static void restartMCU() { ++restartCount; }
  [[nodiscard]] static bool isWdtReset() { return wdtReset; }
  [[nodiscard]] static uint8_t getResetReason() { return 0U; }

  static inline int32_t restartCount = 0;
  static inline bool wdtReset = false;                              // Whether the watchdog caused the last start.
  static void resetState() {
    restartCount = 0;
    wdtReset = false;
  }

  ResetHandler() = delete;
};
