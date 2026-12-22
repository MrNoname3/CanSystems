"""Leaves the forced float printf and scanf out of the ESP8266 link, and fails a build whose sources
ask for a float conversion all the same.

The reasoning is in esp8266_float_io.py. The sources are every file the build reads, headers
included, as SCons tracks them, except the toolchain's own.
"""

from pathlib import Path

Import("env")
from esp8266_float_io import drop_forced, float_conversions

env.Replace(LINKFLAGS=drop_forced([str(flag) for flag in env["LINKFLAGS"]]))

SOURCE_SUFFIXES = {".c", ".cpp", ".h", ".hpp", ".ino", ".tpp"}


def files_read(roots):
    """The source files the targets depend on, however deep."""
    seen, stack, files = set(), list(roots), set()
    while stack:
        node = stack.pop()
        if id(node) in seen:
            continue
        seen.add(id(node))
        path = Path(str(node.srcnode().get_abspath()) if hasattr(node, "srcnode") else str(node))
        if path.suffix in SOURCE_SUFFIXES and path.is_file():
            files.add(path)
        stack.extend(node.children())
    return files


def check_float_conversions(source, target, env):
    del source
    toolchain = Path(env.PioPlatform().get_package_dir("toolchain-xtensa")).resolve()
    project = Path(env.subst("$PROJECT_DIR")).resolve()
    found = []
    for path in sorted(files_read(target)):
        if toolchain in path.resolve().parents:
            continue
        found.extend((path, conversion) for conversion in
                     float_conversions(path.read_text(encoding="utf-8", errors="replace")))
    if found:
        print("\nESP8266 float format check FAILED: float printf and scanf are not linked")
        print("(scripts/esp8266_float_io.py), so these conversions would print or read nothing:")
        for path, conversion in found:
            shown = path.resolve().relative_to(project) if project in path.resolve().parents else path
            print(f"  - {shown}: {conversion}")
        env.Exit(1)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", env.VerboseAction(
    check_float_conversions, "Checking the float formats of $BUILD_DIR's sources"))
