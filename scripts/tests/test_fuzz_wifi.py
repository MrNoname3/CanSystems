"""Tests for the Wi-Fi fuzz runner: what it reads out of a libFuzzer log, and how it starts the container."""

import subprocess
from pathlib import Path

import fuzz_wifi
import pytest


def test_summary_gives_the_last_coverage_line() -> None:
    log = "#1 INITED cov: 10 ft: 11\n#9 NEW cov: 20 ft: 30\nDone 9 runs\n"
    assert fuzz_wifi.summary(log) == "#9 NEW cov: 20 ft: 30"


def test_summary_lists_the_findings() -> None:
    log = "#9 NEW cov: 20\nINVARIANT a.cpp:3 x\nb.cpp:4: runtime error: shift\nSUMMARY: AddressSanitizer: x\nBase64: AAE=\n"
    assert fuzz_wifi.summary(log).splitlines()[1:] == [
        "  INVARIANT a.cpp:3 x", "  b.cpp:4: runtime error: shift", "  SUMMARY: AddressSanitizer: x", "  Base64: AAE="]


@pytest.mark.parametrize(("log", "outcome"), [
    ("#2077\tINITED cov: 1\n#9000\tDONE   cov: 2\n", 0),
    ("#2077\tINITED cov: 1\n#2077\tDONE   cov: 1\n", 1),      # the time was up before the first new input
    ("", 1),
])
def test_a_run_that_only_replays_its_corpus_fails(tmp_path: Path, log: str, outcome: int) -> None:
    (tmp_path / "log-t1.txt").write_text(log)
    assert fuzz_wifi.report("t", {1: subprocess.Popen(["true"])}, tmp_path) == outcome


def test_the_container_has_no_network_and_cannot_write_the_repository() -> None:
    command = fuzz_wifi.shell_command(["podman"], "true", "1")
    assert "--network=none" in command
    assert f"{fuzz_wifi.PROJECT_DIR}:/s:ro" in command
    assert command[-2:] == ["sh", "1"]


def test_without_an_engine_it_runs_in_the_work_directory() -> None:
    command = fuzz_wifi.shell_command([], "true", "1")
    assert command[:4] == ["env", "-C", str(fuzz_wifi.WORK_DIR), f"S={fuzz_wifi.PROJECT_DIR}"]


def test_a_missing_engine_is_an_error(monkeypatch: pytest.MonkeyPatch) -> None:
    def no_tool(_name: str) -> None:
        return None

    def no_file(_path: Path) -> bool:
        return False

    monkeypatch.setattr("fuzz_wifi.shutil.which", no_tool)
    monkeypatch.setattr(Path, "exists", no_file)
    with pytest.raises(SystemExit):
        fuzz_wifi.container_command()
