"""Objects of the SDK-replacing libraries that reach lwIP 2 where the SDK expects its lwIP 1.4 glue.

lwIP 2's arch/cc.h, which user_interface.h pulls in, renames netif_set_up, pbuf_free, dhcp_stop and
the glue's other entry points to their *_LWIP2 forms by macro. The libraries stand in for SDK
objects that pass these the SDK's own netif and pbuf structures, which only the glue under the bare
name understands; a call through the renamed name runs lwIP 2 on the wrong structure. Such a name is
declared with asm("name") instead.
"""

import re

# nm -A prints a symbol as: the file (an archive's as archive:member), a colon, the value (blank
# for an undefined one), the type letter and the name.
NM_LINE = re.compile(r"^(.+?):(?:[0-9a-fA-F]+)?\s+([A-Za-z])\s+(\S+)$")

LIBRARIES = ("esp8266Net80211", "esp8266Wpa", "esp8266Main")
RENAMED = "_LWIP2"


def offenders(nm_output: str, libraries: tuple[str, ...] = LIBRARIES) -> list[tuple[str, str]]:
    """(file, name) for every object under a directory named after a library that refers to a renamed name."""
    found: set[tuple[str, str]] = set()
    for line in nm_output.splitlines():
        match = NM_LINE.match(line)
        if match is None:
            continue
        path, kind, symbol = match.groups()
        parts = path.replace("\\", "/").split("/")
        if kind == "U" and symbol.endswith(RENAMED) and any(library in parts for library in libraries):
            found.add((path, symbol))
    return sorted(found)
