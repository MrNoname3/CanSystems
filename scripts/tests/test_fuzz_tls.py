"""Tests for the TLS fuzz runner: the handshakes a search starts from."""

import re

import fuzz_tls
import fuzz_wifi

HARNESS = (fuzz_wifi.PROJECT_DIR / "test/fuzz/fuzz_tls.cpp").read_text(encoding="utf-8")


def test_every_chain_of_the_harness_has_its_seeds() -> None:
    chains = HARNESS.split("chains = {", 1)[1].split("};", 1)[0]
    assert chains.count("&ownKey }") == fuzz_tls.CHAINS
    assert {f"{kind}-{n}" for kind in ("whole", "retry", "tls12") for n in range(fuzz_tls.CHAINS)} <= fuzz_tls.seeds().keys()


def test_the_first_byte_picks_a_start_that_exists() -> None:
    count = re.search(r"startCount = (\d+)U", HARNESS)
    assert count is not None
    assert all(data[0] < int(count.group(1)) for data in fuzz_tls.seeds().values())
    assert all((data[0] >= fuzz_tls.IMPOSTOR_MODES) == name.startswith("in-use") for name, data in fuzz_tls.seeds().items())
