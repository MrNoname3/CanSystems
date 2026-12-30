#!/usr/bin/env python3
"""Fuzz the ESP8266's TCP/IP stack: lwIP 2 behind the core's glue, and the core's DHCP server.

fuzz_stack.py ends where a frame is handed to lwIP; this begins there. lwIP is the version the
pinned core builds its archives from, with the same patches, and test/fuzz/net/net.cpp gives it
frames, raw or well formed around the input's bytes, calls of the application, time and failing
allocations. ASan and UBSan watch, and the harness aborts when TCP hands over other bytes than the
peer sent, a window or a queue leaves its bounds, or the clock is set by anything but the answer
to a request:

    python scripts/fuzz_net.py [--seconds 60] [--jobs 4]
    python scripts/fuzz_net.py --replay .pio/fuzz/net/crashes/n1-crash-...

The jobs share one corpus. The container, --here and the exit code are fuzz_wifi.py's.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

import fuzz_stack
import fuzz_wifi

WORK_DIR = fuzz_wifi.WORK_DIR / "net"
CORE_DIR = WORK_DIR / "core"
BUILDER_DIR = WORK_DIR / "builder"
LWIP_DIR = WORK_DIR / "lwip"
CORE_PARTS = ("tools/sdk/include", "tools/sdk/lwip2/include", "tools/sdk/lwip2/patches", "cores/esp8266")
BUILDER_PATH = "tools/sdk/lwip2/builder"
BUILDER_URL = "https://github.com/d-a-v/esp82xx-nonos-linklayer.git"
LWIP_URL = "https://github.com/lwip-tcpip/lwip.git"
LWIP_COMMITS = {"STABLE-2_1_3_RELEASE": "6ca936f6b588cee702c638eee75c2436e6cf75de"}   # what the builder calls it: the commit

BUILD = """
H=$S/test/fuzz/net; T=tree; C=core
rm -rf $T obj; mkdir -p obj; cp -r builder $T; rm -rf $T/lwip2-src; cp -r lwip $T/lwip2-src
cp $C/tools/sdk/lwip2/include/lwip-*.h $T/glue-lwip/   # what the builder generates
patch -s -d $T -p1 < $C/tools/sdk/lwip2/patches/builder.patch
cp $C/tools/sdk/lwip2/patches/lwip2-src/*.patch $T/patches/
for p in $T/patches/*.patch; do patch -s -d $T/lwip2-src -p1 < $p; done
# The interrupt level is a register of the chip's, and the clock is the harness's.
sed -i 's/^#define lwip_xt_rsil.*/#define lwip_xt_rsil(l) (l)/; s/^#define lwip_xt_wsr_ps.*/#define lwip_xt_wsr_ps(s) ((void)(s))/' $T/glue/glue.h
sed -i 's/settimeofday(/net_settimeofday(/' $T/glue-lwip/arduino/lwipopts.h
export F="-m32 -g -O1 -w -fno-omit-frame-pointer -fno-sanitize-recover=all -fsanitize=address,undefined,fuzzer-no-link \\
  -fno-sanitize=function,alignment -D__ets__ -DICACHE_FLASH -DLWIP_OPEN_SRC -DLWIP_BUILD -DUSE_OPTIMIZE_PRINTF -DTARGET=arduino \\
  -DARDUINO=1 -DTCP_MSS=1460 -DLWIP_FEATURES=1 -DLWIP_IPV6=0 -DESP8266 -I$S/test/fuzz/stack/shim -I$H/shim \\
  -I$T/glue -I$T/glue-lwip -I$T/glue-lwip/arduino -I$T/lwip2-src/src/include -I$C/tools/sdk/include -I$C/cores/esp8266"
L=$T/lwip2-src/src
ls $L/netif/ethernet.c $L/core/*.c $L/core/ipv4/*.c $L/apps/sntp/*.c $T/glue-lwip/lwip-git.c |
  xargs -P"$(nproc)" -I{} sh -c 'clang $F -include '$H'/heap.h -std=gnu99 -c {} -o obj/$(basename {} .c).o'
clang++ $F -include $H/heap.h -std=gnu++17 -c $C/cores/esp8266/LwipDhcpServer.cpp -o obj/dhcps.o
stack=$(ls obj/*.o)
clang++ $F -std=gnu++17 -c $H/net.cpp -o obj/net.o
clang++ -m32 -g -fsanitize=address -c $H/first.cpp -o obj/first.o
clang++ -m32 -g -fsanitize=address -c $H/last.cpp -o obj/last.o
# first.o and last.o go around lwIP: a snapshot is what lies between them.
clang++ $F -fuse-ld=bfd -fsanitize=fuzzer obj/first.o $stack obj/last.o obj/net.o -o net
"""

RUN = fuzz_stack.OPTIONS + """
mkdir -p corpus crashes
for f in $S/test/fuzz/net/findings/*; do [ ! -f "$f" ] || ./net "$f"; done > log-n$1.txt 2>&1
./net -max_total_time=$2 -max_len=$((300 + $1 % 4 * 500)) -len_control=20 -timeout=10 -rss_limit_mb=1500 -reload=5 \\
  -print_final_stats=1 -artifact_prefix=crashes/n$1- corpus >> log-n$1.txt 2>&1
"""

REPLAY = fuzz_stack.OPTIONS + "; VERBOSE=1 ./net replay"


def lwip_commit(makefile: str) -> str | None:
    """The commit of the lwIP version that the builder's Makefile.defs names, or None when it is not known here."""
    match = re.search(r"^UPSTREAM_VERSION\s*=\s*(\S+)", makefile, re.MULTILINE)
    return LWIP_COMMITS.get(match.group(1)) if match is not None else None


def fetch_sources() -> None:
    """The pinned core, the lwIP builder that commit of it names, and the lwIP that builder names."""
    pin = fuzz_stack.core_pin((fuzz_wifi.PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8"))
    if pin is None:
        sys.exit("fuzz: platformio.ini pins no ESP8266 core commit")
    fuzz_wifi.fetch_commit(CORE_DIR, *pin, CORE_PARTS)
    builder = subprocess.run(["git", "-C", str(CORE_DIR), "rev-parse", f"HEAD:{BUILDER_PATH}"], capture_output=True, text=True, check=True)
    fuzz_wifi.fetch_commit(BUILDER_DIR, BUILDER_URL, builder.stdout.strip())
    commit = lwip_commit((BUILDER_DIR / "makefiles/Makefile.defs").read_text(encoding="utf-8"))
    if commit is None:
        sys.exit("fuzz: the lwIP builder names a version that LWIP_COMMITS does not have")
    fuzz_wifi.fetch_commit(LWIP_DIR, LWIP_URL, commit)


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the ESP8266's TCP/IP stack.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each job runs (default 60)")
    parser.add_argument("--jobs", type=int, default=4, help="how many run at once (default 4)")
    parser.add_argument("--replay", type=Path, help="run on this input alone, printing what goes on")
    parser.add_argument("--here", action="store_true", help="build and run without a container")
    args = parser.parse_args()

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    fetch_sources()
    engine = [] if args.here else fuzz_wifi.container_command()
    if engine:
        fuzz_wifi.build_image(engine)
    subprocess.run(fuzz_wifi.shell_command(engine, BUILD, directory="net"), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(fuzz_wifi.shell_command(engine, REPLAY, directory="net"), check=False).returncode

    runs = {j: subprocess.Popen(fuzz_wifi.shell_command(engine, RUN, str(j), str(args.seconds), directory="net"))
            for j in range(1, args.jobs + 1)}
    return fuzz_wifi.report("n", runs, WORK_DIR)


if __name__ == "__main__":
    sys.exit(main())
