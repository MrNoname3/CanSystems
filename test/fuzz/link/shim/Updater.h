#pragma once
// The interfaces the core's signature check implements; nothing here updates anything.
#include <stdint.h>
#include "Arduino.h"

class UpdaterHashClass {
public:
  virtual void begin() = 0;
  virtual void add(const void* data, uint32_t length) = 0;
  virtual void end() = 0;
  virtual int len() = 0;
  virtual const void* hash() = 0;
  virtual const unsigned char* oid() = 0;
};

class UpdaterVerifyClass {
public:
  virtual uint32_t length() = 0;
  virtual bool verify(UpdaterHashClass* hash, const void* signature, uint32_t signatureLen) = 0;
};
