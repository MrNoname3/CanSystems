"""Leaves the SDK's libwpa out of the ESP8266 link.

lib/wifiSecurity defines every libwpa function the rest of the SDK calls (wifiSecurityLibwpa.cpp
and wifiSecuritySoftAp.cpp), so the archive has nothing left to give. Taking it off the list makes
that a property of the build: a reference only libwpa could answer fails the link instead of
quietly bringing the SDK's code back.
"""

Import("env")

env.Replace(LIBS=[lib for lib in env["LIBS"] if lib != "wpa"])
