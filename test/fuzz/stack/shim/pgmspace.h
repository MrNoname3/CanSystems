#pragma once
// The program memory of a PC is its memory.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define PROGMEM
#define PGM_P const char*
#define PSTR(s) (s)
#define FPSTR(s) (s)
#define pgm_read_byte(p) (*(const uint8_t*)(p))
#define pgm_read_word(p) (*(const uint16_t*)(p))
#define pgm_read_dword(p) (*(const uint32_t*)(p))
#define pgm_read_ptr(p) (*(const void* const*)(p))
#define pgm_read_byte_near pgm_read_byte
#define pgm_read_dword_near pgm_read_dword
#define memcpy_P memcpy
#define memcmp_P memcmp
#define strcpy_P strcpy
#define strlen_P strlen
#define strcmp_P strcmp
#define strncmp_P strncmp
#define printf_P printf
