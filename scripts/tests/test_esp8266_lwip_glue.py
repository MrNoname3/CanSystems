"""Unit tests for scripts/esp8266_lwip_glue.py: the SDK-replacing objects call the SDK's lwIP glue."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # scripts/ for `import esp8266_lwip_glue`
import esp8266_lwip_glue


def test_a_renamed_call_from_the_library_is_found() -> None:
    listing = ("libc5b/esp8266Net80211/esp8266Net80211Cnx.cpp.o:         U netif_set_down_LWIP2\n"
               "libc5b/esp8266Net80211/esp8266Net80211Cnx.cpp.o:         U dhcp_stop\n")
    assert esp8266_lwip_glue.offenders(listing) == [
        ("libc5b/esp8266Net80211/esp8266Net80211Cnx.cpp.o", "netif_set_down_LWIP2")]


def test_a_renamed_call_from_esp8266_main_is_found() -> None:
    listing = "lib1f0/esp8266Main/esp8266MainLwipIf.cpp.o:         U pbuf_alloc_LWIP2\n"
    assert esp8266_lwip_glue.offenders(listing) == [("lib1f0/esp8266Main/esp8266MainLwipIf.cpp.o", "pbuf_alloc_LWIP2")]


def test_the_glue_name_is_fine() -> None:
    listing = ("libc5b/esp8266Net80211/esp8266Net80211Hostap.cpp.o:         U netif_set_up\n"
               "libc5b/esp8266Net80211/esp8266Net80211Hostap.cpp.o:         U pbuf_free\n")
    assert esp8266_lwip_glue.offenders(listing) == []


def test_other_code_may_call_lwip_2() -> None:
    listing = ("FrameworkArduino/WiFiUdp.cpp.o:         U pbuf_free_LWIP2\n"
               "lib7e1/ESP8266WiFi/ESP8266WiFiSTA.cpp.o:         U dhcp_start_LWIP2\n")
    assert esp8266_lwip_glue.offenders(listing) == []


def test_a_definition_is_not_a_call() -> None:
    listing = "libc5b/esp8266Net80211/esp8266Net80211Cnx.cpp.o:00000010 T helper_LWIP2\n"
    assert esp8266_lwip_glue.offenders(listing) == []


def test_the_library_is_matched_as_a_directory() -> None:
    listing = "libc5b/esp8266Net80211Extra/glue.cpp.o:         U pbuf_free_LWIP2\n"
    assert esp8266_lwip_glue.offenders(listing) == []
