"""Tests for the Wi-Fi fuzz runner: what it reads out of a libFuzzer log, and how it starts the container."""

from pathlib import Path

import fuzz_wifi
import pytest


def test_summary_gives_the_last_coverage_line() -> None:
    log = "#1 INITED cov: 10 ft: 11\n#9 NEW cov: 20 ft: 30\nDone 9 runs\n"
    assert fuzz_wifi.summary(log) == "#9 NEW cov: 20 ft: 30"


def test_summary_lists_the_findings() -> None:
    log = "#9 NEW cov: 20\nINVARIANT a.cpp:3 x\nb.cpp:4: runtime error: shift\nSUMMARY: AddressSanitizer: x\n"
    assert fuzz_wifi.summary(log).splitlines()[1:] == [
        "  INVARIANT a.cpp:3 x", "  b.cpp:4: runtime error: shift", "  SUMMARY: AddressSanitizer: x"]


def test_the_container_has_no_network_and_cannot_write_the_repository() -> None:
    command = fuzz_wifi.shell_command(["podman"], "true", "1")
    assert "--network=none" in command
    assert f"{fuzz_wifi.PROJECT_DIR}:/s:ro" in command
    assert command[-2:] == ["sh", "1"]


def test_a_missing_engine_is_an_error(monkeypatch: pytest.MonkeyPatch) -> None:
    def no_tool(_name: str) -> None:
        return None

    def no_file(_path: Path) -> bool:
        return False

    monkeypatch.setattr("fuzz_wifi.shutil.which", no_tool)
    monkeypatch.setattr(Path, "exists", no_file)
    with pytest.raises(SystemExit):
        fuzz_wifi.container_command()
