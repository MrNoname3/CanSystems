#!/usr/bin/env python3
"""Fuzz the ESP8266 Wi-Fi libraries' frame parsers and handshake state machines.

What these read comes off the air from anyone in range, so each of the five targets in
test/fuzz/fuzz_wifi.cpp hands them libFuzzer's frames under ASan and UBSan. The build and the runs
happen in a container (podman or docker) without a network; the corpus, which later runs start
from, and the findings stay in .pio/fuzz. A bench tool, not part of the gate:

    python scripts/fuzz_wifi.py [--seconds 60] [--target N ...]
    python scripts/fuzz_wifi.py --target 1 --replay .pio/fuzz/crashes/t1-crash-...

BearSSL comes from the native tests' dependencies: run those once first. Exits 1 on a finding.
"""

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
SOURCE_DIR = PROJECT_DIR / "test" / "fuzz"
WORK_DIR = PROJECT_DIR / ".pio" / "fuzz"
BEARSSL_DIR = PROJECT_DIR / ".pio" / "libdeps" / "native_test" / "bearssl"
IMAGE = "localhost/cansystems-fuzz"
TARGETS = (1, 2, 3, 4, 5)

BUILD = """
B=/s/.pio/libdeps/native_test/bearssl; W=/s/lib/esp8266Wpa/src; N=/s/lib/esp8266Net80211/src
BR="-g -O2 -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -I$B/inc"
F="$BR -std=c++17 -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all -I/s/test/_shims/src -I$W -I$N"
rm -rf obj; mkdir -p obj/br obj/wifi bin
find $B/src -name '*.c' | xargs -P"$(nproc)" -I{} sh -c "clang -w $BR -fsanitize=address -I$B/src -c {} -o obj/br/\\$(echo {} | tr / _).o"
llvm-ar rc obj/br.a obj/br/*.o
{ for m in ApCipher ApSaQuery Authenticator Crypto Eapol Ie Parse Pmf Policy Sae SaeAuth SaeResponder Supplicant; do
    echo $W/esp8266Wpa$m.cpp; done; ls $N/*Rules.cpp $N/*ScanIe.cpp; } |
  xargs -P"$(nproc)" -I{} sh -c "clang++ $F -c {} -o obj/wifi/\\$(basename {}).o"
for t in "$@"; do echo $t; done | xargs -P"$(nproc)" -I{} \\
  clang++ $F -fsanitize=fuzzer -DFUZZ_TARGET={} /s/test/fuzz/fuzz_wifi.cpp obj/wifi/*.o obj/br.a -o bin/t{}
"""

RUN = """
t=$1; mkdir -p corpus/t$t crashes
./bin/t$t -max_total_time=$2 -max_len=1200 -timeout=20 -rss_limit_mb=900 -print_final_stats=1 \\
  -artifact_prefix=crashes/t$t- corpus/t$t > log-t$t.txt 2>&1
"""


def container_command() -> list[str]:
    """The container engine, reached through the host when this runs inside a flatpak."""
    for engine in ("podman", "docker"):
        if shutil.which(engine):
            return [engine]
    if Path("/.flatpak-info").exists():
        return ["flatpak-spawn", "--host", "podman"]
    sys.exit("fuzz: needs podman or docker")


def shell_command(engine: list[str], script: str, *arguments: str) -> list[str]:
    """`script` in the container: the repository read-only at /s, the work directory at /f."""
    return [*engine, "run", "--rm", "--network=none", "--security-opt", "label=disable",
            "-v", f"{PROJECT_DIR}:/s:ro", "-v", f"{WORK_DIR}:/f", "-w", "/f",
            IMAGE, "sh", "-ec", script, "sh", *arguments]


def summary(log: str) -> str:
    """The last coverage line of a libFuzzer log, and what it found, if anything."""
    lines = log.splitlines()
    coverage = [line for line in lines if "cov:" in line]
    findings = [line for line in lines if line.startswith(("INVARIANT", "SUMMARY")) or "runtime error" in line]
    return "\n  ".join([coverage[-1].strip() if coverage else "no coverage line", *findings])


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the ESP8266 Wi-Fi libraries.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each target runs (default 60)")
    parser.add_argument("--target", type=int, choices=TARGETS, action="append", help="only this one; repeatable")
    parser.add_argument("--replay", type=Path, help="run one target on this input alone")
    args = parser.parse_args()
    targets: list[int] = args.target or list(TARGETS)
    if args.replay and len(targets) != 1:
        parser.error("--replay needs one --target")
    if not BEARSSL_DIR.is_dir():
        sys.exit("fuzz: no BearSSL source; run the native tests once first")

    engine = container_command()
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    subprocess.run([*engine, "build", "-q", "-t", IMAGE, str(SOURCE_DIR)], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(shell_command(engine, BUILD, *map(str, targets)), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(shell_command(engine, './bin/t"$1" replay', str(targets[0])), check=False).returncode

    runs = {t: subprocess.Popen(shell_command(engine, RUN, str(t), str(args.seconds))) for t in targets}
    failed = False
    for target, run in runs.items():
        code = run.wait()
        failed |= code != 0
        print(f"t{target}: {'ok' if code == 0 else f'FAILED ({code})'}\n  {summary((WORK_DIR / f'log-t{target}.txt').read_text())}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
