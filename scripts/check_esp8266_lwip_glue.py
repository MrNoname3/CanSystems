"""Fails an ESP8266 build whose SDK-replacing objects call lwIP 2 for the SDK (see esp8266_lwip_glue.py)."""

import subprocess
from pathlib import Path

Import("env")
from esp8266_lwip_glue import offenders


def check_lwip_glue(source, target, env):
    del source, target
    build_dir = Path(env.subst("$BUILD_DIR"))
    objects = [str(path.relative_to(build_dir)) for path in build_dir.rglob("*.o")]
    nm = env.subst("$CC").replace("-gcc", "-nm")
    listing = subprocess.run([nm, "-A", *objects], cwd=build_dir, capture_output=True, text=True,
                             check=True).stdout
    found = offenders(listing)
    if found:
        print("\nESP8266 lwIP glue check FAILED: these files reach lwIP 2 through a name its cc.h")
        print("renamed, where the SDK expects its lwIP 1.4 glue; bind the name with asm(\"name\"):")
        for path, name in found:
            print(f"  - {path}: {name}")
        env.Exit(1)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", env.VerboseAction(
    check_lwip_glue, "Checking the lwIP glue calls in $BUILD_DIR"))
