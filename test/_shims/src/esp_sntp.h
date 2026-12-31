#pragma once
// Native-test shim: whether an NTP answer has set the clock.
#include <stdint.h>

enum sntp_sync_status_t : uint8_t {
  SNTP_SYNC_STATUS_RESET = 0U,
  SNTP_SYNC_STATUS_COMPLETED = 1U,
};

inline sntp_sync_status_t fakeSntpStatus = SNTP_SYNC_STATUS_COMPLETED;
inline sntp_sync_status_t sntp_get_sync_status() { return fakeSntpStatus; }
