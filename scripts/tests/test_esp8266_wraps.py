"""Unit tests for scripts/esp8266_wraps.py: no file calls a name it wraps itself."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # scripts/ for `import esp8266_wraps`
import esp8266_wraps

WRAPPED = {"ieee80211_send_mgmt", "sta_input"}


def test_wrapped_names_come_from_the_link_flags() -> None:
    flags = ["-Wl,--gc-sections", "-Wl,--wrap=sta_input", "-Wl,--wrap=ieee80211_send_mgmt"]
    assert esp8266_wraps.wrapped_names(flags) == WRAPPED


def test_a_file_calling_the_name_it_wraps_is_found() -> None:
    listing = ("build/glue.cpp.o:00000148 T __wrap_ieee80211_send_mgmt\n"
               "build/glue.cpp.o:         U ieee80211_send_mgmt\n"
               "build/glue.cpp.o:         U __real_ieee80211_send_mgmt\n")
    assert esp8266_wraps.offenders(listing, WRAPPED) == [("build/glue.cpp.o", "ieee80211_send_mgmt")]


def test_calling_the_real_name_is_fine() -> None:
    listing = ("build/glue.cpp.o:00000148 T __wrap_ieee80211_send_mgmt\n"
               "build/glue.cpp.o:         U __real_ieee80211_send_mgmt\n")
    assert esp8266_wraps.offenders(listing, WRAPPED) == []


def test_another_file_may_call_the_wrapped_name() -> None:
    listing = ("build/glue.cpp.o:00000148 T __wrap_ieee80211_send_mgmt\n"
               "build/softap.cpp.o:         U ieee80211_send_mgmt\n")
    assert esp8266_wraps.offenders(listing, WRAPPED) == []


def test_archive_members_are_told_apart() -> None:
    listing = ("libglue.a:glue.o:00000148 T __wrap_sta_input\n"
               "libglue.a:other.o:         U sta_input\n"
               "libglue.a:glue.o:         U sta_input\n")
    assert esp8266_wraps.offenders(listing, WRAPPED) == [("libglue.a:glue.o", "sta_input")]


def test_a_name_that_is_not_wrapped_is_ignored() -> None:
    listing = ("build/glue.cpp.o:00000010 T __wrap_malloc\n"
               "build/glue.cpp.o:         U malloc\n")
    assert esp8266_wraps.offenders(listing, WRAPPED) == []
