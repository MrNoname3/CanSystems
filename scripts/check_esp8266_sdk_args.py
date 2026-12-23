"""Fails an ESP8266 build whose wifiSecurity prototypes pass the SDK too few arguments (see esp8266_sdk_args.py)."""

import subprocess
from pathlib import Path

Import("env")
from esp8266_sdk_args import argument_registers, offenders


def linked_archives(env) -> list[Path]:
    """The archives the link names, in its search order."""
    directories = [Path(env.subst(str(directory))) for directory in env.get("LIBPATH", [])]
    archives: list[Path] = []
    for name in env.get("LIBS", []):
        for directory in directories:
            archive = directory / f"lib{env.subst(str(name))}.a"
            if archive.is_file():
                archives.append(archive)
                break
    return archives


def check_sdk_args(source, target, env):
    del source, target
    sources = sorted(Path(env.subst("$PROJECT_DIR"), "lib", "wifiSecurity", "src").glob("*.cpp"))
    if not sources or not any(Path(env.subst("$BUILD_DIR")).rglob("wifiSecurity*.o")):
        return
    objdump = env.subst("$CC").replace("-gcc", "-objdump")
    read: dict[str, int] = {}
    for archive in linked_archives(env):
        listing = subprocess.run([objdump, "-d", str(archive)], capture_output=True, text=True, check=True).stdout
        for name, count in argument_registers(listing).items():
            read.setdefault(name, count)
    found = offenders({str(path.name): path.read_text() for path in sources}, read)
    if found:
        print("\nESP8266 SDK argument check FAILED: these prototypes pass fewer arguments than the SDK")
        print("function reads, so it takes the rest from whatever the registers hold:")
        for path, name, declared, wanted in found:
            print(f"  - {path}: {name} passes {declared} argument register(s), the SDK reads {wanted}")
        env.Exit(1)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", env.VerboseAction(
    check_sdk_args, "Checking the SDK prototypes in $BUILD_DIR"))
