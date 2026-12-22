"""Floating-point printf and scanf, which the ESP8266 framework links into every image.

The Arduino core's build script forces newlib-nano's float conversions in with `-u _printf_float
-u _scanf_float`, and with them dtoa, strtod and their big-number support. The ESP8266 builds have
no float conversion in any format, so the flags only cost flash and RAM. Without them a float
conversion is skipped at run time; float_conversions() finds one in a string literal of the
sources a build reads, so the build fails instead.
"""

import re

FORCED = ("_printf_float", "_scanf_float")
RAW_LITERAL = re.compile(r'R"([^()\\\s"]{0,16})\((.*?)\)\1"', re.DOTALL)
LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
# A printf or scanf conversion of a floating-point value: flags, width, precision, length, kind.
CONVERSION = re.compile(r"%[-+ #0']*(?:\d+|\*)?(?:\.(?:\d+|\*)?)?(?:hh|h|ll|l|L|q|j|z|t)?[aAeEfFgG]")


def drop_forced(link_flags: list[str]) -> list[str]:
    """The link flags without the `-u NAME` pairs that force FORCED into the image."""
    kept: list[str] = []
    skip = False
    for index, flag in enumerate(link_flags):
        if skip:
            skip = False
        elif flag == "-u" and index + 1 < len(link_flags) and link_flags[index + 1] in FORCED:
            skip = True
        else:
            kept.append(flag)
    return kept


def float_conversions(source: str) -> list[str]:
    """The float conversions in the source's string literals, raw ones included."""
    found: list[str] = []
    for match in RAW_LITERAL.finditer(source):
        found.extend(CONVERSION.findall(match.group(2).replace("%%", "")))
    for match in LITERAL.finditer(RAW_LITERAL.sub("", source)):
        found.extend(CONVERSION.findall(match.group(1).replace("%%", "")))
    return found
