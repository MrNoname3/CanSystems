#pragma once
// LittleFS's runtime checks without the file, function and expression text assert() keeps, the
// function names in RAM: a failed check panics through abort(), whose stack dump still locates it.
#include <stdlib.h>
#define LFS_ASSERT(test) ((test) ? (void)0 : abort())
