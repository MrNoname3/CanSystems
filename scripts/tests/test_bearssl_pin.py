"""Unit tests for scripts/bearssl_pin.py: the native tests and the ESP8266 core use one BearSSL."""

import shutil
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # scripts/ for `import bearssl_pin`
import bearssl_pin

CORE_COMMIT = "5166f2bb03fb03597b0f2c8c7fbcf01616df67c9"
OTHER_COMMIT = "0123456789abcdef0123456789abcdef01234567"
LIB_DEPS = (f"bblanchon/ArduinoJson@7.4.3\n"
            f"bearssl=https://github.com/earlephilhower/bearssl-esp8266.git#{CORE_COMMIT}")


def _core_repo(path: Path, submodule_commit: str) -> Path:
    """A repository whose HEAD records the BearSSL submodule at `submodule_commit`."""
    def git(*args: str) -> None:
        subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.com",
                        "-C", str(path), *args], check=True, capture_output=True)

    git("init", "-q")
    git("update-index", "--add", "--cacheinfo", f"160000,{submodule_commit},{bearssl_pin.SUBMODULE}")
    git("commit", "-q", "-m", "core")
    return path


def test_native_pin_is_read_from_lib_deps() -> None:
    assert bearssl_pin.native_pin(LIB_DEPS) == CORE_COMMIT


def test_native_pin_missing() -> None:
    assert bearssl_pin.native_pin("bblanchon/ArduinoJson@7.4.3") is None


@pytest.mark.skipif(shutil.which("git") is None, reason="git is not installed")
def test_core_pin_is_the_submodule_commit(tmp_path: Path) -> None:
    assert bearssl_pin.core_pin(_core_repo(tmp_path, CORE_COMMIT)) == CORE_COMMIT


def test_core_pin_outside_a_repository(tmp_path: Path) -> None:
    assert bearssl_pin.core_pin(tmp_path) is None


def test_matching_pins_pass() -> None:
    assert bearssl_pin.pin_problem(CORE_COMMIT, CORE_COMMIT) is None


def test_different_pins_fail() -> None:
    problem = bearssl_pin.pin_problem(OTHER_COMMIT, CORE_COMMIT)
    assert problem is not None and CORE_COMMIT[:12] in problem


@pytest.mark.parametrize(("native", "core"), [(None, CORE_COMMIT), (CORE_COMMIT, None)])
def test_an_unreadable_pin_fails(native: str | None, core: str | None) -> None:
    assert bearssl_pin.pin_problem(native, core) is not None
