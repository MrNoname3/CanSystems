"""Unit tests for scripts/esp8266_float_io.py: no forced float printf or scanf, and no source
asking for a float conversion without them."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # scripts/ for `import esp8266_float_io`
import esp8266_float_io


def test_the_forced_float_flags_are_dropped_and_the_rest_kept() -> None:
    flags = ["-Os", "-u", "_printf_float", "-u", "_scanf_float", "-Wl,--gc-sections", "-u", "app_entry"]
    assert esp8266_float_io.drop_forced(flags) == ["-Os", "-Wl,--gc-sections", "-u", "app_entry"]


def test_a_trailing_u_is_kept() -> None:
    assert esp8266_float_io.drop_forced(["-Os", "-u"]) == ["-Os", "-u"]


def test_float_conversions_in_literals_are_found() -> None:
    source = ('printf("t=%.2f\\n", t);\n'
              'snprintf(buf, n, "%5.1e|%-8g|%lf", a, b, c);\n'
              'sscanf(text, "%f", &value);\n'
              'static const char fmt[] PROGMEM = "%A";\n')
    assert esp8266_float_io.float_conversions(source) == ["%.2f", "%5.1e", "%-8g", "%lf", "%f", "%A"]


def test_raw_literals_are_read_whole() -> None:
    source = 'static constexpr char fmt[] = R"({"tempC":%.2f,"ok":"%s"})";\n'
    assert esp8266_float_io.float_conversions(source) == ["%.2f"]


def test_a_quoted_conversion_inside_a_raw_literal_is_found() -> None:
    source = 'static constexpr char fmt[] = R"({"unit":"C","t":"%g"})";\n'
    assert esp8266_float_io.float_conversions(source) == ["%g"]


def test_a_raw_literal_with_a_delimiter_is_read_whole() -> None:
    source = 'const char* s = R"x(say "hi" %e)" not the end)x";\n'
    assert esp8266_float_io.float_conversions(source) == ["%e"]


def test_integer_conversions_escaped_percents_and_prose_pass() -> None:
    source = ('printf("%d %u %ld %08" PRIx32 " %s %c %p %%f 100%% full\\n", a, b, c, d, e, f, g);\n'
              '// rounded as %.2f rounds, outside any literal\n'
              'const char* path = "\\"%x\\"";\n')
    assert esp8266_float_io.float_conversions(source) == []
