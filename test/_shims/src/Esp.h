#pragma once
// Native-test shim for the one thing the libraries ask of the cores' ESP object on the host.
#include <stdint.h>

class EspClass {
public:
  [[nodiscard]] uint32_t getFreeSketchSpace() const { return freeSketchSpace_; }
  void setFreeSketchSpace(uint32_t space) { freeSketchSpace_ = space; }   // test control

private:
  uint32_t freeSketchSpace_ = 1024U * 1024U;
};

inline EspClass ESP;
