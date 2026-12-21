"""The two BearSSL commits that have to agree: the native tests' and the ESP8266 core's.

The firmware links the BearSSL the core ships, built from the commit its tools/sdk/ssl/bearssl
submodule records. The native suite builds lib/wifiSecurity against a BearSSL pinned by commit in
platformio.ini, so its crypto is only the firmware's crypto while the two commits match.
"""

import re
import subprocess
from pathlib import Path

SUBMODULE = "tools/sdk/ssl/bearssl"
NATIVE_PIN = re.compile(r"bearssl-esp8266\.git#([0-9a-f]{40})\b")
# git ls-tree prints a submodule as: mode, "commit", hash, a tab, the path.
LS_TREE_LINE = re.compile(r"^160000 commit ([0-9a-f]{40})\t")


def native_pin(lib_deps: str) -> str | None:
    """The BearSSL commit a lib_deps value pins, or None when it pins none."""
    match = NATIVE_PIN.search(lib_deps)
    return match.group(1) if match is not None else None


def core_pin(framework_dir: Path) -> str | None:
    """The commit the core's BearSSL submodule records, or None when git cannot tell."""
    try:
        listing = subprocess.run(["git", "-C", str(framework_dir), "ls-tree", "HEAD", SUBMODULE],
                                 capture_output=True, text=True, check=True).stdout
    except (subprocess.CalledProcessError, FileNotFoundError):
        return None
    match = LS_TREE_LINE.match(listing)
    return match.group(1) if match is not None else None


def pin_problem(native: str | None, core: str | None) -> str | None:
    """Why the two pins cannot be shown to agree, or None when they do."""
    if native is None:
        return "env:native_test pins no bearssl-esp8266 commit in its lib_deps"
    if core is None:
        return f"the ESP8266 core's {SUBMODULE} submodule commit could not be read"
    if native != core:
        return (f"env:native_test pins BearSSL {native[:12]}, the ESP8266 core is built from "
                f"{core[:12]}: set the native_test lib_deps pin to the core's commit")
    return None
