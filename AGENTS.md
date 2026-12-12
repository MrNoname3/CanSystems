# AGENTS.md

<<<<<<< before updating
The rules for working on this repo. Read only what the task needs:
=======
The rules for working on this repository. Reply in the language the user
writes in; everything written into the repository is in English. The shared
rules come first; this repository's own rules, and what to read for a task,
follow below the line that closes them. [README.md](README.md) is the map of
the repository.
>>>>>>> after updating

| For | Read |
|-----|------|
| What the system is, the targets, the layout | [`README.md`](README.md) |
| MQTT topics, CAN commissioning, OTA wire flow | [`docs/protocol.md`](docs/protocol.md) |
| Each gate guard, static analysis, CI, Renovate, bench tools | [`docs/development.md`](docs/development.md) |
| OTA tool, `secrets.yaml`, provisioning | [`ota/README.md`](ota/README.md) |
| Browser installer, releases | [`web/README.md`](web/README.md) |
| Bootloader, fuses | [`bootloader/README.md`](bootloader/README.md) |

<<<<<<< before updating
## Commands

PlatformIO is not on `PATH`, and a project `.venv` confuses its virtualenv detection, so
**always run pio as:**

```sh
VIRTUAL_ENV="" ~/.platformio/penv/bin/pio <args>
```

- Build: `… pio run` (all) or `… pio run -e <env>` · native tests: `… pio test -e native_test`
- **Release gate:** `python scripts/release_check.py` (`--strict` fails on a dirty tree, `--sync`
  refreshes `.venv`, `--group NAME` runs one CI group from `scripts/gate_groups.py`)
- Static analysis: `python scripts/analysis_check.py --tool cppcheck|clang-tidy [--env ENV...]`,
  never `pio check`.
- Python tooling is pinned in `requirements-dev.txt` and lives in the project-root `.venv`
  (`python -m venv .venv && .venv/bin/pip install -r requirements-dev.txt`).

Which guard a change needs:

| Change | Guards |
|--------|--------|
| Comment, Doxygen block or Markdown only | `format_check.py`, `secret_check.py` |
| Python tooling only | `lint_check.py`, `typecheck_check.py`, `pytest_check.py` |
| `.github/` only | `workflow_check.py` |
| Anything that compiles | the whole gate |

Run the whole gate before a merge whatever the changes were, and say which guard ran.

The build must stay **warning-clean under `-Wall -Wextra -Werror`**.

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
=======
The repository is public: it may be
mirrored, and history is forever. No secret, address, MAC, serial number,
domain, user name, person's name or absolute home path goes into a commit,
comment or document; use placeholders (`<your-forge>`, `<lan-subnet>`,
`aa:bb:cc:dd:ee:ff`, `~/…`). The values live in untracked files, which are
never printed, pasted or committed. Passwords and keys live in KeePassXC,
never in the repository or in `work/`. `scripts/check.sh` fails on anything
that looks like one; private patterns go in the untracked
`.secret-patterns.local`.

## Long runs stay visible

Run what takes more than a minute or two as a background task, its output
neither redirected nor filtered, so the user can follow it live and the
session can still answer; read the output when it ends. Run output is not
saved to files. Check that the task really started; a watcher reports
silence and stalls as well as the end.
>>>>>>> after updating

- Always merge with `git merge --no-ff` (never fast-forward).
- A branch is for work that spans several commits — a single commit goes straight onto `master`
  unless a branch is asked for. Merge a branch to `master` only when done, reviewed and CI-green,
  then delete it (local + remote) and push `master` to `origin` (the self-hosted Gitea, which
  push-mirrors to GitHub — no second remote).
- CI's `check` job is the one status master requires. An environment added to `platformio.ini`
  goes into exactly one group in `scripts/gate_groups.py`; the gate fails until it does.
- Workflows run on both Gitea and GitHub Actions from `.github/workflows`: no runner-specific steps.
- Dependency bumps come from Renovate on Gitea, not Dependabot. An ESP32 platform bump also needs
  a bench test; see [`docs/development.md`](docs/development.md#dependencies).
- A commit message describes what is in its diff — not the paths that were tried and dropped, not
  a correction of an earlier analysis, not the measurements behind it, and not the circumstances of
  whoever wrote it.

## Dependencies

Every PlatformIO platform/package/lib dep is pinned **exact** in `platformio.ini`; keep it pinned
when bumping. **Do not `pip install` into the pio penv** (`~/.platformio/penv`) — it has broken
the ESP32 build before.

## Testing notes

- Native suites are in `test/test_*/`, with fakes in `test/_shims/` (Arduino, LittleFS, Update,
  PubSubClient, connectivity, …). Prefer the shim fake clock (`setFakeMillis`) over real `sleep()`
  in time-driven tests.
- **AVR `int` is 16-bit** (ESP `int` is 32-bit): shifts past bit 15 need
  `static_cast<uint32_t>(1) << i`; native tests run on the host and won't catch this.
- A change in behaviour comes with a test that fails without it. Confirm that by taking the change
  back out and running the test again — one that passes either way is proving nothing.

## Secrets and gotchas

- Per-deployment secrets live in the git-ignored `ota/secrets.yaml` — never commit or print its
  contents. The git-ignored `ota/mosq-ca.crt` is just the public CA bundle, regenerated from the
  system trust store when missing.
- Cross-project reflash and CAN IDs in EEPROM: see README "Gotchas".

## Working files go in work/

<<<<<<< before updating
An agent's own temp directory is not on the host's filesystem, so a path reported from there is
one the user cannot open. Downloads, test harnesses, throwaway test firmware and captured logs go
into `work/`: the directory is committed, its contents are gitignored, and anything in it can be
deleted at any time. Secrets stay out of it, and so does a flash dump, which carries the device's
configuration. Files the work keeps needing go into the repository.

## Files the template manages

`.editorconfig`, `CLAUDE.md`, the `.gitea/` merge messages and the shared
first part of `.gitignore` come from repo-template, whose next update
overwrites them: change them there. This repository's own ignore lines sit
below the shared part. The release gate is this repository's own; the
template provides none of it here.
=======
A change passes on the outcome it is for, compared with a known-good
reference: a file against its expected contents, a service against an
answer it gives. That a command exited 0 does not show it worked; what the
user reports from a screen is a result too. Write "works" or "done" into the
repository only from such a check.

## Working files go in work/

An agent's own temp directory may not be on the host's filesystem, so a path
reported from there is one the user cannot open. Downloads, images and test
harnesses go in `work/`: the directory is committed, its contents are
gitignored, and anything in it can be deleted at any time. Secrets stay out
of it. Nothing that must last (a key, state) goes in `/tmp`; say where such a
file is. Open items, plans and dated checks go in `work/later.md`, in the
language of the conversation; never a TODO file or a plans section in the
repository. Files the work keeps needing go into the repository.

## Commits

Subject `<area>: <summary>` in lower case, body saying why. Commit as the work
goes, straight to main unless several commits belong together; push only after
the user has looked at it, unless they say otherwise. Add files by name and
read `git diff --cached --stat` before committing, so no generated file goes
in. No upstream issue or PR reference in a commit: a mirror would leave a
trace in that project.

## Comments and documents

A comment says what the code does and why the tricky part is so, in a line or
two. A fact has one home and the others link to it: a script's header
describes the script, a document links to it rather than repeating it, and
the README stays a map.

## Scripts carry their extension

A script is `NAME.sh` or `NAME.py`, a template of one `NAME.sh.j2`, so that
the checks find it by its name; the command it is installed as may drop the
extension. A file goes without one only where something requires the bare
name: an initramfs hook, a `run-parts` directory, a file in an image's
overlay tree.

## Files the template manages

Files that say "Managed by repo-template", and this file above the line that
closes the shared rules, are overwritten by the template's next update:
change them in repo-template.

<!-- Managed by repo-template above this line; this repository's own rules follow. -->

## This repository

Read only what the task needs:

| For | Read |
|---|---|
| What the repository is, its layout, the commands | [README.md](README.md) |
>>>>>>> after updating
