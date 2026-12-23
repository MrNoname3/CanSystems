"""SDK functions the SDK-replacing libraries declare with fewer arguments than the SDK reads.

The libraries call into, and stand in for, objects of the ESP8266 NonOS SDK, whose prototypes they
write themselves. A prototype short of an argument compiles and links, and the SDK function then takes
whatever the register held. Under the call0 ABI the arguments travel in a2 to a7, a 64-bit one in
an even-numbered pair, so the highest of them a function reads before writing it bounds what its
prototype must pass.
"""

import re

FIRST_ARGUMENT = 2
LAST_ARGUMENT = 7
SCAN_LIMIT = 80  # instructions read from a function's entry, enough to see its arguments saved

# A top-level prototype on one line, its symbol bound by asm("name") or else its own name.
PROTOTYPE = re.compile(r'^(?:extern\s+)?[A-Za-z_][\w\s*:&<>]*?\b(\w+)\(([^;{}()]*)\)\s*(?:asm\("(\w+)"\))?;\s*$')
FUNCTION = re.compile(r"^[0-9a-f]+ <([^>]+)>:$")
REGISTER = re.compile(r"a(\d+)")
WIDE = re.compile(r"\b(?:u?int64_t|long\s+long|double)\b")
VA_LIST = re.compile(r"\bva_list\b")
VA_LIST_REGISTERS = 3  # the Xtensa va_list is a three-word struct passed by value


def registers_of(parameters: str) -> int | None:
    """Argument registers a parameter list fills, or None for one this check cannot count."""
    parameters = parameters.strip()
    if parameters in ("", "void"):
        return 0
    if "..." in parameters:
        return None
    used = 0
    for parameter in parameters.split(","):
        if VA_LIST.search(parameter) and "*" not in parameter:
            used += VA_LIST_REGISTERS
        elif WIDE.search(parameter) and "*" not in parameter:
            used += used % 2 + 2  # an even-numbered pair: a2/a3, a4/a5, a6/a7
        else:
            used += 1
    return used


def declared_registers(source: str) -> dict[str, int]:
    """The argument registers each top-level prototype of a source file passes, by symbol."""
    declared: dict[str, int] = {}
    for line in source.splitlines():
        match = PROTOTYPE.match(line)
        if match is None:
            continue
        count = registers_of(match.group(2))
        if count is not None:
            declared[match.group(3) or match.group(1)] = count
    return declared


def is_store_or_branch(mnemonic: str) -> bool:
    """An instruction whose register operands are all read: a store or a branch."""
    return mnemonic.startswith(("s32", "s16", "s8", "b")) or mnemonic == "bnez.n" or mnemonic == "beqz.n"


def read_registers(instructions: list[tuple[str, list[str]]]) -> int:
    """How many argument registers a function reads before writing them, from its entry."""
    written: set[int] = set()
    highest = FIRST_ARGUMENT - 1
    for mnemonic, operands in instructions[:SCAN_LIMIT]:
        if mnemonic.startswith(("call", "ret", "j")):
            break
        registers = [int(match.group(1)) for operand in operands if (match := REGISTER.fullmatch(operand))]
        if not registers:
            continue
        sources = registers if is_store_or_branch(mnemonic) else registers[1:]
        for register in sources:
            if FIRST_ARGUMENT <= register <= LAST_ARGUMENT and register not in written:
                highest = max(highest, register)
        if not is_store_or_branch(mnemonic):
            written.add(registers[0])
    return highest - FIRST_ARGUMENT + 1


def argument_registers(disassembly: str) -> dict[str, int]:
    """The argument registers each function of an objdump -d listing reads; the first definition wins."""
    functions: dict[str, list[tuple[str, list[str]]]] = {}
    current: list[tuple[str, list[str]]] | None = None
    for line in disassembly.splitlines():
        match = FUNCTION.match(line)
        if match is not None:
            name = match.group(1)
            current = None if name in functions else functions.setdefault(name, [])
            continue
        fields = line.split("\t")
        if current is None or len(fields) < 4:
            continue
        current.append((fields[2].strip(), [operand.strip() for operand in fields[3].split(",")]))
    return {name: read_registers(instructions) for name, instructions in functions.items()}


def mismatches(declared: dict[str, int], read: dict[str, int]) -> list[tuple[str, int, int]]:
    """(symbol, registers declared, registers the SDK reads) where the SDK reads more."""
    return sorted((name, count, read[name]) for name, count in declared.items() if name in read and read[name] > count)


def offenders(sources: dict[str, str], read: dict[str, int]) -> list[tuple[str, str, int, int]]:
    """(file, symbol, registers declared, registers read) for every short prototype, file by file."""
    return [(path, *found) for path, text in sorted(sources.items()) for found in mismatches(declared_registers(text), read)]
