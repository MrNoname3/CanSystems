#pragma once
// Included ahead of every source of lwIP's and the DHCP server: their calloc() and free() are the harness's.
#include <stdlib.h>
#include <string.h>
#ifdef __cplusplus
#include <cstdlib>
extern "C" {
#endif
void* net_calloc(size_t count, size_t size);
void net_free(void* block);
#ifdef __cplusplus
}
#endif
#define calloc net_calloc
#define free net_free
