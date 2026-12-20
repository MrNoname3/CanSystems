"""Fails an ESP8266 build that has a file call a name it wraps itself (see esp8266_wraps.py)."""

import subprocess
from pathlib import Path

Import("env")
from esp8266_wraps import offenders, wrapped_names


def check_wraps(source, target, env):
    del source, target
    wrapped = wrapped_names([str(flag) for flag in env.get("LINKFLAGS", [])])
    if not wrapped:
        return
    build_dir = Path(env.subst("$BUILD_DIR"))
    objects = [str(path.relative_to(build_dir)) for path in build_dir.rglob("*.o")]
    nm = env.subst("$CC").replace("-gcc", "-nm")
    listing = subprocess.run([nm, "-A", *objects], cwd=build_dir, capture_output=True, text=True,
                             check=True).stdout
    found = offenders(listing, wrapped)
    if found:
        print("\nESP8266 wrap check FAILED: these files call a name they wrap themselves, which the")
        print("linker sends into the wrap's literal pool; call __real_<name> there instead:")
        for path, name in found:
            print(f"  - {path}: {name}")
        env.Exit(1)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", env.VerboseAction(
    check_wraps, "Checking the link-time wraps in $BUILD_DIR"))
