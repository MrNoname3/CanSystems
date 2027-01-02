"""Tests for the connection fuzz runner: the inputs a search starts from."""

import re

import fuzz_link
import fuzz_wifi

PEER = (fuzz_wifi.PROJECT_DIR / "test/fuzz/link/peer.h").read_text(encoding="utf-8")


def test_everybody_who_can_answer_has_a_seed() -> None:
    names = re.search(r"enum class Identity : uint8_t \{\s*([\w\s,]*),\s*Count\s*\};", PEER)
    assert names is not None
    assert len(names.group(1).split(",")) == fuzz_link.IDENTITIES
    assert {f"identity-{who}-{version}" for who in range(fuzz_link.IDENTITIES) for version in (0, 1)} <= fuzz_link.seeds().keys()
