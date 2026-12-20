"""Object files that call a name they also wrap with -Wl,--wrap, which the ESP8266 link gets wrong.

Once the Xtensa linker relaxes the literals of a file that defines __wrap_X, a call to X from that
same file is linked to an address inside the wrap's literal pool rather than to its code: an illegal
instruction the moment it runs. Calls from other files, the SDK's among them, are linked correctly.
Such a file calls the SDK through __real_X instead.
"""

import re

WRAP_FLAG = re.compile(r"--wrap=([A-Za-z_][A-Za-z0-9_]*)")
# nm -A prints a symbol as: the file (an archive's as archive:member), a colon, the value (blank
# for an undefined one), the type letter and the name.
NM_LINE = re.compile(r"^(.+?):(?:[0-9a-fA-F]+)?\s+([A-Za-z])\s+(\S+)$")


def wrapped_names(link_flags: list[str]) -> set[str]:
    """The names the link flags wrap."""
    names: set[str] = set()
    for flag in link_flags:
        names.update(WRAP_FLAG.findall(flag))
    return names


def offenders(nm_output: str, wrapped: set[str]) -> list[tuple[str, str]]:
    """(file, name) for every file that defines __wrap_name and refers to name as well."""
    defined: dict[str, set[str]] = {}
    undefined: dict[str, set[str]] = {}
    for line in nm_output.splitlines():
        match = NM_LINE.match(line)
        if match is None:
            continue
        path, kind, symbol = match.groups()
        if kind == "U":
            undefined.setdefault(path, set()).add(symbol)
        elif symbol.startswith("__wrap_"):
            defined.setdefault(path, set()).add(symbol[len("__wrap_"):])
    return sorted((path, name)
                  for path, names in defined.items()
                  for name in names & wrapped & undefined.get(path, set()))
