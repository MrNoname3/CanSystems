#pragma once
// The glue includes the sketch's; what it needs here is the clock lwIP sets.
#ifdef __cplusplus
extern "C"
#endif
    int
    net_settimeofday();
