"""Tests for the network fuzz runner: the lwIP version it takes from the builder."""

import fuzz_net


def test_the_builders_version_gives_a_commit() -> None:
    commit = fuzz_net.LWIP_COMMITS["STABLE-2_1_3_RELEASE"]
    assert fuzz_net.lwip_commit("TARGET = arduino\nUPSTREAM_VERSION = STABLE-2_1_3_RELEASE\n") == commit
    assert fuzz_net.lwip_commit("UPSTREAM_VERSION=STABLE-2_1_3_RELEASE   # a comment\n") == commit


def test_an_unknown_or_missing_version_gives_none() -> None:
    assert fuzz_net.lwip_commit("UPSTREAM_VERSION = STABLE-9_9_9_RELEASE\n") is None
    assert fuzz_net.lwip_commit("# UPSTREAM_VERSION = STABLE-2_1_3_RELEASE\n") is None
