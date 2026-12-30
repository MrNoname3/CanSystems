#!/usr/bin/env python3
"""Fuzz the TLS client of the ESP8266 devices, BearSSL's for TLS 1.2 and 1.3.

test/fuzz/fuzz_tls.cpp plays a server that does everything right except to have the key of an
acceptable certificate, and sends any message, altered in any way. ASan and UBSan watch, and the
harness aborts when the client connects to it, or when anything but a genuine server's data comes
out of a connection. The first job begins with every single byte of a handshake altered, one by one:

    python scripts/fuzz_tls.py [--seconds 60] [--jobs 4]
    python scripts/fuzz_tls.py --replay .pio/fuzz/tls/crashes/s1-crash-...

The jobs share one corpus. The BearSSL, the container, --here and the exit code are fuzz_wifi.py's.
"""

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

import fuzz_wifi

WORK_DIR = fuzz_wifi.WORK_DIR / "tls"

BUILD = """
B=../bearssl
export BR="-g -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -I$B/inc -w" CHECKED="-O1 -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all -fno-sanitize=function"
rm -rf obj; mkdir -p obj
# The parsers and state machines are watched; the arithmetic below them only has to be fast.
find $B/src -name '*.c' | xargs -P"$(nproc)" -I{} \\
  sh -c 'case {} in */ssl/*|*/x509/*|*/codec/*) o=$CHECKED;; *) o=-O2;; esac; clang $BR $o -I../bearssl/src -c {} -o obj/$(basename {} .c).o'
clang++ $BR $CHECKED -std=gnu++17 -fsanitize=fuzzer $S/test/fuzz/fuzz_tls.cpp obj/*.o -o tls
"""

RUN = """
mkdir -p corpus crashes
[ $1 != 1 ] || export FAULTS=1
./tls -max_total_time=$2 -max_len=$((300 + $1 % 4 * 700)) -len_control=20 -use_value_profile=$(($1 % 2)) -timeout=20 -rss_limit_mb=1500 \\
  -reload=5 -print_final_stats=1 -artifact_prefix=crashes/s$1- corpus > log-s$1.txt 2>&1
"""


# fuzz_tls.cpp's choices, in the order of a whole handshake, each message ending in AS_IS: not altered, in one record.
AS_IS = bytes(6)
HELLO, RETRY, EXTENSIONS, REQUEST, FINISHED = b"\0" + AS_IS, b"\1\6\0\24" + AS_IS, b"\2" + AS_IS, b"\3" + AS_IS, b"\6" + AS_IS + b"\0"
HELLO_12, HELLO_DONE_12, KEYS_12, FINISHED_12 = b"\7\0" + AS_IS, b"\11" + AS_IS, b"\12", b"\13" + AS_IS
CHAINS = 11
IMPOSTOR_MODES = 16
TLS_12_ALLOWED = 0


def seeds() -> dict[str, bytes]:
    """Whole handshakes of the impostor, each refused only at its last steps, and some use of a genuine connection."""
    found: dict[str, bytes] = {}
    for chain in range(CHAINS):
        certificates, verify, exchange = bytes([4, chain]) + AS_IS, bytes([5, chain, 0]) + AS_IS, bytes([8, chain]) + AS_IS
        mode = bytes([chain])
        found[f"whole-{chain}"] = mode + HELLO + EXTENSIONS + certificates + verify + FINISHED
        found[f"retry-{chain}"] = mode + RETRY + HELLO + EXTENSIONS + certificates + verify + FINISHED
        found[f"tls12-{chain}"] = bytes([TLS_12_ALLOWED]) + HELLO_12 + certificates + exchange + HELLO_DONE_12 + KEYS_12 + FINISHED_12
    found["no-verify"] = bytes([1]) + HELLO + EXTENSIONS + bytes([4, 0]) + AS_IS + FINISHED
    found["no-certificate"] = bytes([1]) + HELLO + EXTENSIONS + FINISHED
    found["asks-for-one"] = bytes([1]) + HELLO + EXTENSIONS + REQUEST + bytes([4, 0]) + AS_IS + bytes([5, 0, 0]) + AS_IS + FINISHED
    for mode in range(IMPOSTOR_MODES):
        found[f"in-use-{mode}"] = bytes([IMPOSTOR_MODES + mode, 0, 4, *b"data", 0, 0, 1, 1, 3, 9, 0, 2, *b"ok", 0, 5])
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the TLS client.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each job runs (default 60)")
    parser.add_argument("--jobs", type=int, default=4, help="how many run side by side (default 4)")
    parser.add_argument("--replay", type=Path, help="run on this input alone")
    parser.add_argument("--here", action="store_true", help="build and run without a container")
    args = parser.parse_args()

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    fuzz_wifi.fetch_bearssl()
    engine = [] if args.here else fuzz_wifi.container_command()
    if engine:
        fuzz_wifi.build_image(engine)
    subprocess.run(fuzz_wifi.shell_command(engine, BUILD, directory="tls"), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(fuzz_wifi.shell_command(engine, "./tls replay", directory="tls"), check=False).returncode

    corpus = WORK_DIR / "corpus"
    corpus.mkdir(exist_ok=True)
    for name, data in seeds().items():
        (corpus / f"seed-{name}").write_bytes(data)
    runs = {n: subprocess.Popen(fuzz_wifi.shell_command(engine, RUN, str(n), str(args.seconds), directory="tls")) for n in range(1, args.jobs + 1)}
    return fuzz_wifi.report("s", runs, WORK_DIR)


if __name__ == "__main__":
    sys.exit(main())
