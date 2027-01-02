# Development

Setting up a clone, the release gate, CI, dependencies and the bench tools. The rules for editing
and committing are in [`AGENTS.md`](../AGENTS.md).

## Setup

```sh
git clone <repo> && cd CanSystems
git config core.autocrlf input         # Windows only: keep LF endings (the gate checks them)

python -m venv .venv                    # release-gate Python tooling + OTA runtime deps
.venv/bin/pip install -r requirements-dev.txt
```

- **PlatformIO** provides the build. Install it via the VS Code pioarduino IDE extension
  (recommended in `.vscode/extensions.json`) or `pip install pioarduino`. It runs from its own
  install, `~/.platformio/penv/bin/pio`, not from `.venv`. A project `.venv` confuses its
  virtualenv detection, so run it as `VIRTUAL_ENV="" ~/.platformio/penv/bin/pio <args>`.
  Toolchains download on the first build (needs internet).
- The Python tooling (clang-format, clang-tidy, ruff, pyright, pytest, gcovr) and the OTA tool's
  runtime deps are pinned in `requirements-dev.txt`; installed into the **project-root `.venv`**,
  every gate guard finds them. `ota/requirements.txt` holds only the OTA tool's runtime deps and
  `requirements-ci.txt` the two CI-only ones (pioarduino, intelhex). All three are pinned exact.
- **Remotes:** the canonical repo is the self-hosted Gitea, which push-mirrors to GitHub
  automatically — a single `origin` (the Gitea URL) is all a working clone needs. A clone
  from GitHub works too; it just cannot push.
- **Per-deployment files are not in the repo** (git-ignored): `ota/secrets.yaml` holds all
  broker and device credentials — copy it from another machine or recreate it from the template
  in [`ota/README.md`](../ota/README.md). The CA bundle (`ota/mosq-ca.crt`) regenerates from the
  system trust store. Both are only needed for OTA and provisioning, not to build or test.

## Building and flashing

```sh
pio run                                          # build all environments
pio run -e project_esp8266_thermo -t upload      # serial flash one target
pio test -e native_test                          # native test suite (under a minute)
```

A fresh device is set up from `ota/otaUpdate.py`: **Initial firmware flash**, then **Initial
provisioning** (see [`ota/README.md`](../ota/README.md)). The firmware version is the git commit
count, so commit before flashing a release build (the `dirty` flag is published in `info`).

## Release gate

```sh
python3 scripts/release_check.py                  # whole gate; a dirty tree is a warning
python3 scripts/release_check.py --strict         # release mode: a dirty tree fails immediately
python3 scripts/release_check.py --sync           # install the pinned tooling into .venv first
python3 scripts/release_check.py --group host     # the quick guards alone, without PlatformIO
python3 scripts/release_check.py --group esp32    # one CI group of it (scripts/gate_groups.py)
```

It runs fail-fast, in this order. Each guard can also run on its own:

| Step | Script | Checks |
|------|--------|--------|
| 0 | (built in) | the git tree, with the rule the firmware's `GIT_DIRTY` flag uses |
| deps | `deps_check.py` | the `.venv` (or the running interpreter when there is none) matches the pins; `--sync` installs them |
| format | `format_check.py` | clang-format, final newline, and the executable bit git recorded (`core.fileMode` is off) |
| secrets | `secret_check.py` | no key, address, UUID or private forge host in a tracked file; the forge's name comes from the git remotes, anything else from the untracked `.secret-patterns.local` (one regex per line) |
| lint | `lint_check.py` | ruff (lint only; `ruff format` is never run) |
| workflows | `workflow_check.py` | actionlint + shellcheck + zizmor over `.github/` (configured in `.github/zizmor.yml`) |
| types | `typecheck_check.py` | pyright strict |
| pytest | `pytest_check.py` | the Python tooling's tests |
| build, test | pio | every environment, then the native suite |
| analysis | `analysis_check.py --tool cppcheck\|clang-tidy` | each environment's own build (below) |

A **single defect of any severity** in project code fails the gate, and a missing tool fails it
rather than skipping. The guards run their tools out of the environment `deps_check.py` checked;
an unrelated copy earlier on `PATH` cannot stand in for one.

Each step streams its output unchanged and keeps a full log under `.pio/gate-logs/`. The run ends
with a summary table, the last lines of the failed step, and a final
`RELEASE CHECK: PASS|FAIL (step: <name>)` line — `tail` is enough. Exit code is 0 only on a fully
clean run.

### Static analysis

`scripts/analysis_check.py` runs the analysers itself, not through `pio check`. It has PlatformIO
write each environment's compilation database (`pio run -t compiledb`) and analyses exactly the
project files that environment compiles, with its flags: a file is analysed by every environment
that builds it and by no other, and a library file no default environment builds fails the gate.

- **clang-tidy** is the `.venv`'s, one version for every target; its checks are in `.clang-tidy`.
  It reads each GCC command translated for clang (target from the compiler's name, include
  directories and predefined macros asked from the compiler). Each source runs as its own process
  with a timeout and a log under `.pio/analysis/`, and passes only when its exit status and
  dependency output show it parsed its input; every project header those sources include gets a
  pass of its own. A clang error in project code fails the gate. The process count follows the
  CPUs and memory (`build_jobs.analysis_jobs()`).
- **cppcheck** is the one `platform_packages` pins. It gets the project's include directories;
  `test/` is analysed by cppcheck alone, in the test environment. Each environment runs as a single
  job, as cppcheck checks across files only then; the environments run side by side.

## CI

CI runs the gate split into the groups of `scripts/gate_groups.py`, one job each, with the matrix
generated from them; the build groups diff their firmware sizes too. An environment added to
`platformio.ini` goes into exactly one group — the gate fails when a default environment is left
out of the build, cppcheck or clang-tidy, or covered twice. A `check` job is green only when all
jobs are, and it is the one status master's branch protection requires.

- A push that changes nothing but Markdown runs the host group alone (format and secret scan);
  `check` accepts the skipped jobs. When the push's base cannot be fetched, everything runs.
- **Gitea Actions and GitHub Actions run the same workflow files** (Gitea scans
  `.github/workflows` too); keep them free of runner-specific steps.
- The jobs run in the image `ci/toolchain.Dockerfile` builds: the pinned Python tooling and
  PlatformIO with every toolchain. CI rebuilds it when what decides its contents changes
  (`scripts/toolchain_key.py`) and pushes it to the forge's registry with the `PACKAGES_TOKEN`
  secret (package read/write) and to ghcr.io on GitHub. A registry error other than a missing or
  refused image fails the job instead of starting a rebuild.
- A firmware group hands the sizes it measured to the size comparison (`--sizes FILE`), which then
  builds only the baseline.
- `scripts/coverage_check.py` runs the native tests instrumented and writes a gcovr report over
  `lib/` to `.pio/coverage/` (leaving out the upstream `DFPlayerMiniFast`). It fails below the
  floor in `ci/coverage-baseline.json`, which only a reviewed commit changes; `--record-baseline`
  writes one from a local measurement for that review.
- A weekly PlatformIO outdated report runs separately.

## Releases

`python scripts/release_tag.py [--dry-run]` tags a clean, pushed `master` as `v<commit count>`.
CI's `release` job publishes the ESP firmware on both forges, keeping only the newest release,
and the `pages` job puts the [browser installer](../web/README.md) around it on GitHub Pages. On a
release tag the ESP groups pass the firmware they checked to the release job through the forge's
cache, with a manifest naming the commit, the group and each binary's SHA-256; the release job
refuses a bundle that does not match and builds through the gate when there is none.

## Dependencies

All PlatformIO platform/package/lib deps are pinned **exact** in `platformio.ini`. Do not
`pip install` into the pio penv (`~/.platformio/penv`) — it has broken the ESP32 build before.

Bumps come from **Renovate on the Gitea side** (`renovate.json`): the pip and GitHub Actions
ecosystems, the urboot build image (`bootloader/urboot.Dockerfile`), the CI toolchain image's base,
and through custom managers the `platformio.ini` pins: the `atmelavr` and pioarduino ESP32 platforms
from their GitHub releases, and the ESP8266 platform, the `platformio/` tools and frameworks and the
`lib_deps` libraries from the PlatformIO registry. The pins given as a git or download URL stay
manual. Patch/pin/digest automerge after a 3-day soak (plus minor for Actions); everything else
waits on the dashboard. Not automerged:

- the urboot image — the bootloader `.hex` files are committed, so a base-image change wants a
  rebuild and a diff (`URBOOT_OUT_DIR=/tmp/x scripts/build_urboot.sh`);
- the ESP32 platform — a release brings a new Arduino core, ESP-IDF and toolchain, so it wants the
  gate and a bench test, a serial upload to an ESP8266 among them (the ESP8266 builds flash with
  that platform's esptool).

The ESP8266 core is a manual git pin, and a bump of it needs one more check. The
`lib/esp8266*` libraries that stand in for the NonOS SDK's archives fit the core's SDK build
(NONOSDK22x_190703), and they refuse to compile under any other SDK. A core bump that keeps the SDK
still wants the Wi-Fi bench run before it merges: a WPA3 and a WPA2 network, an SA Query, and an AP
restart. The steps are under [Bench tools](#bench-tools). The native suite tests the stack's crypto against its own copy of
BearSSL, pinned in `env:native_test` to the commit the core's BearSSL submodule records; an ESP8266
build stops when the two differ (`scripts/check_bearssl_pin.py`), so a core bump that moves BearSSL
moves that pin too.
The stack calls the lwIP glue the SDK calls, bound by symbol, never a name lwIP 2 renamed: an
ESP8266 build stops otherwise (`scripts/esp8266_lwip_glue.py` says why).
The ESP8266 images link no float printf or scanf, so a float conversion in a format string stops
the build (`scripts/esp8266_float_io.py` says why).

Dependabot is deliberately not used: it only runs on GitHub, which is a push mirror here, so its
PRs would land where they cannot be merged.

## Bench tools

- **Board console:** `python scripts/board_console.py --board esp|avr [--listen SECONDS]` restarts
  the attached board over the USB-serial adapter's control lines and prints what it says next.
  The wiring has to be named — the same CH340 sits under a D1 mini and a Nano. An ESP restarts
  from RTS and is left alone by attaching; an ATmega restarts from DTR, which opening the port
  already asserts, so it cannot be watched without restarting it. The script's docstring has the
  rest.
- **MQTT trace/fault proxy:** `python scripts/mqtt_proxy.py [--drop client:PINGREQ:3] [--inject ...]`
  sits between a device and a **plaintext** broker, prints every packet both ways, and loses,
  injects or cuts on command. `--help` carries the spec grammar.
- **Wi-Fi fuzzing:** `python scripts/fuzz_wifi.py [--seconds 60] [--target N]` runs the frame parsers
  and handshake state machines of `lib/esp8266Wpa` and `lib/esp8266Net80211` under libFuzzer with
  ASan and UBSan, in a container. Worth a run after a change to either library; it exits 1 on a
  finding, which `--replay` runs again. `.github/workflows/fuzz.yml` runs it every Sunday, and with it
  `python scripts/fuzz_stack.py [--seconds 60] [--scenario N]`: every source of the ESP8266 Wi-Fi
  libraries but the PHY's, as one 32-bit program around an imitated chip. Worth a run after a change
  to any of them; the script's docstring has the scenarios.
- **TCP/IP fuzzing:** `python scripts/fuzz_net.py [--seconds 60]` goes on where that ends, weekly too:
  the lwIP version and patches the pinned ESP8266 core is built with, and the core's DHCP server. Worth a
  run after a change to either in the core.
- **TLS fuzzing:** `python scripts/fuzz_tls.py [--seconds 60]`, weekly too: BearSSL's client, as the
  ESP8266 uses it, against a server that lacks only the key of an acceptable certificate. Worth a run
  after a change to the pinned BearSSL.
- **Connection fuzzing:** `python scripts/fuzz_link.py [--seconds 60]`, weekly too: the real code of an
  ESP8266 from `lib/connectivity` to BearSSL, against a broker with OpenSSL's TLS on a wire that is cut,
  changed or slow. Worth a run after a change to `lib/connectivity`, `lib/pubSubClient`, the core's TLS
  client or BearSSL.
- **Application fuzzing:** `python scripts/fuzz_app.py [--seconds 60] [--target N]` does the same, weekly
  too, for what the application reads: MQTT, its messages and file transfer, the CAN bus with an update
  running, the configuration files, the 433 MHz receiver and the pump.
- **Wi-Fi security bench:** `pio run -e esp8266_wifi_bench -t upload`, then `pio device monitor`,
  runs `lib/esp8266Wpa` on its own and prints its status every 3 s: the AKM (8 SAE, 6 PSK-SHA256,
  2 PSK), PMF, H2E, and what the frame filter dropped. It joins the device's configured network,
  or a test AP named at build time in `WIFI_BENCH_SSID` / `WIFI_BENCH_PASSWORD`; an address in
  `WIFI_BENCH_STATIC_IP` replaces DHCP, with the subnet's `.1` as gateway, and one in
  `WIFI_BENCH_BSSID` (`aa:bb:cc:dd:ee:ff`) pins the join to that access point of the network. A hotspot on a PC
  can be the test AP: with NetworkManager it is a `wifi` connection in `ap` mode with `key-mgmt sae`,
  `pmf 3` and `proto rsn` (without it the hotspot does not start). Then:
  - on a WPA3 and a WPA2/WPA3 network: AKM 8 with PMF and H2E; on a WPA2-only one, AKM 2 without PMF;
    with the 64-digit PSK as the password, AKM 6 or 2, as SAE needs the passphrase;
  - `q` makes the stack ask the AP with an SA Query. `mgmt d0 consumed` is the AP's answer, and the
    link stays up;
  - `h` switches SAE to hunting-and-pecking from the next join (`d`, then `r`): H2E 0, on an AP
    that offers both;
  - `d` disconnects: the AP logs the station leaving. `r` joins again without a rejection
    (association status 30 would mean the AP never took the protected deauthentication);
  - stopping and starting the AP: the station disconnects at once, without waiting for beacon loss,
    and is back within seconds of the AP;
  - all along, `drop plain` and `replay` stay near zero; a replay or two is a retransmission whose
    acknowledgement was lost;
  - `a` starts an open access point (`wsbench-open`) that a PC joins and gets an address from;
    `w` starts a WPA2 one (`wsbench-psk`, password from `WIFI_BENCH_AP_PASSWORD` at build time),
    which a PC joins only if the build has `-DBENCH_SOFTAP_AUTHENTICATOR`: without it the access
    point comes up, prints a message and admits no station; a PC with the wrong password is sent
    away with reason 15 after the handshake's retries; `x` stops the access point, `m` prints the
    mode and its station count;
  - `g` replaces the soft access point's group key now (with `-DBENCH_SOFTAP_AUTHENTICATOR`;
    `-DBENCH_SOFTAP_REKEY_MINUTES=N` sets the period): the PC's supplicant logs the group rekey,
    and the broadcast the access point sends to UDP port 4445 (`-DBENCH_BROADCAST_PORT=N`) with
    every report keeps reaching it.
  - a board within a metre or so of the PC overdrives its receiver: acknowledgements get lost both
    ways, the link falls to 1 or 2 Mbit/s with a retry per frame and pings take a hundred
    milliseconds or more. `-DBENCH_TX_DBM=0` turns the board's transmit power down for such a
    measurement.
- **urboot bootloader:** `scripts/build_urboot.sh [771|800|801]` (podman/docker); see
  [`bootloader/README.md`](../bootloader/README.md).
