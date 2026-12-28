"""Tests for the stack fuzz runner: the core it fetches, and how it turns a source into the PC's."""

import fuzz_stack
import fuzz_wifi
import pytest


def test_the_core_pin_is_the_url_and_the_commit() -> None:
    commit = "0123456789abcdef0123456789abcdef01234567"
    line = f"  platformio/framework-arduinoespressif8266@https://example.org/core.git#{commit}\n"
    assert fuzz_stack.core_pin(line) == ("https://example.org/core.git", commit)
    assert fuzz_stack.core_pin("platform_packages =\n") is None


def test_platformio_ini_pins_a_core() -> None:
    config = (fuzz_wifi.PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8")
    assert fuzz_stack.core_pin(config) is not None


def test_chip_addresses_move_out_of_the_shadow_and_masks_stay() -> None:
    assert fuzz_stack.for_the_pc("a.cpp", "0x3ff20800U 0x3fefeb30 0x3fffffffU") == "0x50f20800U 0x50efeb30 0x3fffffffU"


def test_a_random_register_read_becomes_a_call() -> None:
    text = fuzz_stack.for_the_pc("a.cpp", "x = *randomRegister;")
    assert text.endswith("x = fuzzRandom();") and "uint32_t fuzzRandom()" in text


def test_the_mac_hooks_still_fit_the_source() -> None:
    path = fuzz_wifi.PROJECT_DIR / "lib/esp8266Pp/src/esp8266PpWdev.cpp"
    assert "fuzzTransmit(queue)" in fuzz_stack.for_the_pc(path.name, path.read_text(encoding="utf-8"))


def test_a_hook_without_its_place_is_an_error() -> None:
    with pytest.raises(SystemExit):
        fuzz_stack.for_the_pc("esp8266PpWdev.cpp", "")
