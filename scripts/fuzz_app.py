#!/usr/bin/env python3
"""Fuzz what the application itself reads from outside: the libraries above the Wi-Fi stack.

The libraries run as the native tests build them, around the shims of test/_shims. ASan and UBSan
watch, and test/fuzz/fuzz_app.cpp aborts when an outcome is one that must not happen. A target is:

    1 the MQTT client, with a broker that says anything    4 the configuration files, and Base64
    2 the messages, and the file transfer they carry       5 the 433 MHz receiver
    3 the CAN bus, with a firmware update that is disturbed   6 the pump's commands and sensors

    python scripts/fuzz_app.py [--seconds 60] [--target N ...]
    python scripts/fuzz_app.py --target 2 --replay .pio/fuzz/app/crashes/a2-crash-...

The container, --here and the exit code are scripts/fuzz_wifi.py's.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

import fuzz_wifi

WORK_DIR = fuzz_wifi.WORK_DIR / "app"
JSON_DIR = fuzz_wifi.WORK_DIR / "arduinojson"
JSON_URL = "https://github.com/bblanchon/ArduinoJson.git"
JSON_PIN = re.compile(r"bblanchon/ArduinoJson@(\d+\.\d+\.\d+)")
TARGETS = (1, 2, 3, 4, 5, 6)

BUILD = """
export F="-g -O1 -w -std=gnu++17 -fno-omit-frame-pointer -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all \\
  -DNATIVE_TEST -DMQTT_MAX_PACKET_SIZE=1024 -DGIT_COMMIT_COUNT=0 -DGIT_COMMIT_HASH=0 -DGIT_COMMIT_TIME=0 -DGIT_DIRTY=0 -DPROGRAM_MEMORY_SIZE=32256 \\
  -DMASTER_CAN_ADDRESS=10U -DBUILD_ENV_NAME=\\"native_test\\" -I$S/test/_shims/src -I../arduinojson/src"
skip='connectivity|networkHandler|resetHandler|wdtHandler|appBootstrap|RCSwitch|SPIFlash|ds18b20Reader|esp8266'
for d in $S/lib/*/src; do echo $d | grep -qE "/($skip)" || F="$F -I$d"; done
rm -rf obj; mkdir -p obj bin
{ ls $S/lib/*/src/*.cpp | grep -vE "/($skip)"; ls $S/test/_shims/src/*.cpp | grep -v BDDTest; } |
  xargs -P"$(nproc)" -I{} sh -c 'clang++ $F -c {} -o obj/$(basename {}).o'
for t in "$@"; do echo $t; done | xargs -P"$(nproc)" -I{} \\
  sh -c 'clang++ $F -fsanitize=fuzzer -DFUZZ_TARGET={} $S/test/fuzz/fuzz_app.cpp obj/*.o -o bin/a{}'
"""

RUN = """
t=$1; mkdir -p corpus/a$t crashes
./bin/a$t -max_total_time=$2 -max_len=1500 -timeout=20 -rss_limit_mb=1500 -print_final_stats=1 \\
  -artifact_prefix=crashes/a$t- corpus/a$t > log-a$t.txt 2>&1
"""


def json_version(config: str) -> str | None:
    """The ArduinoJson version that platformio.ini pins, or None."""
    match = JSON_PIN.search(config)
    return match.group(1) if match is not None else None


def fetch_json() -> None:
    """The ArduinoJson release platformio.ini pins, unless it is there already."""
    version = json_version((fuzz_wifi.PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8"))
    if version is None:
        sys.exit("fuzz: platformio.ini pins no ArduinoJson")
    stamp = JSON_DIR / ".fetched"
    if stamp.exists() and stamp.read_text(encoding="utf-8") == version:
        return
    shutil.rmtree(JSON_DIR, ignore_errors=True)
    subprocess.run(["git", "-c", "advice.detachedHead=false", "clone", "-q", "--depth=1", "--branch", f"v{version}",
                    JSON_URL, str(JSON_DIR)], check=True)
    stamp.write_text(version, encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the application's libraries.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each target runs (default 60)")
    parser.add_argument("--target", type=int, choices=TARGETS, action="append", help="only this one; repeatable")
    parser.add_argument("--replay", type=Path, help="run one target on this input alone")
    parser.add_argument("--here", action="store_true", help="build and run without a container")
    args = parser.parse_args()
    targets: list[int] = args.target or list(TARGETS)
    if args.replay and len(targets) != 1:
        parser.error("--replay needs one --target")

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    fetch_json()
    engine = [] if args.here else fuzz_wifi.container_command()
    if engine:
        fuzz_wifi.build_image(engine)
    subprocess.run(fuzz_wifi.shell_command(engine, BUILD, *map(str, targets), directory="app"), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(fuzz_wifi.shell_command(engine, './bin/a"$1" replay', str(targets[0]), directory="app"), check=False).returncode

    runs = {t: subprocess.Popen(fuzz_wifi.shell_command(engine, RUN, str(t), str(args.seconds), directory="app")) for t in targets}
    return fuzz_wifi.report("a", runs, WORK_DIR)


if __name__ == "__main__":
    sys.exit(main())
