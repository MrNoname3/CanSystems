"""Leaves the SDK's libwpa, libnet80211, libmain, libpp, libespnow and libphy out of the ESP8266 link.

The library named after each defines every function of it that is called: lib/esp8266Wpa,
lib/esp8266Net80211, lib/esp8266Main, lib/esp8266Pp, lib/esp8266Espnow and lib/esp8266Phy. Taking
the archives off the list makes that a property of the build: a reference only one of them could
answer fails the link instead of quietly bringing the SDK's code back.
"""

Import("env")

env.Replace(LIBS=[lib for lib in env["LIBS"] if lib not in ("wpa", "net80211", "main", "pp", "espnow", "phy")])
