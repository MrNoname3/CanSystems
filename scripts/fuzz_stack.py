#!/usr/bin/env python3
"""Fuzz the whole ESP8266 Wi-Fi stack, built for the PC around an imitated chip.

Where scripts/fuzz_wifi.py calls the parsers one by one, this builds every source of the Wi-Fi
libraries but the PHY's as a 32-bit program. test/fuzz/stack/world.cpp stands for the chip
(registers, boot ROM, heap, tasks, time) and air.cpp for the others on the air, and an input is a
list of what happens: frames, answers bent on their way, calls of the SDK, time, failures. ASan
and UBSan watch, and air.cpp aborts when an unprotected frame gets where it must not. Each input
runs twice, with other bytes in the memory nobody has written, and has to send the same frames.
In some inputs the MAC interrupts a task between any two of its instructions. A scenario is where
an input starts:

    0 a station joining a WPA2 network    3 a soft AP with a WPA2 client
    1 a station on a WPA2 network         4 a station on a network, with ESP-NOW peers
    2 a station on a WPA3 network         5 a soft AP with ESP-NOW peers, waiting to be paired
    6 a soft AP with a WPA3 client        7 a station on a WPA3 network without hash-to-element
    8 a station on a WPA2 network and a soft AP with a client at once, with ESP-NOW peers

    python scripts/fuzz_stack.py [--seconds 60] [--scenario N ...]
    python scripts/fuzz_stack.py --scenario 1 --replay .pio/fuzz/stack/crashes/s1-crash-...

The container, --here and the exit code are fuzz_wifi.py's. The inputs in test/fuzz/stack/findings
each once ended in a finding, and run first. A replay prints what goes on. What the harness does
not see is a stack that runs clean but delivers nothing: that takes a board.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

import fuzz_wifi

STACK_DIR = fuzz_wifi.SOURCE_DIR / "stack"
WORK_DIR = fuzz_wifi.WORK_DIR / "stack"
CORE_DIR = fuzz_wifi.WORK_DIR / "core"
CORE_PIN = re.compile(r"framework-arduinoespressif8266@(https://\S+?\.git)#([0-9a-f]{40})\b")
CORE_PARTS = ("tools/sdk/include", "tools/sdk/lwip2/include", "cores/esp8266", "variants/generic")
LIBRARIES = ("Wpa", "Net80211", "Pp", "Main", "Espnow", "Phy")
SCENARIOS = (0, 1, 2, 3, 4, 5, 6, 7, 8)

# The chip's 0x3fexxxxx and 0x3ffxxxxx addresses are AddressSanitizer's shadow on i386: they move here.
CHIP_ADDRESS = re.compile(r"0x3f([ef])(?!fffff)([0-9a-fA-F]{5})")

# A pooled frame is handed out with what the harness wants in it, not with the last frame's bytes.
POOL_HOOKS = (
    ("extern \"C\" {\n\nvoid* esf_buf_alloc(", "extern \"C\" {\nvoid fuzzFill(uint8_t*, uint32_t);\n\nvoid* esf_buf_alloc("),
    ("      buffer->control[0] |= controlSmall;\n", "      buffer->control[0] |= controlSmall;\n      fuzzFill(buffer->data, smallLength);\n"),
)

# Where the MAC's side of a register write is imitated: (what the source says, what the build gets).
MAC_HOOKS = (
    ("extern \"C\" {",
     "extern \"C\" {\nvoid fuzzGiveBack(uint8_t*, uint32_t);\nvoid fuzzTransmit(uint32_t);\nvoid fuzzNoTransmit(uint32_t);"),
    ("((descriptor->control & sizeMask) << lengthShift);\n      blocks",
     "((descriptor->control & sizeMask) << lengthShift);\n      fuzzGiveBack(descriptor->buffer, descriptor->control & sizeMask);\n      blocks"),
    ("  txEnabled[index]++;\n", "  txEnabled[index]++;\n  fuzzTransmit(index);\n"),
    ("  reg(address) |= 0x40000000U;\n}", "  reg(address) |= 0x40000000U;\n  fuzzTransmit(queue);\n}"),
    ("void IRAM_ATTR wDev_DisableTransmit(uint32_t index) {",
     "void IRAM_ATTR wDev_DisableTransmit(uint32_t index) { fuzzNoTransmit(index);"),
    ("void IRAM_ATTR wDev_ClearWaitingQueue(uint32_t queue) {",
     "void IRAM_ATTR wDev_ClearWaitingQueue(uint32_t queue) { fuzzNoTransmit(queue);"),
)

BUILD = """
H=$S/test/fuzz/stack; C=../core; export BR="-DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -I../bearssl/inc"
export F="-m32 -g -O1 -w -std=gnu++17 -fno-exceptions -fno-rtti -fno-omit-frame-pointer -fno-sanitize-recover=all \\
  -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize=function,vptr -DESP8266 -DARDUINO_ARCH_ESP8266 -D__ets__ \\
  -DICACHE_FLASH -DNONOSDK22x_190703=1 -DF_CPU=160000000L -DARDUINO=10805 -DLWIP_OPEN_SRC -DTCP_MSS=1460 -DLWIP_FEATURES=1 \\
  -DLWIP_IPV6=0 -DMMU_IRAM_SIZE=0x8000 -DMMU_ICACHE_SIZE=0x8000 $BR -I$H/shim -I$H -Isrc -I$C/tools/sdk/include \\
  -I$C/tools/sdk/lwip2/include -I$C/cores/esp8266 -I$C/variants/generic"
# The stack's allocations go to the imitated heap; the harness's own stay the PC's.
export R="--redefine-sym malloc=fz_malloc --redefine-sym calloc=fz_calloc --redefine-sym free=fz_free \\
  --redefine-sym _ZnwjRKSt9nothrow_t=fz_new --redefine-sym _ZnajRKSt9nothrow_t=fz_new --redefine-sym _ZdlPvj=fz_delete \\
  --redefine-sym _ZdaPv=fz_free --redefine-sym _ZdlPv=fz_free"
rm -rf obj; mkdir -p obj/br obj/stack obj/own
find ../bearssl/src -name '*.c' | xargs -P"$(nproc)" -I{} sh -c 'clang -m32 -w -g -O2 $BR -I../bearssl/src -c {} -o obj/br/$(echo {} | tr /. __).o'
llvm-ar rc obj/br.a obj/br/*.o
ls src/*.cpp | grep -v Phy | xargs -P"$(nproc)" -I{} sh -c 'o=obj/stack/$(basename {} .cpp).o; clang++ $F -c {} -o $o && llvm-objcopy $R $o'
ls $H/*.cpp | xargs -P"$(nproc)" -I{} sh -c 'clang++ $F -c {} -o obj/own/$(basename {} .cpp).o'
# What neither the stack, the harness, BearSSL nor the C library has (the PHY, the rest of the
# core) becomes a function that does nothing and returns 0.
system=$(for l in libc.so.6 libm.so.6 libstdc++.so.6; do clang++ -m32 -print-file-name=$l; done)
llvm-nm obj/stack/*.o obj/own/*.o | awk '/ [TDBRVWG] / { print $3 }' | sort -u > defined
{ llvm-nm obj/br.a; llvm-nm -D $system; } 2>/dev/null | awk 'NF == 3 { sub("@.*", "", $3); print $3 }' | sort -u > library
llvm-nm obj/stack/*.o obj/own/*.o | awk '/ U / { print $2 }' | sort -u | comm -23 - defined | comm -23 - library |
  grep -vE '^(__asan|__ubsan|__sanitizer|__sancov|_GLOBAL|__dso_handle|__umoddi3|__udivdi3|__divdi3|__stack|LLVMFuzzer|__start|__stop)' > missing || true
{ echo '#include <stdint.h>'; sed 's/.*/extern "C" uint32_t &() { return 0U; }/' missing; } > stubs.cpp
clang++ -m32 -w -c stubs.cpp -o obj/stubs.o
# first.o and last.o go around the stack: a snapshot is what lies between them.
clang++ -m32 -g -fuse-ld=bfd -fsanitize=address,undefined,fuzzer -fno-sanitize=function,vptr obj/own/first.o obj/stack/*.o \\
  obj/own/behind.o obj/own/air.o obj/own/last.o obj/own/world.o obj/stubs.o obj/br.a -o stack
"""

OPTIONS = "export ASAN_OPTIONS=handle_abort=1:detect_leaks=0:print_legend=0 UBSAN_OPTIONS=print_stacktrace=1"

RUN = OPTIONS + """
export SCENARIO=$1; mkdir -p corpus/s$1 crashes
for f in $S/test/fuzz/stack/findings/s$1-*; do [ ! -f "$f" ] || ./stack "$f"; done > log-s$1.txt 2>&1
./stack -max_total_time=$2 -max_len=600 -len_control=20 -timeout=10 -rss_limit_mb=1500 -print_final_stats=1 \\
  -artifact_prefix=crashes/s$1- corpus/s$1 >> log-s$1.txt 2>&1
"""

REPLAY = OPTIONS + '; SCENARIO=$1 VERBOSE=1 ./stack replay'


def core_pin(config: str) -> tuple[str, str] | None:
    """The repository and commit of the ESP8266 core that platformio.ini pins, or None."""
    match = CORE_PIN.search(config)
    return (match.group(1), match.group(2)) if match is not None else None


def fetch_core() -> None:
    """The headers of the pinned core; its libraries and tools stay out."""
    pin = core_pin((fuzz_wifi.PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8"))
    if pin is None:
        sys.exit("fuzz: platformio.ini pins no ESP8266 core commit")
    fuzz_wifi.fetch_commit(CORE_DIR, *pin, CORE_PARTS)


def for_the_pc(name: str, source: str) -> str:
    """A source of the stack as the PC build compiles it. A text that is no longer there is an error."""
    source = CHIP_ADDRESS.sub(r"0x50\1\2", source)
    source = re.sub(r'asm volatile\("rsr\.\w+ %0" : "=a"\(([^;]*)\)\);', r"\1 = 0U;", source)
    if name == "esp8266Wpa.cpp":
        source = re.sub(r'\nasm\(R"\(.*?\)"\);', "\n", source, flags=re.DOTALL)
        source = re.sub(r"\blink\b", "wpaLink", source)   # unistd.h has a link()
    if name == "esp8266MainFlash.cpp":
        source = re.sub(r"while\(\(?spi0[^;{]*\{\s*\}", "{}", source)   # the flash controller is always done
    hooks = {"esp8266PpWdev.cpp": MAC_HOOKS, "esp8266PpEsfBuf.cpp": POOL_HOOKS}.get(name, ())
    for old, new in hooks:
        if old not in source:
            sys.exit(f"fuzz: {name} no longer has: {old}")
        source = source.replace(old, new, 1)
    if "*randomRegister" in source:   # a new number at each read
        source = '#include <stdint.h>\nextern "C" uint32_t fuzzRandom();\n' + source.replace("*randomRegister", "fuzzRandom()")
    return source


def copy_sources() -> None:
    target = WORK_DIR / "src"
    shutil.rmtree(target, ignore_errors=True)
    target.mkdir(parents=True)
    for library in LIBRARIES:
        for path in sorted((fuzz_wifi.PROJECT_DIR / f"lib/esp8266{library}/src").iterdir()):
            (target / path.name).write_text(for_the_pc(path.name, path.read_text(encoding="utf-8")), encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the whole ESP8266 Wi-Fi stack.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each scenario runs (default 60)")
    parser.add_argument("--scenario", type=int, choices=SCENARIOS, action="append", help="only this one; repeatable")
    parser.add_argument("--replay", type=Path, help="run one scenario on this input alone, printing what goes on")
    parser.add_argument("--here", action="store_true", help="build and run without a container")
    args = parser.parse_args()
    scenarios: list[int] = args.scenario or list(SCENARIOS)
    if args.replay and len(scenarios) != 1:
        parser.error("--replay needs one --scenario")

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    fuzz_wifi.fetch_bearssl()
    fetch_core()
    copy_sources()
    engine = [] if args.here else fuzz_wifi.container_command()
    if engine:
        fuzz_wifi.build_image(engine)
    subprocess.run(fuzz_wifi.shell_command(engine, BUILD, directory="stack"), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(fuzz_wifi.shell_command(engine, REPLAY, str(scenarios[0]), directory="stack"), check=False).returncode

    runs = {s: subprocess.Popen(fuzz_wifi.shell_command(engine, RUN, str(s), str(args.seconds), directory="stack")) for s in scenarios}
    return fuzz_wifi.report("s", runs, WORK_DIR)


if __name__ == "__main__":
    sys.exit(main())
