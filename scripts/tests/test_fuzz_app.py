"""Tests for the application fuzz runner: the ArduinoJson version it fetches."""

import fuzz_app
import fuzz_wifi


def test_the_pin_is_read_with_or_without_an_alias() -> None:
    assert fuzz_app.json_version("  JSONHandler=bblanchon/ArduinoJson@1.2.3\n") == "1.2.3"
    assert fuzz_app.json_version("  bblanchon/ArduinoJson@1.2.3   ; a comment\n") == "1.2.3"
    assert fuzz_app.json_version("lib_deps =\n") is None


def test_platformio_ini_pins_an_arduinojson() -> None:
    assert fuzz_app.json_version((fuzz_wifi.PROJECT_DIR / "platformio.ini").read_text(encoding="utf-8")) is not None
