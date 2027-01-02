#!/usr/bin/env python3
"""Fuzz the ESP8266's whole connection to its broker: connectivity, MQTT, the core's TLS client and BearSSL together.

fuzz_tls.py ends where the TLS client hands over bytes and fuzz_app.py begins where the MQTT client gets them; this
runs the real code of both, and what opens, judges and reopens the connection, against a broker whose TLS 1.2 and 1.3
are OpenSSL's. The input cuts, changes and slows down the wire between them, lets somebody else answer in the broker's
place and allocations fail. test/fuzz/link/link.cpp lists what must hold:

    python scripts/fuzz_link.py [--seconds 60] [--jobs 4]
    python scripts/fuzz_link.py --replay .pio/fuzz/link/crashes/l1-crash-...

The jobs share one corpus. The container, --here and the exit code are fuzz_wifi.py's.
"""

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

import fuzz_app
import fuzz_stack
import fuzz_wifi

WORK_DIR = fuzz_wifi.WORK_DIR / "link"
CORE_DIR = WORK_DIR / "core"
CORE_PARTS = ("libraries/ESP8266WiFi/src",)
IDENTITIES = 8    # Link::Identity in test/fuzz/link/peer.h

BUILD = """
H=$S/test/fuzz/link; W=core/libraries/ESP8266WiFi/src
rm -rf obj stub tls; mkdir -p obj/br bin stub/lwip stub/include stub/umm_malloc tls/bearssl
# What the core's TLS client includes and this build has in no other way.
for h in osapi.h ets_sys.h debug.h c_types.h mmu_iram.h Updater_Signing.h lwip/opt.h lwip/ip.h lwip/tcp.h lwip/inet.h lwip/netif.h \\
  include/ClientContext.h umm_malloc/umm_malloc.h; do echo '#pragma once' > stub/$h; done
echo '#pragma once
struct HeapSelectIram {}; struct HeapSelectDram {};' > stub/umm_malloc/umm_heap_select.h
echo '#pragma once
#define DBG_MMU_PRINTF(...)
void optimistic_yield(uint32_t intervalUs);' > stub/mmu_iram.h
echo '#pragma once
#include <LittleFS.h>
namespace fs { using FS = LittleFsShim; using ::File; }' > stub/FS.h
cp $W/WiFiClientSecureBearSSL.* $W/BearSSLHelpers.* $W/CertStoreBearSSL.h tls/
cp ../bearssl/inc/*.h tls/bearssl/
export BR="-g -O2 -w -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -I../bearssl/inc -I../bearssl/src"
find ../bearssl/src -name '*.c' ! -name sysrng.c | xargs -P"$(nproc)" -I{} sh -c \\
  'case {} in */ssl/*|*/x509/*) s="-fsanitize=address,undefined,fuzzer-no-link -fno-sanitize=function -fno-sanitize-recover=all";; *) s=;; esac; clang $BR $s -c {} -o obj/br/$(echo {} | tr -d . | tr / _).o'
rm -f obj/br.a; llvm-ar rc obj/br.a obj/br/*.o
export F="-g -O1 -w -std=gnu++17 -fno-omit-frame-pointer -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all \\
  -DNATIVE_TEST -DMQTT_MAX_PACKET_SIZE=1024 -DGIT_COMMIT_COUNT=0 -DGIT_COMMIT_HASH=0 -DGIT_COMMIT_TIME=0 -DGIT_DIRTY=0 \\
  -DBUILD_ENV_NAME=\\"native_test\\" -DBEARSSL_SSL_AEAD_ONLY -DBEARSSL_SSL_NO_X25519 -DCORE_MOCK=1 \\
  -I$H/shim -Istub -Itls -I$S/test/_shims/src -I../arduinojson/src"
for d in $S/lib/*/src; do case $d in *networkHandler*|*resetHandler*|*esp8266*) ;; *) F="$F -I$d";; esac; done
clang++ $F -c $H/link.cpp -o obj/link.o & one=$!
clang++ $F -c $H/peer.cpp -o obj/peer.o & two=$!
{ ls tls/*.cpp $S/lib/common/src/*.cpp $S/lib/configHandler/src/*.cpp $S/lib/haDiscovery/src/*.cpp $S/lib/rtcStore/src/*.cpp $S/lib/bootProgress/src/*.cpp $S/lib/pubSubClient/src/*.cpp;
  ls $S/test/_shims/src/*.cpp | grep -v BDDTest; } | xargs -P"$(nproc)" -I{} sh -c 'case {} in tls/*) n=-fno-sanitize=null;; *) n=;; esac; clang++ $F $n -c {} -o obj/$(basename {}).o'
wait $one; wait $two
clang++ $F -fsanitize=fuzzer -Wl,--wrap=millis obj/*.o obj/br.a -l:libssl.a -l:libcrypto.a -lz -lzstd -o link
"""

RUN = """
mkdir -p corpus crashes
ASAN_OPTIONS=detect_leaks=1 ./link -max_total_time=$2 -max_len=400 -len_control=20 -timeout=60 -rss_limit_mb=2000 -print_final_stats=1 -seed=$1 -reload=30 \\
  -artifact_prefix=crashes/l$1- corpus > log-l$1.txt 2>&1
"""


def seeds() -> dict[str, bytes]:
    """Who answers, and each version, suite and curve; then the wire cut, changed and slow, and too little memory."""
    found = {f"identity-{who}-{version}": bytes([0, 2, 11, who, 12, version, 0, 0, 19, 0, 1]) for who in range(IDENTITIES) for version in (0, 1)}
    found |= {f"tls-{how}": bytes([0, 1, 12, how, 0, 0, 15, 100, 0, 1, 13, how >> 1, 1, 15, 200, 2, 1]) for how in range(32)}
    for version in (0, 1):
        for at in range(50, 2000, 150):
            place = at.to_bytes(2, "little")
            found[f"cut-{version}-{at}"] = bytes([0, 2, 12, version, 0, 0, 0, *place, 19, 0, 1])
            found[f"change-{version}-{at}"] = bytes([0, 2, 12, version, 0, 0, 2, *place, 1, 19, 0, 1])
            found[f"change-back-{version}-{at}"] = bytes([0, 2, 12, version, 0, 0, 3, *place, 1, 19, 0, 1])
        found[f"slow-{version}"] = bytes([0, 1, 12, version, 0, 0, 4, 10, 1, 18, 2, 1, 6, 1, 18, 7, 1, 6, 1])
    found |= {f"memory-{left}": bytes([0, 1, 9, left, 19, 0, 201, 10, 0]) for left in range(12)}
    return found


def fetch_core() -> None:
    """The Wi-Fi library of the pinned core."""
    pin = fuzz_stack.core_pin((fuzz_wifi.PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8"))
    if pin is None:
        sys.exit("fuzz: platformio.ini pins no ESP8266 core commit")
    fuzz_wifi.fetch_commit(CORE_DIR, *pin, CORE_PARTS)


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the whole connection to the broker.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each job runs (default 60)")
    parser.add_argument("--jobs", type=int, default=4, help="how many run side by side (default 4)")
    parser.add_argument("--replay", type=Path, help="run on this input alone")
    parser.add_argument("--here", action="store_true", help="build and run without a container")
    args = parser.parse_args()

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    fuzz_wifi.fetch_bearssl()
    fuzz_app.fetch_json()
    fetch_core()
    engine = [] if args.here else fuzz_wifi.container_command()
    if engine:
        fuzz_wifi.build_image(engine)
    subprocess.run(fuzz_wifi.shell_command(engine, BUILD, directory="link"), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(fuzz_wifi.shell_command(engine, "./link replay", directory="link"), check=False).returncode

    corpus = WORK_DIR / "corpus"
    corpus.mkdir(exist_ok=True)
    for name, data in seeds().items():
        (corpus / f"seed-{name}").write_bytes(data)
    runs = {n: subprocess.Popen(fuzz_wifi.shell_command(engine, RUN, str(n), str(args.seconds), directory="link")) for n in range(1, args.jobs + 1)}
    return fuzz_wifi.report("l", runs, WORK_DIR)


if __name__ == "__main__":
    sys.exit(main())
