"""Leaves the SDK's libwpa, libnet80211 and libmain out of the ESP8266 link.

lib/wifiSecurity defines every libwpa and libnet80211 function the rest of the SDK calls, and
lib/esp8266Main every libmain one, so the archives have nothing left to give. Taking them off the
list makes that a property of the build: a reference only one of them could answer fails the link
instead of quietly bringing the SDK's code back.
"""

Import("env")

env.Replace(LIBS=[lib for lib in env["LIBS"] if lib not in ("wpa", "net80211", "main")])
