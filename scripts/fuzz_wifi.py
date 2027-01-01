#!/usr/bin/env python3
"""Fuzz the ESP8266 Wi-Fi libraries' frame parsers and handshake state machines.

What these read comes off the air from anyone in range, so each of the six targets in
test/fuzz/fuzz_wifi.cpp hands them libFuzzer's frames under ASan and UBSan. The build and the runs
happen in a container (podman or docker) without a network, or with --here on this machine, which
then needs clang with libFuzzer; the corpus, which later runs start from, and the findings stay in
.pio/fuzz. Not part of the gate; .github/workflows/fuzz.yml runs it weekly:

    python scripts/fuzz_wifi.py [--seconds 60] [--target N ...]
    python scripts/fuzz_wifi.py --target 1 --replay .pio/fuzz/crashes/t1-crash-...

BearSSL is the commit the native tests pin, fetched on the first run. Exits 1 on a finding.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

from bearssl_pin import native_pin

PROJECT_DIR = Path(__file__).resolve().parent.parent
SOURCE_DIR = PROJECT_DIR / "test" / "fuzz"
WORK_DIR = PROJECT_DIR / ".pio" / "fuzz"
BEARSSL_DIR = WORK_DIR / "bearssl"
BEARSSL_URL = "https://github.com/MrNoname3/bearssl-esp8266.git"
IMAGE = "localhost/cansystems-fuzz"
TARGETS = (1, 2, 3, 4, 5, 6)

BUILD = """
B=bearssl; W=$S/lib/esp8266Wpa/src; N=$S/lib/esp8266Net80211/src
BR="-g -O2 -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -I$B/inc"
F="$BR -std=c++17 -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all -I$S/test/_shims/src -I$W -I$N"
rm -rf obj; mkdir -p obj/br obj/wifi bin
find $B/src -name '*.c' | xargs -P"$(nproc)" -I{} sh -c "clang -w $BR -fsanitize=address -I$B/src -c {} -o obj/br/\\$(echo {} | tr / _).o"
llvm-ar rc obj/br.a obj/br/*.o
{ for m in ApCipher ApSaQuery Authenticator Crypto DataFilter Eapol Ie Parse Pmf Policy Sae SaeAuth SaeResponder Supplicant; do
    echo $W/esp8266Wpa$m.cpp; done; ls $N/*Rules.cpp $N/*ScanIe.cpp; } |
  xargs -P"$(nproc)" -I{} sh -c "clang++ $F -c {} -o obj/wifi/\\$(basename {}).o"
for t in "$@"; do echo $t; done | xargs -P"$(nproc)" -I{} \\
  clang++ $F -fsanitize=fuzzer -DFUZZ_TARGET={} $S/test/fuzz/fuzz_wifi.cpp obj/wifi/*.o obj/br.a -o bin/t{}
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


def fetch_commit(directory: Path, url: str, commit: str, parts: tuple[str, ...] = ()) -> None:
    """Checks out `commit` of `url` in `directory`, or only its `parts`, unless it is there already."""
    git = ["git", "-C", str(directory)]
    subprocess.run(["git", "init", "-q", str(directory)], check=True)
    if subprocess.run([*git, "rev-parse", "-q", "--verify", "HEAD"], capture_output=True, text=True, check=False).stdout.strip() == commit:
        return
    if parts:
        subprocess.run([*git, "sparse-checkout", "set", *parts], check=True)
    subprocess.run([*git, "fetch", "-q", "--depth=1", "--filter=blob:none", url, commit], check=True)
    subprocess.run([*git, "checkout", "-q", "--force", commit], check=True)


def fetch_bearssl() -> None:
    """The BearSSL commit platformio.ini pins for the native tests."""
    pin = native_pin((PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8"))
    if pin is None:
        sys.exit("fuzz: platformio.ini pins no BearSSL commit")
    fetch_commit(BEARSSL_DIR, BEARSSL_URL, pin)


def build_image(engine: list[str]) -> None:
    subprocess.run([*engine, "build", "-q", "-t", IMAGE, str(SOURCE_DIR)], check=True, stdout=subprocess.DEVNULL)


def shell_command(engine: list[str], script: str, *arguments: str, directory: str = ".") -> list[str]:
    """`script` in `directory` of the work directory, the repository's path in $S: in the container, where the
    repository is read-only, or on this machine when there is no engine."""
    if not engine:
        return ["env", "-C", str(WORK_DIR / directory), f"S={PROJECT_DIR}", "sh", "-ec", script, "sh", *arguments]
    return [*engine, "run", "--rm", "--network=none", "--security-opt", "label=disable",
            "-v", f"{PROJECT_DIR}:/s:ro", "-v", f"{WORK_DIR}:/f", "-w", f"/f/{directory}", "-e", "S=/s",
            IMAGE, "sh", "-ec", script, "sh", *arguments]


def summary(log: str) -> str:
    """The last coverage line of a libFuzzer log, and what it found, if anything, with the input that does it."""
    lines = log.splitlines()
    coverage = [line for line in lines if "cov:" in line]
    findings = [line for line in lines if line.startswith(("INVARIANT", "SUMMARY", "Base64:")) or "runtime error" in line]
    return "\n  ".join([coverage[-1].strip() if coverage else "no coverage line", *findings])


def searched(log: str) -> bool:
    """Whether the run got past replaying its corpus, which a large one on a slow machine may prevent: INITED
    is logged after the replay, DONE at the end, each with the number of inputs run so far."""
    inited, done = (re.findall(rf"^#(\d+)\s+{mark}\b", log, re.MULTILINE) for mark in ("INITED", "DONE"))
    return bool(inited and done) and int(done[-1]) > int(inited[-1])


def report(prefix: str, runs: dict[int, "subprocess.Popen[bytes]"], directory: Path) -> int:
    """Waits for the runs and prints each one's summary from its log in `directory`. 1 when any has
    failed, or has tried nothing beyond its corpus."""
    failed = False
    for number, run in runs.items():
        code = run.wait()
        log = (directory / f"log-{prefix}{number}.txt").read_text(encoding="utf-8", errors="replace")
        outcome = f"FAILED ({code})" if code != 0 else "ok" if searched(log) else "NO SEARCH: the corpus alone took all the time"
        failed |= outcome != "ok"
        print(f"{prefix}{number}: {outcome}\n  {summary(log)}")
    return 1 if failed else 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Fuzz the ESP8266 Wi-Fi libraries.")
    parser.add_argument("--seconds", type=int, default=60, help="how long each target runs (default 60)")
    parser.add_argument("--target", type=int, choices=TARGETS, action="append", help="only this one; repeatable")
    parser.add_argument("--replay", type=Path, help="run one target on this input alone")
    parser.add_argument("--here", action="store_true", help="build and run without a container")
    args = parser.parse_args()
    targets: list[int] = args.target or list(TARGETS)
    if args.replay and len(targets) != 1:
        parser.error("--replay needs one --target")

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    fetch_bearssl()
    engine = [] if args.here else container_command()
    if engine:
        build_image(engine)
    subprocess.run(shell_command(engine, BUILD, *map(str, targets)), check=True)

    if args.replay:
        shutil.copy(args.replay, WORK_DIR / "replay")
        return subprocess.run(shell_command(engine, './bin/t"$1" replay', str(targets[0])), check=False).returncode

    runs = {t: subprocess.Popen(shell_command(engine, RUN, str(t), str(args.seconds))) for t in targets}
    return report("t", runs, WORK_DIR)


if __name__ == "__main__":
    sys.exit(main())
