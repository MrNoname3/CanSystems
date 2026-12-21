#pragma once

// The ESP8266 core ships BearSSL's header as <bearssl/bearssl.h>; the host build takes the same
// pinned BearSSL from lib_deps, whose header sits at the top of its inc/ directory.
#include <bearssl.h>
