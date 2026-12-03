# AGENTS.md

Working notes for this repo. **README.md** is the source of truth for the architecture,
MQTT scheme, OTA flow, on-device config, and repository layout — read it for the "what".
This file covers the "how": exact commands in this environment, and the conventions to
follow when editing.

## Commands

PlatformIO is not on `PATH` here, and a project `.venv` confuses pio's virtualenv detection, so
**always run pio as:**

```sh
VIRTUAL_ENV="" ~/.platformio/penv/bin/pio <args>
```

- Build all envs: `… pio run` · one env: `… pio run -e <env>`
- Native tests: `… pio test -e native_test` (under a minute)
- Static analysis: `python scripts/analysis_check.py --tool cppcheck|clang-tidy [--env ENV...]`
  (clang-tidy's checks live in `.clang-tidy`). Not `pio check`: the guard reads each
  environment's compilation database and analyses exactly the project files that environment
  compiles, so nothing has to list which file belongs to which target, and a library file no
  default environment builds fails it. clang-tidy is the `.venv`'s, pinned in
  `requirements-dev.txt`; cppcheck is the one `platform_packages` pins. It fails a clang-tidy
  unit that crashed, timed out or parsed nothing, and a clang error in project code. Per-file
  logs live in `.pio/analysis/`.
- **Release gate** (build + test + check + tidy + format + secrets + lint + workflows + typecheck +
  pytest, fail-fast):
  `python scripts/release_check.py` (`--strict` fails on a dirty tree, `--sync` refreshes .venv,
  `--group NAME` runs one of the CI groups in `scripts/gate_groups.py`)
- Which guard a change needs: a comment, a Doxygen block or a Markdown file needs
  `format_check.py` and `secret_check.py` alone; a change confined to the Python tooling needs `lint_check.py`,
  `typecheck_check.py` and `pytest_check.py`; one confined to `.github/` needs `workflow_check.py`;
  anything that compiles needs the whole gate. Run the whole gate before a merge whatever the
  changes were, and say which guard ran.
- Individual guards: `scripts/deps_check.py` (the .venv - or the interpreter it runs under when
  there is none - matches the pins; `--sync` installs them),
  `scripts/analysis_check.py` (cppcheck or clang-tidy over each environment's own build; `test/`
  is cppcheck's alone, in the test environment),
  `scripts/format_check.py` (clang-format + final newline + the executable bit git recorded,
  which is not the one on disk: `core.fileMode` is off here),
  `scripts/secret_check.py` (no key, address, UUID or private forge host in a tracked file; the
  forge's name comes from the git remotes, anything else private from the untracked
  `.secret-patterns.local`, one regex per line),
  `scripts/lint_check.py` (ruff), `scripts/workflow_check.py` (actionlint + shellcheck + zizmor over
  `.github/`, configured in `.github/zizmor.yml`), `scripts/typecheck_check.py` (pyright strict),
  `scripts/pytest_check.py`
- Python tooling (clang-format/ruff/pyright/pytest/gcovr) is pinned in `requirements-dev.txt`;
  install it into a **project-root `.venv`** (`python -m venv .venv && .venv/bin/pip install
  -r requirements-dev.txt`) — every gate guard finds it there. pio is unaffected by the root
  `.venv` (it runs from its own penv). `ota/requirements.txt` holds only the OTA tool's runtime
  deps, and `requirements-ci.txt` the two CI-only ones (pioarduino, intelhex). All three are
  pinned exact.
- urboot bootloader: `scripts/build_urboot.sh [771|800|801]` (podman/docker; see `bootloader/README.md`)
- MQTT trace/fault proxy: `python scripts/mqtt_proxy.py [--drop client:PINGREQ:3] [--inject ...]` -
  sits between a device and a **plaintext** broker, prints every packet both ways, and loses,
  injects or cuts on command. `--help` carries the spec grammar.
- Release: `python scripts/release_tag.py [--dry-run]` - tags a clean, pushed `master` as
  `v<commit count>`; CI's `release` and `pages` jobs publish it (see `web/README.md`).
- Bench console: `python scripts/board_console.py --board esp|avr [--listen SECONDS]` - resets the
  attached board over the adapter's control lines and prints what it says next. The wiring has to
  be named: an ESP resets from RTS and is undisturbed by attaching, an ATmega resets from DTR,
  which opening the port already asserts, so it cannot be watched without restarting it.

The build must stay **warning-clean under `-Wall -Wextra -Werror`** — keep it that way.

## Editing conventions

- **Explicit types**, not `auto` (modernize-use-auto is deliberately suppressed; suppress it
  further rather than rewriting to `auto`). A lambda names its return type too — `[]() -> bool`,
  in tests as much as in production code.
- **English** comments and identifiers only — even when the conversation is in Hungarian.
- A comment says what the code does and why the tricky part of it is that way: the reasoning goes
  in the `.cpp`, the contract in the header. Never describe something the code does not do, and
  never put the story of a change here — that belongs in its commit message.
- New headers open with `#pragma once`, and an `#ifndef` guard in a header you are editing anyway
  gets converted, so the old style retires without a churn commit. Watch for an `#endif` that
  closes a platform guard rather than the include guard: that one stays.
- A single macro is tested with `#ifdef X` / `#ifndef X`, which clang-tidy's
  readability-use-concise-preprocessor-directives enforces. `#elif defined(X)` stays as it is:
  `#elifdef` is C++23.
- Preserve **manually column-aligned trailing comments**: clang-format runs with
  `AlignTrailingComments: Leave`, and `ruff format` is **never** run (it would collapse them) —
  ruff is lint-only.
- Don't rename loop variables (e.g. `i`).
- A **`lib/` class is a whole library**, not a stub trimmed to today's call sites: an unused
  public method stays, and "nothing calls this" is not a finding against one — `--gc-sections`
  keeps them out of the images anyway. What does count is a degenerate mechanism under `src/`,
  something wired up but never driven, or configurability that is read but never written.
- Match the surrounding file's style and idiom.

## Git workflow

- Always merge with `git merge --no-ff` (never fast-forward).
- A branch is for work that spans several commits — a single commit goes straight onto `master`
  unless a branch is asked for. Build a feature on a branch and merge it to `master` only when
  done, reviewed, and CI-green, then delete the branch (local + remote) and push `master` to
  `origin` (= the self-hosted Gitea, which **push-mirrors to GitHub** automatically — no second
  remote needed).
- CI runs the release gate one group per job, its matrix generated from `scripts/gate_groups.py`
  (the build groups diff their firmware sizes too), and a native-coverage job with a floor; a `check` job is green only when all of them
  are, and it is the one status master's branch protection requires. A push that changes nothing
  but Markdown runs the host group alone, and `check` accepts the skipped jobs. An environment added to
  `platformio.ini` goes into exactly one group there - the gate fails until it does. These jobs
  use the image `ci/toolchain.Dockerfile` builds; CI pushes it to the forge's registry
  with the `PACKAGES_TOKEN` secret (a token with package read/write) and to ghcr.io on GitHub.
  A weekly PlatformIO outdated report runs separately. **Gitea Actions and GitHub Actions both run the same
  workflow files** - Gitea scans `.github/workflows` too - and they must stay that way: no
  runner-specific steps.
- Dependency bumps come from **Renovate on the Gitea side** (`renovate.json`), which covers the pip
  and GitHub Actions ecosystems, the urboot build image (`bootloader/urboot.Dockerfile`), the CI
  toolchain image's base, the runners' job image (`ci/toolchain.Dockerfile`), and the `atmelavr` and pioarduino ESP32
  platform pins through custom managers. Patch/pin/digest automerge after a 3-day soak (plus minor
  for Actions); everything else waits on the dashboard. The urboot image is excluded from
  automerge - the bootloader `.hex` files are committed, so a base-image change wants a rebuild
  and a diff (`URBOOT_OUT_DIR=/tmp/x scripts/build_urboot.sh`). So is the
  ESP32 platform: a release brings a new Arduino core, ESP-IDF and toolchain, so it wants the gate and
  a bench test - a serial upload to an ESP8266 among them, the ESP8266 builds flashing with that
  platform's esptool. Dependabot is deliberately not used: it only runs on GitHub, and GitHub here is a
  push mirror, so its PRs would land where they cannot be merged. The other PlatformIO pins in
  `platformio.ini` stay manual.
- A commit message describes what is in its diff — not the paths that were tried and dropped, not
  a correction of an earlier analysis, not the measurements behind it, and not the circumstances of
  whoever wrote it.

## Dependencies

All PlatformIO platform/package/lib deps are pinned **exact** in `platformio.ini`; keep them
pinned when bumping. **Do not `pip install` into the pio penv** (`~/.platformio/penv`) — it has
broken the ESP32 build before; use the project-root `.venv` (from `requirements-dev.txt`) for
Python tooling.

## Testing notes

- Native suites are in `test/test_*/`, with fakes in `test/_shims/` (Arduino, LittleFS, Update,
  PubSubClient, connectivity, …). Prefer the shim fake clock (`setFakeMillis`) over real `sleep()`
  in time-driven tests.
- **AVR `int` is 16-bit** (ESP `int` is 32-bit): shifts past bit 15 need
  `static_cast<uint32_t>(1) << i`; native tests run on the host and won't catch this.
- A change in behaviour comes with a test that fails without it. Confirm that by taking the change
  back out and running the test again — one that passes either way is proving nothing.

## Working files go in work/

An agent's own temp directory is not on the host's filesystem, so a path reported from there is
one the user cannot open. Downloads, test harnesses, throwaway test firmware and captured logs go
into `work/`: the directory is committed, its contents are gitignored, and anything in it can be
deleted at any time. Secrets stay out of it, and so does a flash dump, which carries the device's
configuration. Files the work keeps needing go into the repository.

## Gotchas

See README.md "Gotchas" (cross-project `binId` reflash, CAN IDs in EEPROM). Also:
per-deployment secrets live in the git-ignored `ota/secrets.yaml` — never
commit or print its contents (the git-ignored `ota/mosq-ca.crt` is just the public CA bundle,
regenerated from the system trust store when missing).

## Files the template manages

`.editorconfig`, `CLAUDE.md`, the `.gitea/` merge messages and the shared
first part of `.gitignore` come from repo-template, whose next update
overwrites them: change them there. This repository's own ignore lines sit
below the shared part. The release gate is this repository's own; the
template provides none of it here.
