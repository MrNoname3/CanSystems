"""Fails an ESP8266 build whose core uses another BearSSL than the native tests (see bearssl_pin.py)."""

from pathlib import Path

Import("env")
from bearssl_pin import core_pin, native_pin, pin_problem

# The project config hands a multi-line option back as a list of its lines.
lib_deps = env.GetProjectConfig().get("env:native_test", "lib_deps")
problem = pin_problem(
    native_pin("\n".join(lib_deps)),
    core_pin(Path(env.PioPlatform().get_package_dir("framework-arduinoespressif8266"))),
)
if problem is not None:
    print(f"BearSSL pin mismatch: {problem}")
    env.Exit(1)
