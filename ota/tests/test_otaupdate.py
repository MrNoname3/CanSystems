"""Unit tests for otaUpdate.py: config, payload derivation, and OTA framing.

Covers the pure / wire-level parts (port + topic + JSON + firmware-id derivation, and
the piece-splitting that builds the OTA frames) with no MQTT network I/O — the transfer's
MQTT client is swapped for a recorder. The whole module skips if the otaUpdate runtime
deps (paho-mqtt, tqdm, pyyaml) are absent, so it never hard-fails a deps-less environment.
"""

import base64
import hashlib
import json
import logging
import sys
import time
from collections import deque as Deque
from pathlib import Path
from typing import Any, Callable, Dict, Optional, cast

import pytest

# otaUpdate imports paho/tqdm/yaml at module load; skip everything if they are missing.
pytest.importorskip("paho.mqtt.client")
pytest.importorskip("tqdm")
pytest.importorskip("yaml")

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # ota/ for `import otaUpdate`
import otaUpdate as ota


def _write(tmp_path: Path, name: str, data: bytes) -> Path:
    path = tmp_path / name
    path.write_bytes(data)
    return path


_CERTIFICATE = b"-----BEGIN CERTIFICATE-----\nMAA=\n-----END CERTIFICATE-----\n"


@pytest.fixture(autouse=True)
def _stub_tqdm(monkeypatch: pytest.MonkeyPatch) -> None:  # pyright: ignore[reportUnusedFunction]  # pytest autouse fixture
    """Replace tqdm with a no-op so the state-machine tests draw no progress bars."""
    class _StubBar:
        def __init__(self, *args: Any, **kwargs: Any) -> None:
            pass

        def update(self, _n: object) -> None:
            pass

        def close(self) -> None:
            pass

    monkeypatch.setattr(ota, "tqdm", _StubBar)


# --- MQTTConfig: default port resolution and validation --------------------

@pytest.mark.parametrize("protocol, tls, expected_port", [
    ("mqtt", False, 1883),
    ("mqtt", True, 8883),
    ("ws", False, 80),
    ("ws", True, 443),
])
def test_mqttconfig_default_port(protocol: str, tls: bool, expected_port: int) -> None:
    assert ota.MQTTConfig(protocol=protocol, host="broker", tls_enabled=tls).port == expected_port


def test_mqttconfig_explicit_port_kept() -> None:
    assert ota.MQTTConfig(host="broker", port=12345).port == 12345


def test_mqttconfig_autogenerates_client_id() -> None:
    assert ota.MQTTConfig(host="broker").client_id.startswith("Python_OTA_")


def test_mqttconfig_bad_protocol() -> None:
    with pytest.raises(ValueError):
        ota.MQTTConfig(protocol="amqp", host="broker")


def test_mqttconfig_port_out_of_range() -> None:
    with pytest.raises(ValueError):
        ota.MQTTConfig(host="broker", port=70000)


def test_mqttconfig_empty_host() -> None:
    with pytest.raises(ValueError):
        ota.MQTTConfig(host="   ")


# --- ConfigManager: secrets.yaml loading ------------------------------------

def _write_secrets(tmp_path: Path, content: str) -> "ota.ConfigManager":
    """Write a secrets.yaml into tmp_path and return a ConfigManager rooted there."""
    (tmp_path / "secrets.yaml").write_text(content, encoding="utf-8")
    return ota.ConfigManager(str(tmp_path / "otaUpdate.py"))


def test_broker_section_builds_mqtt_config(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, """
broker:
  protocol: ws
  host: broker.example.com
  username: user
  password: pass
  tls_enabled: true
""")
    config = manager.load_mqtt_config()
    assert config.protocol == "ws"
    assert config.host == "broker.example.com"
    assert config.port == 443  # ws + TLS default
    assert config.username == "user"
    assert config.tls_enabled is True


def test_a_broker_section_that_says_nothing_of_tls_uses_it(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, """
broker:
  host: broker
  username: user
  password: pass
""")
    config = manager.load_mqtt_config()
    assert config.tls_enabled is True
    assert config.port == 8883


def test_relative_cafile_resolves_against_ota_dir(tmp_path: Path) -> None:
    (tmp_path / "ca.crt").write_bytes(b"cert")
    manager = _write_secrets(tmp_path, """
broker:
  host: broker
  tls_enabled: true
  cafile: ca.crt
""")
    assert manager.load_mqtt_config().cafile == str(tmp_path / "ca.crt")


def test_missing_secrets_file_raises(tmp_path: Path) -> None:
    manager = ota.ConfigManager(str(tmp_path / "otaUpdate.py"))
    with pytest.raises(FileNotFoundError):
        manager.load_mqtt_config()


def test_missing_broker_section_raises(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, "devices: {}\n")
    with pytest.raises(ValueError):
        manager.load_mqtt_config()


def test_device_secrets_merge_defaults_and_overrides(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, """
server_defaults:
  mqttServerUrl: broker.example.com
  mqttServerPort: 8883
devices:
  aabbccddeeff:
    mqttUserName: dev
    mqttPassword: secret
    mqttServerPort: 443
""")
    secrets = manager.device_server_secrets("aabbccddeeff")
    assert secrets == {
        "mqttServerUrl": "broker.example.com",
        "mqttServerPort": 443,  # device entry overrides the default
        "mqttUserName": "dev",
        "mqttPassword": "secret",
    }


def test_device_secrets_unknown_mac_raises(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, "devices: {aabbccddeeff: {mqttUserName: x}}\n")
    with pytest.raises(ValueError):
        manager.device_server_secrets("000000000000")


def test_pio_command_override(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, "pio: /custom/pio\n")
    assert manager.pio_command() == "/custom/pio"


# --- DeviceConfig: topic construction --------------------------------------

def test_deviceconfig_topics() -> None:
    device = ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x")
    assert device.send_topic == "iot/stod/AABBCCDDEEFF/common"
    assert device.receive_topic == "iot/dtos/AABBCCDDEEFF/common"


# --- FirmwareManager: size, md5, firmware id -------------------------------

def test_firmware_size_and_md5(tmp_path: Path) -> None:
    blob = b"\x01\x02project_esp32_can\x00trailing"
    firmware = ota.FirmwareManager(_write(tmp_path, "firmware.bin", blob), "project_esp32_can")
    assert firmware.size == len(blob)
    assert firmware.md5 == hashlib.md5(blob).hexdigest()


def test_firmware_id_is_the_environment_the_image_was_built_for(tmp_path: Path) -> None:
    blob = b"....project_esp8266_thermo\x00...."
    firmware = ota.FirmwareManager(_write(tmp_path, "firmware.bin", blob), "project_esp8266_thermo")
    assert firmware.firmware_id == "project_esp8266_thermo"


def test_an_image_built_for_another_environment_is_refused(tmp_path: Path) -> None:
    # The rad build sitting in the thermo's build directory: the device's own binId check would
    # pass it, because the name it is sent under matches the node it is sent to.
    blob = b"....project_esp8266_rad\x00...."
    firmware = ota.FirmwareManager(_write(tmp_path, "firmware.bin", blob), "project_esp8266_thermo")
    with pytest.raises(ValueError):
        _ = firmware.firmware_id


def test_an_image_without_any_environment_name_is_refused(tmp_path: Path) -> None:
    firmware = ota.FirmwareManager(_write(tmp_path, "firmware.bin", b"no id here"), "project_esp8266_thermo")
    with pytest.raises(ValueError):
        _ = firmware.firmware_id


def test_a_name_that_only_appears_as_a_prefix_is_refused(tmp_path: Path) -> None:
    # "project_esp8266_thermo2" contains the shorter name, but is a different build.
    blob = b"....project_esp8266_thermo2\x00...."
    firmware = ota.FirmwareManager(_write(tmp_path, "firmware.bin", blob), "project_esp8266_thermo")
    with pytest.raises(ValueError):
        _ = firmware.firmware_id


# --- FileDataProvider: JSON minification + comment stripping ---------------

def test_json_is_serialized_compact(tmp_path: Path) -> None:
    src = '{\n  "a": 1,\n  "b": [1, 2, 3]\n}\n'
    provider = ota.FileDataProvider(_write(tmp_path, "config.json", src.encode()))
    assert provider.data == b'{"a":1,"b":[1,2,3]}'


def test_json_comments_stripped(tmp_path: Path) -> None:
    src = '{\n  // line comment\n  "a": 1, /* block */ "b": "//not a comment"\n}'
    provider = ota.FileDataProvider(_write(tmp_path, "config.json", src.encode()))
    assert provider.data == b'{"a":1,"b":"//not a comment"}'


def test_non_json_passthrough(tmp_path: Path) -> None:
    blob = b"\x00\x01raw bytes\xff"
    provider = ota.FileDataProvider(_write(tmp_path, "blob.bin", blob))
    assert provider.data == blob


def test_invalid_json_raises(tmp_path: Path) -> None:
    provider = ota.FileDataProvider(_write(tmp_path, "bad.json", b"{not valid"))
    with pytest.raises(ValueError):
        _ = provider.data


# --- server.json renderer ----------------------------------------------------

_SECRET_FIELDS = {
    "mqttUserName": "dev",
    "mqttPassword": "secret",
    "mqttServerUrl": "broker.example.com",
    "mqttServerPort": 8883,
}


def test_render_server_json_compact_and_ordered() -> None:
    rendered = ota.render_server_json(
        {**_SECRET_FIELDS, "ssid": "wifi", "password": "wpa"},
        {"haDiscovery": True},
    )
    assert rendered == (
        b'{"mqttUserName":"dev","mqttPassword":"secret","mqttServerUrl":"broker.example.com",'
        b'"mqttServerPort":8883,"haDiscovery":true,"ssid":"wifi","password":"wpa"}'
    )


def test_server_json_rules_describe_what_the_renderer_accepts() -> None:
    rules = ota.server_json_rules()
    full = {**_SECRET_FIELDS, "ssid": "wifi", "password": "wpa", "haDiscovery": True}
    assert list(json.loads(ota.render_server_json(full, {}))) == rules["fields"]
    for key in rules["required"]:
        with pytest.raises(ValueError, match=key):
            ota.render_server_json({k: v for k, v in full.items() if k != key}, {})
    for key, maximum in rules["maxBytes"].items():
        ota.render_server_json({**full, key: "ő" * (maximum // 2)}, {})
        with pytest.raises(ValueError, match=key):
            ota.render_server_json({**full, key: "x" * (maximum + 1)}, {})


def test_render_server_json_optional_fields_omitted() -> None:
    parsed = json.loads(ota.render_server_json(_SECRET_FIELDS, {}))
    assert set(parsed) == set(_SECRET_FIELDS)  # no haDiscovery / ssid / password key emitted


@pytest.mark.parametrize(("ssid", "password"), [
    ("s" * 32, "p" * 63),
    ("é" * 16, "é" * 31 + "p"),
])
def test_render_server_json_accepts_full_wifi_lengths(ssid: str, password: str) -> None:
    parsed = json.loads(ota.render_server_json({**_SECRET_FIELDS, "ssid": ssid, "password": password}, {}))
    assert parsed["ssid"] == ssid
    assert parsed["password"] == password


@pytest.mark.parametrize(("field", "value"), [
    ("ssid", ""),
    ("ssid", "s" * 33),
    ("ssid", "é" * 17),
    ("ssid", "wifi\0hidden"),
    ("ssid", None),
    ("ssid", 123),
    ("password", ""),
    ("password", "p" * 64),
    ("password", "aB09" * 16),
    ("password", "é" * 32),
    ("password", "secretpw\0hidden"),
    ("password", None),
    ("password", 123),
])
def test_render_server_json_rejects_invalid_wifi_fields(field: str, value: object) -> None:
    fields = {**_SECRET_FIELDS, "ssid": "wifi", "password": "secretpw", field: value}
    with pytest.raises(ValueError, match=field):
        ota.render_server_json(fields, {})


@pytest.mark.parametrize(("field", "value"), [
    ("mqttUserName", "u" * 48),
    ("mqttUserName", "é" * 24),
    ("mqttPassword", "p" * 48),
    ("mqttPassword", "é" * 24),
    ("mqttServerUrl", "h" * 56 + ".example"),
])
def test_render_server_json_accepts_full_mqtt_lengths(field: str, value: str) -> None:
    parsed = json.loads(ota.render_server_json({**_SECRET_FIELDS, field: value}, {}))
    assert parsed[field] == value


@pytest.mark.parametrize(("field", "value"), [
    ("mqttUserName", ""),
    ("mqttUserName", "u" * 49),
    ("mqttUserName", "é" * 25),
    ("mqttUserName", "user\0hidden"),
    ("mqttUserName", None),
    ("mqttUserName", 123),
    ("mqttPassword", ""),
    ("mqttPassword", "p" * 49),
    ("mqttPassword", "é" * 25),
    ("mqttPassword", "pass\0hidden"),
    ("mqttPassword", None),
    ("mqttPassword", 123),
    ("mqttServerUrl", ""),
    ("mqttServerUrl", "h" * 65),
    ("mqttServerUrl", "é" * 33),
    ("mqttServerUrl", "broker.example.com\0hidden"),
    ("mqttServerUrl", None),
    ("mqttServerUrl", 123),
])
def test_render_server_json_rejects_invalid_mqtt_fields(field: str, value: object) -> None:
    with pytest.raises(ValueError, match=field):
        ota.render_server_json({**_SECRET_FIELDS, field: value}, {})


@pytest.mark.parametrize("port", [1, 65535])
def test_render_server_json_accepts_port_bounds(port: int) -> None:
    parsed = json.loads(ota.render_server_json({**_SECRET_FIELDS, "mqttServerPort": port}, {}))
    assert parsed["mqttServerPort"] == port


@pytest.mark.parametrize("port", [0, 65536, -1, True, False, "8883", 8883.0, None])
def test_render_server_json_rejects_invalid_port(port: object) -> None:
    with pytest.raises(ValueError, match="mqttServerPort"):
        ota.render_server_json({**_SECRET_FIELDS, "mqttServerPort": port}, {})


def test_render_server_json_missing_required_raises() -> None:
    incomplete = {k: v for k, v in _SECRET_FIELDS.items() if k != "mqttPassword"}
    with pytest.raises(ValueError, match="mqttPassword"):
        ota.render_server_json(incomplete, {})


def test_render_server_json_unknown_field_raises() -> None:
    with pytest.raises(ValueError, match="mqttUsername"):
        ota.render_server_json({**_SECRET_FIELDS, "mqttUsername": "typo"}, {})


# --- DeviceManager: file entry parsing (local_path vs render) ---------------

def _file_parser(tmp_path: Path) -> "ota.DeviceManager":
    return ota.DeviceManager(str(tmp_path / "otaUpdate.py"))


def test_parse_file_render_entry(tmp_path: Path) -> None:
    entry = _file_parser(tmp_path)._parse_file(
        {"name": "Server config", "render": "server_json", "device_path": "/config/server.json"},
        mac="aabbccddeeff",
    )
    assert entry.render == "server_json"
    assert entry.local_path is None


def test_parse_file_local_and_render_conflict(tmp_path: Path) -> None:
    with pytest.raises(ValueError):
        _file_parser(tmp_path)._parse_file(
            {"name": "x", "local_path": "a", "render": "server_json", "device_path": "/x"},
            mac="aabbccddeeff",
        )


def test_parse_file_neither_source_raises(tmp_path: Path) -> None:
    with pytest.raises(ValueError):
        _file_parser(tmp_path)._parse_file({"name": "x", "device_path": "/x"}, mac="aabbccddeeff")


def test_parse_file_unknown_render_type(tmp_path: Path) -> None:
    with pytest.raises(ValueError):
        _file_parser(tmp_path)._parse_file(
            {"name": "x", "render": "nope", "device_path": "/x"}, mac="aabbccddeeff"
        )


def test_parse_file_inline_content_entry(tmp_path: Path) -> None:
    entry = _file_parser(tmp_path)._parse_file(
        {"name": "Tube config", "content": {"tube": 1}, "device_path": "/config/tube.json"},
        mac="aabbccddeeff",
    )
    assert entry.content == {"tube": 1}
    assert entry.local_path is None and entry.render is None


def test_parse_file_content_must_be_mapping(tmp_path: Path) -> None:
    with pytest.raises(ValueError):
        _file_parser(tmp_path)._parse_file(
            {"name": "x", "content": [1, 2], "device_path": "/x"}, mac="aabbccddeeff"
        )


def test_parse_file_pio_env_needs_a_local_path(tmp_path: Path) -> None:
    with pytest.raises(ValueError):
        _file_parser(tmp_path)._parse_file(
            {"name": "x", "render": "server_json", "device_path": "/x", "pio_env": "some_env"},
            mac="aabbccddeeff",
        )


def test_parse_file_keeps_the_named_environment(tmp_path: Path) -> None:
    entry = _file_parser(tmp_path)._parse_file(
        {"name": "fw", "local_path": "fw.bin", "device_path": "/fw.bin",
         "pio_env": "nanoatmega328_alert"},
        mac="aabbccddeeff",
    )
    assert entry.pio_env == "nanoatmega328_alert"


def test_parse_file_content_and_render_conflict(tmp_path: Path) -> None:
    with pytest.raises(ValueError):
        _file_parser(tmp_path)._parse_file(
            {"name": "x", "content": {}, "render": "server_json", "device_path": "/x"},
            mac="aabbccddeeff",
        )


# --- build_file_provider ------------------------------------------------------

def _device_with_secrets(tmp_path: Path) -> "tuple[ota.DeviceEntry, ota.ConfigManager]":
    manager = _write_secrets(tmp_path, """
server_defaults:
  mqttServerUrl: broker.example.com
  mqttServerPort: 8883
devices:
  aabbccddeeff:
    mqttUserName: dev
    mqttPassword: secret
""")
    device = ota.DeviceEntry(mac="aabbccddeeff", server_config={"haDiscovery": True})
    return device, manager


def test_provider_renders_server_json(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="Server config", device_path="/config/server.json", render="server_json")
    provider = ota.build_file_provider(entry, device, manager)
    parsed = json.loads(provider.data)
    assert parsed["mqttUserName"] == "dev"
    assert parsed["haDiscovery"] is True
    assert provider.size == len(provider.data)
    assert provider.md5 == hashlib.md5(provider.data).hexdigest()


def test_provider_reads_local_file(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    source = _write(tmp_path, "blob.bin", b"\x00\x01")
    entry = ota.FileEntry(name="blob", device_path="/blob.bin", local_path=source)
    assert ota.build_file_provider(entry, device, manager).data == b"\x00\x01"


def test_certificate_provider_normalizes_custom_source_without_rewriting_it(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    raw = b'\xef\xbb\xbf' + _CERTIFICATE.replace(b'\n', b'\r\n') + _CERTIFICATE
    source = _write(tmp_path, "custom-source.bin", raw)
    entry = ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt", local_path=source)
    provider = ota.build_file_provider(entry, device, manager)
    assert provider.data == _CERTIFICATE
    assert provider.size == len(_CERTIFICATE)
    assert provider.md5 == hashlib.md5(_CERTIFICATE).hexdigest()
    assert source.read_bytes() == raw
    assert _transferred_payload(entry, device, manager) == _CERTIFICATE


def test_default_certificate_transfer_uses_shared_normalization(tmp_path: Path) -> None:
    source = _write(tmp_path, "custom-source.bin", _CERTIFICATE.replace(b'\n', b'\r\n'))
    entry = ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt", local_path=source)
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address="a1b2c3d4e5f6", project_name="x"), ota.MQTTConfig(host="broker"), entry)
    assert transfer.data == _CERTIFICATE


@pytest.mark.parametrize("raw", [b"invalid-private-input", b"\xff\xfe"])
def test_invalid_certificate_payload_is_rejected_without_echoing_contents(tmp_path: Path, raw: bytes) -> None:
    device, manager = _device_with_secrets(tmp_path)
    source = _write(tmp_path, "custom-source.bin", raw)
    entry = ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt", local_path=source)
    provider = ota.build_file_provider(entry, device, manager)
    with pytest.raises(ValueError, match="certificate") as error:
        _ = provider.data
    assert "invalid-private-input" not in str(error.value)


def test_provider_serializes_inline_content(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="Tube config", device_path="/config/tube.json",
                          content={"tube": 1})
    assert ota.build_file_provider(entry, device, manager).data == b'{"tube":1}'


def test_provider_accepts_an_image_from_the_named_environment(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    source = _write(tmp_path, "fw.bin", b"\x00nanoatmega328_alert\x00\xff")
    entry = ota.FileEntry(name="fw", device_path="/canAlertFw.bin", local_path=source,
                          pio_env="nanoatmega328_alert")
    assert ota.build_file_provider(entry, device, manager).size == len(source.read_bytes())


def test_provider_refuses_an_image_from_another_environment(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    # A valid image of the other CAN node: same shape, same checksum machinery, wrong device.
    source = _write(tmp_path, "fw.bin", b"\x00nanoatmega328_irrigation\x00\xff")
    entry = ota.FileEntry(name="fw", device_path="/canAlertFw.bin", local_path=source,
                          pio_env="nanoatmega328_alert")
    with pytest.raises(ValueError):
        ota.build_file_provider(entry, device, manager)


def test_provider_missing_local_file_raises(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="gone", device_path="/gone", local_path=tmp_path / "gone")
    with pytest.raises(FileNotFoundError):
        ota.build_file_provider(entry, device, manager)


def test_rendered_transfer_start_message(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="Server config", device_path="/config/server.json", render="server_json")
    provider = ota.build_file_provider(entry, device, manager)
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address="aabbccddeeff", project_name="x"),
        ota.MQTTConfig(host="broker"),
        entry,
        provider,
    )
    message = transfer._build_start_message()
    assert message["name"] == "/config/server.json"
    assert message["fileSize"] == provider.size
    assert message["md5"] == provider.md5
    assert "binId" not in message


# --- CA bundle: system trust store extraction + on-demand generation --------

class _FakeSSLContext:
    """Stands in for the ssl context: a fixed two-root 'trust store'."""

    _STORE = (
        ({"subject": ((("commonName", "ISRG Root X1"),),)}, b"der-x1"),
        ({"subject": ((("countryName", "US"),), (("commonName", "ISRG Root X2"),))}, b"der-x2"),
    )

    def get_ca_certs(self, binary_form: bool = False) -> Any:
        return [der if binary_form else info for info, der in self._STORE]


def test_extract_ca_roots_ordered_pem(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.ssl, "create_default_context", _FakeSSLContext)
    bundle = ota.extract_system_ca_roots(["ISRG Root X2", "ISRG Root X1"])
    assert bundle.count(b"BEGIN CERTIFICATE") == 2
    # Requested order is preserved: X2 first.
    assert bundle == (ota.ssl.DER_cert_to_PEM_cert(b"der-x2")
                      + ota.ssl.DER_cert_to_PEM_cert(b"der-x1")).encode("ascii")


def test_extract_ca_roots_missing_raises(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.ssl, "create_default_context", _FakeSSLContext)
    with pytest.raises(ValueError, match="No Such Root"):
        ota.extract_system_ca_roots(["ISRG Root X1", "No Such Root"])


def test_extract_default_roots_from_real_system_store() -> None:
    """Integration: the real trust store must contain the Let's Encrypt roots."""
    bundle = ota.extract_system_ca_roots(ota.ConfigManager.DEFAULT_CA_ROOTS)
    assert bundle.count(b"BEGIN CERTIFICATE") == 2
    assert bundle.decode("ascii").strip().endswith("END CERTIFICATE-----")


def test_normalization_preserves_real_x509_roots() -> None:
    bundle = ota.extract_system_ca_roots(ota.ConfigManager.DEFAULT_CA_ROOTS)
    normalized = ota.normalize_certificate_bundle(bundle.replace(b'\n', b'\r\n') + bundle)
    assert normalized == bundle
    context = ota.ssl.SSLContext(ota.ssl.PROTOCOL_TLS_CLIENT)
    context.load_verify_locations(cadata=normalized.decode('ascii'))
    assert len(context.get_ca_certs(binary_form=True)) == 2


def test_ca_roots_default_and_override(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, "broker: {host: b}\n")
    assert manager.ca_roots() == ["ISRG Root X1", "ISRG Root X2"]
    manager = _write_secrets(tmp_path, "ca_roots: [My Private CA]\n")
    assert manager.ca_roots() == ["My Private CA"]


def test_ca_roots_invalid_raises(tmp_path: Path) -> None:
    manager = _write_secrets(tmp_path, "ca_roots: []\n")
    with pytest.raises(ValueError):
        manager.ca_roots()


def test_missing_ca_bundle_is_generated_once(tmp_path: Path,
                                             monkeypatch: pytest.MonkeyPatch) -> None:
    device, manager = _device_with_secrets(tmp_path)
    calls: list[list[str]] = []

    def fake_extract(names: list[str]) -> bytes:
        calls.append(names)
        return _CERTIFICATE

    monkeypatch.setattr(ota, "extract_system_ca_roots", fake_extract)
    entry = ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt",
                          local_path=manager.ca_bundle_path)

    provider = ota.build_file_provider(entry, device, manager)
    assert provider.data == _CERTIFICATE
    assert manager.ca_bundle_path.read_bytes() == _CERTIFICATE
    assert calls == [["ISRG Root X1", "ISRG Root X2"]]

    # Second build reuses the file - no second extraction.
    ota.build_file_provider(entry, device, manager)
    assert calls == [["ISRG Root X1", "ISRG Root X2"]]


def test_existing_ca_bundle_never_overwritten(tmp_path: Path,
                                              monkeypatch: pytest.MonkeyPatch) -> None:
    device, manager = _device_with_secrets(tmp_path)
    raw = _CERTIFICATE.replace(b'\n', b'\r\n')
    manager.ca_bundle_path.write_bytes(raw)

    def fail_extract(names: list[str]) -> bytes:
        pytest.fail("must not extract")

    monkeypatch.setattr(ota, "extract_system_ca_roots", fail_extract)
    entry = ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt",
                          local_path=manager.ca_bundle_path)
    assert ota.build_file_provider(entry, device, manager).data == _CERTIFICATE
    assert manager.ca_bundle_path.read_bytes() == raw


def test_missing_non_ca_file_still_raises(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="other", device_path="/x", local_path=tmp_path / "other.bin")
    with pytest.raises(FileNotFoundError):
        ota.build_file_provider(entry, device, manager)


# --- Device-identity preflight check -----------------------------------------

_DEVICE_SECRETS = {
    "mqttServerUrl": "broker.example.com",
    "mqttServerPort": 8883,
    "mqttUserName": "dev",
    "mqttPassword": "secret",
}


class _FakeVerifyClient:
    """Stands in for paho's Client in verify_device_connection tests."""

    behavior = "accept"          # "accept" | "reject" | "raise" | "silent"
    last: "_FakeVerifyClient | None" = None

    def __init__(self, client_id: str = "", callback_api_version: Any = None,
                 transport: str = "") -> None:
        self.client_id = client_id
        self.transport = transport
        self.username: str | None = None
        self.ca_certs: str | None = None
        self.on_connect: Any = None
        self.disconnected = False
        _FakeVerifyClient.last = self

    def username_pw_set(self, username: str, password: str) -> None:
        self.username = username

    def tls_set(self, ca_certs: str) -> None:
        self.ca_certs = ca_certs

    def connect(self, host: str, port: int, keepalive: int) -> None:
        if self.behavior == "raise":
            raise OSError("TLS handshake failed")

    def loop(self, timeout: float = 0.1) -> None:
        if self.behavior == "accept":
            self.on_connect(self, None, None, 0, None)
        elif self.behavior == "reject":
            self.on_connect(self, None, None, 5, None)  # not authorized

    def disconnect(self) -> None:
        self.disconnected = True


@pytest.fixture
def _fake_verify_client(monkeypatch: pytest.MonkeyPatch) -> "type[_FakeVerifyClient]":  # pyright: ignore[reportUnusedFunction]  # pytest fixture

    monkeypatch.setattr(ota.mqtt, "Client", _FakeVerifyClient)
    _FakeVerifyClient.behavior = "accept"
    return _FakeVerifyClient


def test_identity_check_accepts(tmp_path: Path,
                                _fake_verify_client: "type[_FakeVerifyClient]") -> None:
    cafile = _write(tmp_path, "ca.crt", b"PEM")
    assert ota.verify_device_connection(_DEVICE_SECRETS, cafile, "a1b2c3d4e5f6") is True
    client = _FakeVerifyClient.last
    assert client is not None
    assert client.username == "dev"
    assert client.ca_certs == str(cafile)              # TLS validated with the shipped bundle
    assert client.client_id == "verify_a1b2c3d4e5f6"   # identifies the device in broker logs,
    assert client.transport == "tcp"                   # but never equals its real client id
    assert client.disconnected


def test_identity_check_rejected_credentials(tmp_path: Path,
                                             _fake_verify_client: "type[_FakeVerifyClient]") -> None:
    _fake_verify_client.behavior = "reject"
    assert ota.verify_device_connection(
        _DEVICE_SECRETS, _write(tmp_path, "ca.crt", b"PEM"), "a1b2c3d4e5f6") is False


def test_identity_check_unreachable_broker(tmp_path: Path,
                                           _fake_verify_client: "type[_FakeVerifyClient]") -> None:
    _fake_verify_client.behavior = "raise"
    assert ota.verify_device_connection(
        _DEVICE_SECRETS, _write(tmp_path, "ca.crt", b"PEM"), "a1b2c3d4e5f6") is False


def test_identity_check_connack_timeout(tmp_path: Path,
                                        _fake_verify_client: "type[_FakeVerifyClient]") -> None:
    _fake_verify_client.behavior = "silent"
    assert ota.verify_device_connection(
        _DEVICE_SECRETS, _write(tmp_path, "ca.crt", b"PEM"), "a1b2c3d4e5f6", timeout=0.3) is False


def test_identity_check_incomplete_secrets_raises(tmp_path: Path) -> None:
    incomplete = {k: v for k, v in _DEVICE_SECRETS.items() if k != "mqttServerPort"}
    with pytest.raises(ValueError):
        ota.verify_device_connection(incomplete, _write(tmp_path, "ca.crt", b"PEM"), "a1b2c3d4e5f6")


def test_run_identity_check_generates_bundle_and_passes_device_secrets(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    device, manager = _device_with_secrets(tmp_path)

    def fake_extract(names: list[str]) -> bytes:
        return b"PEM"

    monkeypatch.setattr(ota, "extract_system_ca_roots", fake_extract)
    seen: dict[str, Any] = {}

    def fake_verify(secrets: dict[str, Any], cafile: Path, mac: str, timeout: float = 15.0) -> bool:
        seen["secrets"] = secrets
        seen["cafile"] = cafile
        seen["mac"] = mac
        return True

    monkeypatch.setattr(ota, "verify_device_connection", fake_verify)
    assert ota.run_identity_check(manager, device) is True
    assert seen["cafile"] == manager.ca_bundle_path
    assert manager.ca_bundle_path.read_bytes() == b"PEM"   # bundle generated for the check
    assert seen["secrets"]["mqttUserName"] == "dev"
    assert seen["mac"] == device.mac


# --- Provisioner: data/ materialization + uploadfs invocation ---------------

class _Listing:
    """The `pio device list --json-output` half of a fake subprocess.run result."""

    returncode = 0

    def __init__(self, stdout: str) -> None:
        self.stdout = stdout


class _FakePioRun:
    """Stands in for subprocess.run: records the command and snapshots data/."""

    def __init__(self, repo_root: Path, returncode: int = 0) -> None:
        self.repo_root = repo_root
        self.returncode = returncode
        self.commands: list[list[str]] = []
        self.data_snapshot: dict[str, bytes] = {}
        # The serial-port listing the Provisioner asks for before an auto-detected flash. It is a
        # diagnostic, not one of the pio runs under test, so it is answered without being recorded.
        self.ports: list[dict[str, str]] = []

    def __call__(self, command: list[str], **kwargs: Any) -> Any:
        if "device" in command:
            return _Listing(json.dumps(self.ports))
        self.commands.append(command)
        data_dir = self.repo_root / "data"
        self.data_snapshot = {
            str(p.relative_to(data_dir)): p.read_bytes()
            for p in sorted(data_dir.rglob("*")) if p.is_file()
        }

        class _Result:
            returncode = self.returncode

        return _Result()


def _provision_setup(tmp_path: Path) -> "tuple[ota.ProjectEntry, ota.DeviceEntry, ota.ConfigManager, Path]":
    """A repo root with an ota/ dir, secrets.yaml, a cert file, and one device."""
    repo_root = tmp_path / "repo"
    ota_dir = repo_root / "ota"
    ota_dir.mkdir(parents=True)
    (ota_dir / "secrets.yaml").write_text("""
server_defaults:
  mqttServerUrl: broker.example.com
  mqttServerPort: 8883
devices:
  aabbccddeeff:
    mqttUserName: dev
    mqttPassword: secret
""", encoding="utf-8")
    (ota_dir / "ca.crt").write_bytes(_CERTIFICATE.replace(b'\n', b'\r\n'))

    device = ota.DeviceEntry(
        mac="aabbccddeeff",
        server_config={"haDiscovery": True},
        files=[
            ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt",
                          local_path=ota_dir / "ca.crt"),
            ota.FileEntry(name="Server config", device_path="/config/server.json",
                          render="server_json"),
            ota.FileEntry(name="CAN firmware", device_path="/canAlertFw.bin",
                          local_path=ota_dir / "missing.bin"),  # not /config/* -> must be skipped
        ],
    )
    project = ota.ProjectEntry(name="Thermo", pio_project="project_esp8266_thermo", devices=[device])
    manager = ota.ConfigManager(str(ota_dir / "otaUpdate.py"))
    return project, device, manager, repo_root


def test_provision_materializes_config_files_and_runs_uploadfs(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, device, manager, repo_root = _provision_setup(tmp_path)
    fake_run = _FakePioRun(repo_root)
    monkeypatch.setattr(ota.subprocess, "run", fake_run)

    provisioner = ota.Provisioner(repo_root, "pio")
    assert provisioner.provision(project, device, manager) is True

    # pio was invoked with the project's environment and the uploadfs target.
    assert fake_run.commands == [["pio", "run", "-e", "project_esp8266_thermo", "-t", "uploadfs"]]
    # At upload time data/ held exactly the /config/* files (the CAN fw entry is skipped).
    assert set(fake_run.data_snapshot) == {"config/mosq-ca.crt", "config/server.json"}
    assert fake_run.data_snapshot["config/mosq-ca.crt"] == _CERTIFICATE
    assert (repo_root / "ota" / "ca.crt").read_bytes() == _CERTIFICATE.replace(b'\n', b'\r\n')
    assert json.loads(fake_run.data_snapshot["config/server.json"])["mqttUserName"] == "dev"
    # data/ is cleared again afterwards.
    assert list((repo_root / "data").iterdir()) == []


def test_provision_clears_stale_data_dir(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, device, manager, repo_root = _provision_setup(tmp_path)
    stale = repo_root / "data" / "leftover.bin"
    stale.parent.mkdir(parents=True)
    stale.write_bytes(b"junk")
    fake_run = _FakePioRun(repo_root)
    monkeypatch.setattr(ota.subprocess, "run", fake_run)

    assert ota.Provisioner(repo_root, "pio").provision(project, device, manager) is True
    assert "leftover.bin" not in fake_run.data_snapshot


def test_provision_failed_upload_returns_false_and_cleans_up(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, device, manager, repo_root = _provision_setup(tmp_path)
    monkeypatch.setattr(ota.subprocess, "run", _FakePioRun(repo_root, returncode=1))

    assert ota.Provisioner(repo_root, "pio").provision(project, device, manager) is False
    assert list((repo_root / "data").iterdir()) == []


@pytest.mark.parametrize("returncode", [0, 1])
def test_provision_leaves_no_filesystem_image_behind(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch, returncode: int) -> None:
    project, device, manager, repo_root = _provision_setup(tmp_path)
    build_dir = repo_root / ".pio" / "build" / project.pio_project
    build_dir.mkdir(parents=True)
    (build_dir / "littlefs.bin").write_bytes(b"holds the credentials")
    (build_dir / "firmware.bin").write_bytes(b"holds none")
    monkeypatch.setattr(ota.subprocess, "run", _FakePioRun(repo_root, returncode=returncode))

    ota.Provisioner(repo_root, "pio").provision(project, device, manager)
    assert [path.name for path in build_dir.iterdir()] == ["firmware.bin"]


def test_provision_without_config_entries_raises(tmp_path: Path) -> None:
    project, _device, manager, repo_root = _provision_setup(tmp_path)
    bare = ota.DeviceEntry(mac="aabbccddeeff", files=[])
    with pytest.raises(ValueError):
        ota.Provisioner(repo_root, "pio").provision(project, bare, manager)


def test_flash_firmware_runs_serial_upload_target(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, _device, _manager, repo_root = _provision_setup(tmp_path)
    fake_run = _FakePioRun(repo_root)
    monkeypatch.setattr(ota.subprocess, "run", fake_run)

    assert ota.Provisioner(repo_root, "pio").flash_firmware(project) is True
    assert fake_run.commands == [["pio", "run", "-e", "project_esp8266_thermo", "-t", "upload"]]


def test_flash_firmware_failure_returns_false(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, _device, _manager, repo_root = _provision_setup(tmp_path)
    monkeypatch.setattr(ota.subprocess, "run", _FakePioRun(repo_root, returncode=1))
    assert ota.Provisioner(repo_root, "pio").flash_firmware(project) is False


def test_provision_missing_pio_returns_false(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, device, manager, repo_root = _provision_setup(tmp_path)

    def raise_missing(command: list[str], **kwargs: Any) -> Any:
        raise FileNotFoundError(command[0])

    monkeypatch.setattr(ota.subprocess, "run", raise_missing)
    assert ota.Provisioner(repo_root, "/nonexistent/pio").provision(project, device, manager) is False
    assert list((repo_root / "data").iterdir()) == []


# --- OTA framing: the piece-splitting that builds the wire frames -----------

class _RecordingMQTT:
    """Stands in for MQTTClient: records publish(topic, payload) instead of networking."""

    def __init__(self) -> None:
        self.published: list[tuple[str, str]] = []

    def publish(self, topic: str, payload: str) -> None:
        self.published.append((topic, payload))


def _make_updater(tmp_path: Path, firmware: bytes,
                  pio_project: str = "project_esp8266_thermo") -> "ota.OTAUpdater":
    device = ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x")
    updater = ota.OTAUpdater(device, ota.MQTTConfig(host="broker"),
                             _write(tmp_path, "firmware.bin", firmware), pio_project)
    updater.mqtt_client = _RecordingMQTT()  # type: ignore  # deliberate test double for the MQTT client
    return updater


def _drain_pieces(updater: "ota.OTAUpdater") -> list[dict[str, Any]]:
    """Drive _send_piece until every byte is sent; return the decoded piece payloads."""
    updater.remaining_bytes = updater.size
    recorder = cast(_RecordingMQTT, updater.mqtt_client)
    pieces: list[dict[str, Any]] = []
    while updater.remaining_bytes > 0:
        index = len(recorder.published)
        updater._send_piece()
        topic, payload = recorder.published[index]
        assert topic == updater.device_config.send_topic
        pieces.append(json.loads(payload))
    return pieces


def test_piece_splitting_reconstructs_firmware(tmp_path: Path) -> None:
    firmware = bytes(range(256)) * 3  # 768 bytes -> 7 full pieces of 100 + a 68-byte remainder
    updater = _make_updater(tmp_path, firmware)
    pieces = _drain_pieces(updater)

    assert [p["piece"] for p in pieces] == list(range(len(pieces)))  # contiguous 0..n
    assert len(pieces) == 8
    decoded = [base64.b64decode(p["data"]) for p in pieces]
    assert all(len(d) == updater.piece_size for d in decoded[:-1])
    assert len(decoded[-1]) == len(firmware) % updater.piece_size
    assert b"".join(decoded) == firmware
    assert updater.remaining_bytes == 0


def test_exact_multiple_of_piece_size(tmp_path: Path) -> None:
    updater = _make_updater(tmp_path, b"A" * 200)  # exactly two full pieces, no remainder
    pieces = _drain_pieces(updater)
    assert len(pieces) == 2
    assert all(len(base64.b64decode(p["data"])) == 100 for p in pieces)


def test_single_short_piece(tmp_path: Path) -> None:
    updater = _make_updater(tmp_path, b"hello")  # smaller than piece_size -> one piece
    pieces = _drain_pieces(updater)
    assert len(pieces) == 1
    assert base64.b64decode(pieces[0]["data"]) == b"hello"


# --- OTA start message -----------------------------------------------------

def test_start_message_fields(tmp_path: Path) -> None:
    firmware = b"....project_esp32_can\x00...."
    message = _make_updater(tmp_path, firmware, "project_esp32_can")._build_start_message()
    assert message["name"] == "espFirmware"
    assert message["fileSize"] == len(firmware)
    assert message["binId"] == "project_esp32_can"
    assert len(message["md5"]) == 32


def test_file_start_message_fields(tmp_path: Path) -> None:
    source = _write(tmp_path, "config.json", b'{"a": 1}')
    entry = ota.FileEntry(name="config", local_path=source, device_path="/config.json")
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x"),
        ota.MQTTConfig(host="broker"),
        entry,
    )
    message = transfer._build_start_message()
    assert message["name"] == "/config.json"
    assert message["fileSize"] == len(transfer.data)
    assert len(message["md5"]) == 32
    assert "binId" not in message  # a file transfer omits binId; that is how the device tells it from firmware


# --- OTA command message ---------------------------------------------------

def test_command_message_fields() -> None:
    sender = ota.CommandSender(
        ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x"),
        ota.MQTTConfig(host="broker"),
        ota.CommandEntry(name="reboot", cmd="reboot"),
    )
    sender.mqtt_client = _RecordingMQTT()  # type: ignore  # deliberate test double for the MQTT client
    sender._send_command()
    recorder = cast(_RecordingMQTT, sender.mqtt_client)
    topic, payload = recorder.published[0]
    assert topic == sender.device_config.send_topic
    assert json.loads(payload) == {"cmd": "reboot"}


# --- OTA protocol state machine (sender side) ------------------------------

def _updater_in_state(tmp_path: Path, state: "ota.TransferState", *, remaining: int = 0,
                      firmware: bytes = b"x" * 250) -> "ota.OTAUpdater":
    updater = _make_updater(tmp_path, firmware)
    updater.state = state
    updater.remaining_bytes = remaining
    return updater


def test_start_ack_begins_sending(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_START_ACK, remaining=250)
    updater._process_response({"type": 1})
    assert updater.state == ota.TransferState.SENDING_FW


def test_start_nack_errors(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_START_ACK, remaining=250)
    updater._process_response({"type": 0})
    assert updater.state == ota.TransferState.ERROR


def test_piece_ack_with_remaining_continues(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_PIECE_ACK, remaining=50)
    updater._process_response({"type": 1})
    assert updater.state == ota.TransferState.SENDING_FW


def test_piece_ack_when_done_waits_for_check(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_PIECE_ACK, remaining=0)
    updater._process_response({"type": 1})
    assert updater.state == ota.TransferState.WAIT_CHECK_ACK


def test_check_ack_completes(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_CHECK_ACK)
    updater._process_response({"type": 1})
    assert updater.state == ota.TransferState.DONE


def test_response_without_type_is_ignored(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_PIECE_ACK, remaining=50)
    updater._process_response({"err": 7})
    assert updater.state == ota.TransferState.WAIT_PIECE_ACK  # unchanged


def test_timeout_in_wait_state_errors(tmp_path: Path) -> None:
    # WAIT_START_ACK has no retry: nothing has been sent yet that could be repeated.
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_START_ACK, remaining=50)
    updater.timer_start = time.time() - (updater.timeout_seconds + 1)
    updater._process_state()
    assert updater.state == ota.TransferState.ERROR


# --- Lost-acknowledgment recovery -------------------------------------------

def _updater_awaiting_piece_ack(tmp_path: Path, firmware: bytes = b"x" * 250) -> "ota.OTAUpdater":
    """Sends the first piece, so the transfer sits in WAIT_PIECE_ACK with a piece to repeat."""
    updater = _make_updater(tmp_path, firmware)
    updater.remaining_bytes = updater.size
    updater._send_piece()
    return updater


def _expire(updater: "ota.OTAUpdater") -> None:
    updater.timer_start = time.time() - (updater.timeout_seconds + 1)
    updater._process_state()


def test_a_piece_ack_timeout_resends_the_same_piece(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    recorder = cast(_RecordingMQTT, updater.mqtt_client)
    first = json.loads(recorder.published[0][1])
    piece_number, remaining = updater.piece_number, updater.remaining_bytes

    _expire(updater)

    # The same piece goes out again, byte for byte: the transfer must not skip ahead, and the
    # position it would resume from must not move either.
    assert updater.state == ota.TransferState.WAIT_PIECE_ACK
    assert json.loads(recorder.published[1][1]) == first
    assert (updater.piece_number, updater.remaining_bytes) == (piece_number, remaining)


def test_piece_resends_are_bounded(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    recorder = cast(_RecordingMQTT, updater.mqtt_client)
    for _ in range(updater.max_piece_retries):
        _expire(updater)
        assert updater.state == ota.TransferState.WAIT_PIECE_ACK
    _expire(updater)
    assert updater.state == ota.TransferState.ERROR
    assert len(recorder.published) == 1 + updater.max_piece_retries


def test_a_resent_piece_the_device_already_stored_continues(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    _expire(updater)
    # Only the acknowledgment was lost: the device has the piece and rejects the repeat as
    # out of sequence. That is confirmation it arrived, not a failure.
    updater._process_response({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    assert updater.state == ota.TransferState.SENDING_FW


def test_a_wrong_piece_number_without_a_resend_still_errors(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    # Nothing was repeated, so the device is genuinely out of step with the sender.
    updater._process_response({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    assert updater.state == ota.TransferState.ERROR


def test_a_message_arriving_during_the_drain_is_not_lost(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_PIECE_ACK, remaining=50)
    seen: list[dict[str, Any]] = []

    def record(message: dict[str, Any]) -> None:
        seen.append(message)
        if len(seen) == 1:                       # arrives from the MQTT thread mid-drain
            updater._pending_messages.append({"type": 1, "late": True})

    updater._process_response = record          # type: ignore[method-assign]
    updater._pending_messages.append({"type": 1})
    updater._process_state()
    assert len(seen) == 2


def test_a_late_acknowledgment_and_the_repeats_answer_do_not_abort(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    _expire(updater)                                       # the repeat goes out
    # The original acknowledgment was only slow. It arrives first and moves the transfer on, and
    # the device's answer to the repeat follows it - the transfer the retry just rescued must not
    # be aborted by its own echo.
    updater._process_response({"type": 1})
    assert updater.state == ota.TransferState.SENDING_FW
    updater._process_response({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    assert updater.state == ota.TransferState.SENDING_FW


def test_the_repeats_answer_does_not_acknowledge_the_piece_that_followed(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    recorder = cast(_RecordingMQTT, updater.mqtt_client)
    _expire(updater)                                       # the repeat of piece 0 goes out

    # The original acknowledgment was only slow. It arrives in a pass of its own, which puts the
    # next piece on the wire.
    updater._pending_messages.append({"type": 1})
    updater._process_state()
    in_flight = json.loads(recorder.published[-1][1])["piece"]

    # A round trip later the repeat's own answer turns up, in a pass of its own. It names the
    # piece that was repeated, not the one now in flight, so it acknowledges nothing.
    updater._pending_messages.append({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    updater._process_state()

    assert updater.state == ota.TransferState.WAIT_PIECE_ACK
    assert json.loads(recorder.published[-1][1])["piece"] == in_flight


def test_both_answers_drained_in_one_pass_do_not_abort(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    _expire(updater)
    # Same pair, delivered together: _process_state drains both before acting on either.
    updater._pending_messages.append({"type": 1})
    updater._pending_messages.append({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    updater._process_state()
    assert updater.state != ota.TransferState.ERROR


def test_only_one_answer_per_repeat_is_absorbed(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path)
    _expire(updater)
    updater._process_response({"type": 1})                 # late acknowledgment
    updater._process_response({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})   # the repeat's answer
    # A second one has no repeat behind it any more, so the device really is out of step.
    updater._process_response({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    assert updater.state == ota.TransferState.ERROR


def test_a_repeat_stops_absorbing_once_the_transfer_has_moved_on(tmp_path: Path) -> None:
    updater = _updater_awaiting_piece_ack(tmp_path, firmware=b"x" * 500)
    _expire(updater)                                       # the repeat of piece 0 goes out
    # The device never had the original: it stores the repeat and acknowledges that one, so
    # nothing further is coming about piece 0.
    updater._process_response({"type": 1})

    # Two pieces later the device really is out of step. Saying so has to fail the transfer
    # instead of being read as the long-gone repeat's answer.
    for _ in range(2):
        updater._process_state()                           # puts the next piece on the wire
        updater._process_response({"type": 1})
    updater._process_state()
    updater._process_response({"type": 0, "err": ota.WRONG_FILE_PIECE_NUMBER})
    assert updater.state == ota.TransferState.ERROR


class _SelfRefillingQueue(Deque[Dict[str, Any]]):
    """A pending-message queue that appends one more entry while it is being drained,
    standing in for the MQTT client delivering a message mid-pass."""

    def __init__(self, refill: Dict[str, Any]) -> None:
        super().__init__()
        self._refill: Optional[Dict[str, Any]] = refill
        self.taken: list[Dict[str, Any]] = []

    def popleft(self) -> Dict[str, Any]:
        message = super().popleft()
        self.taken.append(message)
        if self._refill is not None:
            self.append(self._refill)
            self._refill = None
        return message


def test_command_sender_keeps_a_message_queued_during_the_drain(tmp_path: Path) -> None:
    del tmp_path
    sender = ota.CommandSender(
        ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x"),
        ota.MQTTConfig(host="broker"),
        ota.CommandEntry(name="reboot", cmd="reboot"),
    )
    sender.state = ota.TransferState.WAIT_START_ACK
    queue = _SelfRefillingQueue({"type": 1, "late": True})
    sender._pending_messages = queue
    queue.append({"type": 1})
    sender._process_state()
    # Iterating and then clear()ing would have thrown the late arrival away unseen.
    assert len(queue.taken) == 2
    assert len(queue) == 0


def test_no_timeout_within_window(tmp_path: Path) -> None:
    updater = _updater_in_state(tmp_path, ota.TransferState.WAIT_PIECE_ACK, remaining=50)
    updater.timer_start = time.time()
    updater._process_state()
    assert updater.state == ota.TransferState.WAIT_PIECE_ACK


def _run_simulated_transfer(transfer: "ota._BaseTransfer", *, ack: bool = True, max_ticks: int = 10000) -> None:
    """Drive a sender (OTAUpdater or FileTransfer) to completion with a
    simulated device that ACKs/NACKs every wait."""
    waits = {
        ota.TransferState.WAIT_START_ACK,
        ota.TransferState.WAIT_PIECE_ACK,
        ota.TransferState.WAIT_CHECK_ACK,
    }
    transfer._send_start_message()
    ticks = 0
    while transfer.state not in (ota.TransferState.DONE, ota.TransferState.ERROR):
        ticks += 1
        assert ticks < max_ticks, "state machine did not terminate"
        if transfer.state in waits:
            transfer._pending_messages.append({"type": 1 if ack else 0})
        transfer._process_state()


def test_full_transfer_reaches_done(tmp_path: Path) -> None:
    firmware = b"project_esp8266_thermo\x00" + bytes(range(256)) * 3  # the env name the image carries + a multi-piece body
    updater = _make_updater(tmp_path, firmware)
    _run_simulated_transfer(updater)

    assert updater.state == ota.TransferState.DONE
    # published[0] is the start message; the rest are the data pieces
    recorder = cast(_RecordingMQTT, updater.mqtt_client)
    pieces = [json.loads(payload)["data"] for _, payload in recorder.published[1:]]
    assert b"".join(base64.b64decode(d) for d in pieces) == firmware


def test_device_nack_aborts_transfer(tmp_path: Path) -> None:
    updater = _make_updater(tmp_path, b"project_esp8266_thermo\x00" + b"A" * 250)
    _run_simulated_transfer(updater, ack=False)
    assert updater.state == ota.TransferState.ERROR


# --- FileTransfer end-to-end: every content source over the simulated wire ---
# These guard the switch from concrete per-device files to rendered / inline
# content: whatever the provider yields must arrive byte-identically.

def _transferred_payload(entry: "ota.FileEntry", device: "ota.DeviceEntry",
                         manager: "ota.ConfigManager") -> bytes:
    """Run a full simulated FileTransfer for `entry`; return the reassembled bytes
    after verifying the start message (device path, size, md5) against them."""
    provider = ota.build_file_provider(entry, device, manager)
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address=device.mac, project_name="x"),
        ota.MQTTConfig(host="broker"),
        entry,
        provider,
    )
    transfer.mqtt_client = _RecordingMQTT()  # type: ignore  # deliberate test double for the MQTT client
    _run_simulated_transfer(transfer)
    assert transfer.state == ota.TransferState.DONE

    recorder = cast(_RecordingMQTT, transfer.mqtt_client)
    start = json.loads(recorder.published[0][1])
    payload = b"".join(base64.b64decode(json.loads(p)["data"]) for _, p in recorder.published[1:])
    assert start["name"] == entry.device_path
    assert start["fileSize"] == len(payload)
    assert start["md5"] == hashlib.md5(payload).hexdigest()
    return payload


def test_e2e_local_file_arrives_byte_identical(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    blob = bytes(range(256)) * 11
    entry = ota.FileEntry(name="Binary file", device_path="/sample.bin",
                          local_path=_write(tmp_path, "sample.bin", blob))
    assert _transferred_payload(entry, device, manager) == blob


def test_e2e_certificate_normalization_preserves_multi_piece_transfer(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    expected = ota.ssl.DER_cert_to_PEM_cert(bytes(range(256)) * 11).encode('ascii')
    raw = expected.replace(b'\n', b'\r\n') + expected
    entry = ota.FileEntry(name="CA cert", device_path="/config/mosq-ca.crt",
                          local_path=_write(tmp_path, "ca.crt", raw))
    assert _transferred_payload(entry, device, manager) == expected


def test_e2e_rendered_server_json_arrives_valid(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="Server config", device_path="/config/server.json",
                          render="server_json")
    parsed = json.loads(_transferred_payload(entry, device, manager))
    assert parsed == {
        "mqttUserName": "dev",
        "mqttPassword": "secret",
        "mqttServerUrl": "broker.example.com",
        "mqttServerPort": 8883,
        "haDiscovery": True,
    }


def test_e2e_inline_content_arrives_compact(tmp_path: Path) -> None:
    device, manager = _device_with_secrets(tmp_path)
    entry = ota.FileEntry(name="Tube config", device_path="/config/tube.json",
                          content={"tube": 1})
    assert _transferred_payload(entry, device, manager) == b'{"tube":1}'


# --- The real devices.yaml: every file entry must still be sendable ----------

def test_real_devices_yaml_entries_resolve(tmp_path: Path) -> None:
    """Load the repo's tracked devices.yaml and check every device: the
    server.json renders from (synthetic) secrets, inline content serializes,
    and local_path entries resolve under ota/. Git-ignored / build-output
    files may be absent on a fresh clone, so only their paths are checked."""
    ota_dir = Path(ota.__file__).resolve().parent
    projects = ota.DeviceManager(str(ota_dir / "otaUpdate.py")).load()
    devices = [(p, d) for p in projects for d in p.devices]
    assert devices, "devices.yaml lists no devices"

    macs = {d.mac for _, d in devices}
    manager = _write_secrets(tmp_path, (
        "server_defaults:\n"
        "  mqttServerUrl: broker.example.com\n"
        "  mqttServerPort: 8883\n"
        "devices:\n"
        + "".join(f"  {mac}:\n    mqttUserName: u\n    mqttPassword: p\n" for mac in sorted(macs))
    ))

    for _project, device in devices:
        assert any(f.render == "server_json" for f in device.files), \
            f"{device.mac} has no rendered server.json entry"
        for entry in device.files:
            if entry.local_path is not None:
                assert not entry.local_path.is_absolute() or str(entry.local_path).startswith(str(ota_dir.parent)), \
                    f"{device.mac} {entry.name}: path escapes the repo"
                if not entry.local_path.exists():
                    continue  # git-ignored cert / firmware build output — absent on a fresh clone
            payload = _transferred_payload(entry, device, manager)
            assert payload
            if entry.device_path.endswith(".json"):
                json.loads(payload)  # every JSON config must arrive parseable


def test_real_devices_yaml_rollout_covers_every_device() -> None:
    """The rollout order is the only thing that decides what --rollout touches, so a device added
    to devices.yaml but left out of it would simply never be updated - silently, and only noticed
    the next time someone read the fleet status."""
    ota_dir = Path(ota.__file__).resolve().parent
    manager = ota.DeviceManager(str(ota_dir / "otaUpdate.py"))
    projects = manager.load()
    steps = manager.parse_rollout(projects)

    listed = {d.mac for p in projects for d in p.devices}
    ordered = {s.device.mac for s in steps}
    assert ordered == listed, f"not in the rollout order: {sorted(listed - ordered)}"
    # Whatever a step sends ahead of the firmware has to be a file entry its own device accepts;
    # parse_rollout() enforces that, so reaching here at all is the check.
    assert any(s.before_firmware for s in steps), "no step carries a pre-firmware transfer"


# --- Non-interactive target selection ---------------------------------------

def _cli_projects() -> "list[ota.ProjectEntry]":
    """Two projects whose devices differ in the files and commands they accept."""
    thermo = ota.DeviceEntry(
        mac="a1b2c3d4e5f6", friendly_name="Sample sensor",
        files=[
            ota.FileEntry(name="CA certificate upload", device_path="/config/mosq-ca.crt",
                          local_path=Path("ca.crt")),
            ota.FileEntry(name="Server configuration upload", device_path="/config/server.json",
                          render="server_json"),
        ])
    gateway = ota.DeviceEntry(
        mac="a1b2c3d4e5f7", friendly_name="Sample gateway",
        files=[ota.FileEntry(name="CAN alert firmware upload", device_path="/canAlertFw.bin",
                             local_path=Path("firmware.bin"))])
    reboot = ota.CommandEntry(name="Reboot", cmd="reboot", description="Restarts the device")
    return [
        ota.ProjectEntry(name="Thermometer", pio_project="project_esp8266_thermo",
                         commands=[reboot], devices=[thermo]),
        ota.ProjectEntry(name="CAN gateway", pio_project="project_esp32_can",
                         commands=[reboot], devices=[gateway]),
    ]


def test_resolve_firmware_action() -> None:
    result = ota.resolve_target(_cli_projects(), "a1b2c3d4e5f7", firmware=True)
    assert result.project.pio_project == "project_esp32_can"
    assert result.device.mac == "a1b2c3d4e5f7"
    assert result.file is None and result.command is None
    assert result.provision is False and result.serial_flash is False


def test_resolve_usb_actions() -> None:
    projects = _cli_projects()
    assert ota.resolve_target(projects, "a1b2c3d4e5f6", provision=True).provision is True
    assert ota.resolve_target(projects, "a1b2c3d4e5f6", serial_flash=True).serial_flash is True


def test_resolve_file_action_picks_the_named_entry() -> None:
    result = ota.resolve_target(_cli_projects(), "a1b2c3d4e5f6", file_name="Server configuration upload")
    assert result.file is not None
    assert result.file.render == "server_json"
    assert result.file.device_path == "/config/server.json"


def test_resolve_command_action_matches_the_wire_string() -> None:
    result = ota.resolve_target(_cli_projects(), "a1b2c3d4e5f7", command_name="reboot")
    assert result.command is not None
    assert result.command.cmd == "reboot"


def test_resolve_unknown_device_lists_the_known_ones() -> None:
    with pytest.raises(ValueError, match="unknown device 'deadbeef'"):
        ota.resolve_target(_cli_projects(), "deadbeef", firmware=True)


def test_resolve_needs_exactly_one_action() -> None:
    projects = _cli_projects()
    # Nothing named: the menu would have shown a list here, so guessing is not an option.
    with pytest.raises(ValueError, match="exactly one action"):
        ota.resolve_target(projects, "a1b2c3d4e5f6")
    with pytest.raises(ValueError, match="exactly one action"):
        ota.resolve_target(projects, "a1b2c3d4e5f6", firmware=True, provision=True)


def test_resolve_rejects_a_file_the_device_does_not_accept() -> None:
    # The gateway's firmware file is not the thermometer's, and a near miss must not be rounded up.
    with pytest.raises(ValueError, match="no file entry named"):
        ota.resolve_target(_cli_projects(), "a1b2c3d4e5f6", file_name="CAN alert firmware upload")


def test_resolve_rejects_an_unknown_command() -> None:
    with pytest.raises(ValueError, match="no command 'restart'"):
        ota.resolve_target(_cli_projects(), "a1b2c3d4e5f6", command_name="restart")


def test_resolve_rejects_a_mac_listed_twice() -> None:
    projects = _cli_projects()
    projects[1].devices[0].mac = projects[0].devices[0].mac
    with pytest.raises(ValueError, match="more than one project"):
        ota.resolve_target(projects, "a1b2c3d4e5f6", firmware=True)


def test_target_list_names_every_action_of_every_device() -> None:
    listing = ota.format_target_list(_cli_projects())
    assert "  --device a1b2c3d4e5f6  # Sample sensor" in listing
    assert '      --file "Server configuration upload"' in listing
    assert "      --command reboot" in listing
    # The gateway's file belongs to the gateway only.
    gateway_block = listing.split("--device a1b2c3d4e5f7", 1)[1]
    assert '--file "CAN alert firmware upload"' in gateway_block
    assert '--file "Server configuration upload"' not in gateway_block


def test_arg_parser_defaults_to_the_menu() -> None:
    args = ota.build_arg_parser().parse_args([])
    assert args.device is None and args.list is False
    assert not (args.firmware or args.provision or args.serial_flash)
    assert args.file is None and args.command is None


def test_arg_parser_refuses_two_actions() -> None:
    with pytest.raises(SystemExit):
        ota.build_arg_parser().parse_args(["--device", "a1b2c3d4e5f6", "--firmware", "--command", "reboot"])


# --- Provisioner: which serial port the USB actions talk to -----------------

class _FakePioWithDevices(_FakePioRun):
    """_FakePioRun answering the port listing with a chosen set of attached boards."""

    def __init__(self, repo_root: Path, ports: "list[dict[str, str]]") -> None:
        super().__init__(repo_root)
        self.ports = ports


def test_an_explicit_upload_port_reaches_pio(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, device, manager, repo_root = _provision_setup(tmp_path)
    fake_run = _FakePioRun(repo_root)
    monkeypatch.setattr(ota.subprocess, "run", fake_run)

    provisioner = ota.Provisioner(repo_root, "pio", "/dev/ttyUSB0")
    assert provisioner.provision(project, device, manager) is True
    assert provisioner.flash_firmware(project) is True
    assert fake_run.commands == [
        ["pio", "run", "-e", "project_esp8266_thermo", "-t", "uploadfs", "--upload-port", "/dev/ttyUSB0"],
        ["pio", "run", "-e", "project_esp8266_thermo", "-t", "upload", "--upload-port", "/dev/ttyUSB0"],
    ]


def test_without_a_port_nothing_is_appended_and_the_list_is_consulted(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, _device, _manager, repo_root = _provision_setup(tmp_path)
    fake_run = _FakePioWithDevices(repo_root, [{"port": "/dev/ttyUSB0", "description": "USB Serial",
                                                "hwid": "USB VID:PID=1A86:7523"}])
    monkeypatch.setattr(ota.subprocess, "run", fake_run)

    assert ota.Provisioner(repo_root, "pio").flash_firmware(project) is True
    assert fake_run.commands[-1] == ["pio", "run", "-e", "project_esp8266_thermo", "-t", "upload"]


def test_several_attached_boards_are_called_out(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    project, _device, _manager, repo_root = _provision_setup(tmp_path)
    # Two boards and no --upload-port: PlatformIO picks one, and d1_mini carries no USB hwids to
    # pick by, so the flash can land on the wrong board without saying anything.
    monkeypatch.setattr(ota.subprocess, "run", _FakePioWithDevices(repo_root, [
        {"port": "/dev/ttyUSB1", "description": "CP2102 USB to UART", "hwid": "USB VID:PID=10C4:EA60"},
        {"port": "/dev/ttyUSB0", "description": "USB Serial", "hwid": "USB VID:PID=1A86:7523"},
        {"port": "/dev/ttyS0", "description": "n/a", "hwid": "n/a"},   # not a board; must not count
    ]))
    assert ota.Provisioner(repo_root, "pio").flash_firmware(project) is True
    out = capsys.readouterr().out
    assert "Several serial ports" in out
    assert "/dev/ttyUSB1" in out and "/dev/ttyUSB0" in out
    assert "/dev/ttyS0" not in out


def test_one_attached_board_says_nothing(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]) -> None:
    project, _device, _manager, repo_root = _provision_setup(tmp_path)
    monkeypatch.setattr(ota.subprocess, "run", _FakePioWithDevices(repo_root, [
        {"port": "/dev/ttyUSB0", "description": "USB Serial", "hwid": "USB VID:PID=1A86:7523"},
    ]))
    assert ota.Provisioner(repo_root, "pio").flash_firmware(project) is True
    assert "Several serial ports" not in capsys.readouterr().out


def test_an_unlistable_port_set_does_not_stop_the_flash(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    project, _device, _manager, repo_root = _provision_setup(tmp_path)

    def _explode(command: list[str], **kwargs: Any) -> Any:
        if "device" in command:
            raise OSError("no pio here")
        return _FakePioRun(repo_root)(command, **kwargs)

    monkeypatch.setattr(ota.subprocess, "run", _explode)
    # The listing is a diagnostic; losing it must not cost the flash.
    assert ota.Provisioner(repo_root, "pio").flash_firmware(project) is True


def test_upload_port_is_refused_for_the_mqtt_actions() -> None:
    parser = ota.build_arg_parser()
    args = parser.parse_args(["--device", "a1b2c3d4e5f6", "--provision", "--upload-port", "/dev/ttyUSB0"])
    assert args.upload_port == "/dev/ttyUSB0"
    # The menu path may name a port too, since it can reach the USB actions.
    assert parser.parse_args(["--upload-port", "/dev/ttyUSB0"]).device is None


# --- Reboot verification: OTAUpdater's pre/post-transfer device-state checks ---
# The device's own availability/info topics, watched on the same MQTT session as the transfer
# itself. FileTransfer/CommandSender never see any of this - the base class hooks default to
# a no-op, confirmed at the end of this section.

def _fake_message(topic: str, payload: "Dict[str, Any] | str | bytes") -> Any:
    """Stands in for paho's MQTTMessage: only .topic and .payload matter to _on_message."""
    class _Msg:
        pass
    msg = _Msg()
    msg.topic = topic  # type: ignore[attr-defined]
    body = json.dumps(payload) if isinstance(payload, dict) else payload
    msg.payload = body if isinstance(body, bytes) else body.encode()  # type: ignore[attr-defined]
    return msg


class _ScriptedMQTT:
    """Stands in for MQTTClient: subscribe()/publish() just record, and each loop() call
    delivers the next scripted message (if any remain) straight to on_message - simulating
    what real networking would eventually do, without any actual waiting or sockets."""

    def __init__(self, on_message: Callable[[Any, Any, Any], None], messages: Optional[list[Any]] = None) -> None:
        self.published: list[tuple[str, str]] = []
        self.subscribed: list[str] = []
        self._on_message = on_message
        self._messages = list(messages) if messages else []

    def subscribe(self, topic: str) -> None:
        self.subscribed.append(topic)

    def publish(self, topic: str, payload: str) -> None:
        self.published.append((topic, payload))

    def loop(self, timeout: float = 0.1) -> None:
        del timeout
        if self._messages:
            self._on_message(None, None, self._messages.pop(0))


def _make_ota_updater(tmp_path: Path, *, reboot_timeout: float = 5.0) -> "ota.OTAUpdater":
    device = ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="project_esp8266_thermo")
    updater = ota.OTAUpdater(device, ota.MQTTConfig(host="broker"),
                             _write(tmp_path, "firmware.bin", b"project_esp8266_thermo\x00fw"),
                             "project_esp8266_thermo", reboot_timeout)
    updater._on_connected()  # simulates a successful connect: subscribes, marks _connected
    return updater


def test_on_connected_subscribes_availability_and_info(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    updater.mqtt_client = _ScriptedMQTT(updater._on_message)  # type: ignore  # deliberate test double for the MQTT client
    updater._connected = False
    updater._on_connected()
    recorder = cast(_ScriptedMQTT, updater.mqtt_client)
    assert updater.device_config.availability_topic in recorder.subscribed
    assert updater.device_config.info_topic in recorder.subscribed
    assert updater._connected is True


def test_on_message_routes_availability_without_queuing_as_an_ack(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    updater._on_message(None, None, _fake_message(updater.device_config.availability_topic, {"state": "online"}))
    assert updater._latest_availability == "online"
    assert len(updater._pending_messages) == 0


def test_on_message_routes_info_without_queuing_as_an_ack(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    updater._on_message(None, None, _fake_message(updater.device_config.info_topic, {"git": "deadbeef", "dirty": 0}))
    assert updater._latest_info == {"git": "deadbeef", "dirty": 0}
    assert updater._info_is_fresh is True
    assert len(updater._pending_messages) == 0


def test_on_message_still_queues_common_topic_acks(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    updater._on_message(None, None, _fake_message(updater.device_config.receive_topic, {"type": 1}))
    assert list(updater._pending_messages) == [{"type": 1}]


def test_offline_availability_sets_the_seen_flag(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    updater._on_message(None, None, _fake_message(updater.device_config.availability_topic, {"state": "offline"}))
    assert updater._saw_offline_since_start is True


# JSON that is no object, text that is not UTF-8, and nesting deeper than the parser follows.
_ODD_PAYLOADS = [b"[1]", b"5", b"null", b'"online"', b"\xff\xfe", b"[" * 200000]


@pytest.mark.parametrize("payload", _ODD_PAYLOADS, ids=lambda p: repr(p[:8]))
def test_a_device_cannot_end_the_run_with_an_odd_payload(tmp_path: Path, payload: bytes) -> None:
    config = ota.MQTTConfig(host="broker")
    updater = _make_ota_updater(tmp_path)
    for topic in (updater.device_config.availability_topic, updater.device_config.info_topic):
        updater._on_message(None, None, _fake_message(topic, payload))
    assert (updater._latest_availability, updater._latest_info) == (None, None)
    updater._on_message(None, None, _fake_message(updater.device_config.receive_topic, payload))
    assert updater.state == ota.TransferState.ERROR

    status = ota.FleetStatus(config)
    for topic in ("iot/dtos/AABBCCDDEEFF/availability", "iot/dtos/AABBCCDDEEFF/info"):
        status._on_message(None, None, _fake_message(topic, payload))
    assert "unknown" in ota.format_fleet_status(status.entries, [])

    presence = ota.CanNodePresence(config, "AABBCCDDEEFF", ["alert1"], timeout_per_node=1.0)
    presence._on_message(None, None, _fake_message("iot/dtos/AABBCCDDEEFF/alert1/availability", payload))
    assert presence.online == set()


def test_fleet_status_prints_a_state_that_is_no_text() -> None:
    status = ota.FleetStatus(ota.MQTTConfig(host="broker"))
    status._on_message(None, None, _fake_message("iot/dtos/AABBCCDDEEFF/availability", {"state": 5}))
    assert "  5 " in ota.format_fleet_status(status.entries, [])


def test_on_message_survives_malformed_availability_json(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    updater._on_message(None, None, _fake_message(updater.device_config.availability_topic, "not json"))
    assert updater._latest_availability is None
    assert updater._saw_offline_since_start is False


# --- Preflight: refuses to start against a device that is not online ---------

def test_preflight_starts_the_transfer_when_online(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    messages = [
        _fake_message(updater.device_config.availability_topic, {"state": "online"}),
        _fake_message(updater.device_config.info_topic, {"git": "51142aae", "dirty": 0}),
    ]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert updater._await_preflight() is True
    assert updater.state == ota.TransferState.WAIT_START_ACK  # _send_start_message() ran
    recorder = cast(_ScriptedMQTT, updater.mqtt_client)
    assert recorder.published  # the start message went out


def test_preflight_refuses_when_no_info_baseline_arrives(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    # Online, but the retained info that would give the postflight check something to tell the
    # post-reboot report apart from never turns up - refused rather than started blind.
    monkeypatch.setattr(ota, "PREFLIGHT_ONLINE_TIMEOUT_SECONDS", 0.01)
    updater = _make_ota_updater(tmp_path)
    messages = [_fake_message(updater.device_config.availability_topic, {"state": "online"})]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert updater._await_preflight() is False
    assert updater.state == ota.TransferState.IDLE


def test_a_stale_retained_info_arriving_mid_transfer_is_not_mistaken_for_fresh(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """Regression test: a stale retained `info` value that arrives only after preflight's reset -
    mid-transfer, not during discovery - must not be mistaken for the device's post-reboot report."""
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x68A468BD)
    updater = _make_ota_updater(tmp_path)
    # The stale info is scripted to arrive only *after* preflight's own wait for it - simulating
    # the broker answering the two subscriptions out of order - followed by the reboot's real
    # offline/online pair carrying the correct, new build.
    stale_info = _fake_message(updater.device_config.info_topic, {"git": "51142aae", "dirty": 0})
    fresh_info = _fake_message(updater.device_config.info_topic, {"git": "68a468bd", "dirty": 0})
    scripted = _ScriptedMQTT(updater._on_message, [
        _fake_message(updater.device_config.availability_topic, {"state": "online"}),
        stale_info,
    ])
    updater.mqtt_client = scripted  # type: ignore  # deliberate test double for the MQTT client
    assert updater._await_preflight() is True
    # Preflight drained the stale value; nothing must still read as fresh afterwards.
    assert updater._info_is_fresh is False

    scripted._messages = [  # feeding the reboot sequence into the same test double
        _fake_message(updater.device_config.availability_topic, {"state": "offline"}),
        fresh_info,
    ]
    assert updater._verify_after_transfer() is True


def test_preflight_refuses_when_device_is_offline(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path)
    messages = [_fake_message(updater.device_config.availability_topic, {"state": "offline"})]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert updater._await_preflight() is False
    assert updater.state == ota.TransferState.IDLE  # never sent the start message


def test_preflight_times_out_when_availability_never_arrives(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "PREFLIGHT_ONLINE_TIMEOUT_SECONDS", 0.01)
    updater = _make_ota_updater(tmp_path)
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, [])  # type: ignore  # deliberate test double for the MQTT client
    assert updater._await_preflight() is False
    assert updater.state == ota.TransferState.IDLE


# --- Postflight: confirms the device rebooted into what was just sent -------

def test_verify_after_transfer_succeeds_on_matching_build(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    updater = _make_ota_updater(tmp_path)
    messages = [
        _fake_message(updater.device_config.availability_topic, {"state": "offline"}),
        _fake_message(updater.device_config.info_topic, {"fw": 42, "git": "1234abcd", "dirty": 0}),
    ]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert updater._verify_after_transfer() is True


def test_verify_after_transfer_fails_when_never_offline(tmp_path: Path) -> None:
    updater = _make_ota_updater(tmp_path, reboot_timeout=0.02)
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, [])  # type: ignore  # deliberate test double for the MQTT client
    assert updater._verify_after_transfer() is False


def test_verify_after_transfer_fails_when_offline_but_never_returns(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    # A device seen going offline earns the diagnosis window that follows the budget, so that is
    # shortened here too; what it reports in that window has tests of its own further down.
    monkeypatch.setattr(ota, "REBOOT_DIAGNOSIS_WINDOW_SECONDS", 0.02)
    updater = _make_ota_updater(tmp_path, reboot_timeout=0.02)
    messages = [_fake_message(updater.device_config.availability_topic, {"state": "offline"})]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert updater._verify_after_transfer() is False


def test_verify_after_transfer_fails_on_hash_mismatch(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    updater = _make_ota_updater(tmp_path)
    messages = [
        _fake_message(updater.device_config.availability_topic, {"state": "offline"}),
        _fake_message(updater.device_config.info_topic, {"fw": 1, "git": "deadbeef", "dirty": 0}),
    ]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert updater._verify_after_transfer() is False


def test_verify_after_transfer_warns_but_succeeds_when_dirty(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch, caplog: pytest.LogCaptureFixture) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    updater = _make_ota_updater(tmp_path)
    messages = [
        _fake_message(updater.device_config.availability_topic, {"state": "offline"}),
        _fake_message(updater.device_config.info_topic, {"fw": 1, "git": "1234abcd", "dirty": 1}),
    ]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    with caplog.at_level(logging.WARNING):
        assert updater._verify_after_transfer() is True
    assert any("dirty" in r.message.lower() for r in caplog.records)


# --- Scoping: FileTransfer/CommandSender get no reboot verification at all ---

def test_base_transfer_hooks_are_no_ops(tmp_path: Path) -> None:
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x"),
        ota.MQTTConfig(host="broker"),
        ota.FileEntry(name="x", device_path="/x", local_path=_write(tmp_path, "x", b"hi")),
    )
    assert transfer._await_preflight() is True
    assert transfer._verify_after_transfer() is True


def test_ota_timeout_flag_parses_and_defaults_to_none() -> None:
    parser = ota.build_arg_parser()
    args = parser.parse_args(["--device", "a1b2c3d4e5f6", "--firmware", "--ota-timeout", "120"])
    assert args.ota_timeout == 120.0
    assert ota.build_arg_parser().parse_args([]).ota_timeout is None


# --- CAN sub-device reboot verification (FileTransfer, pio_env-carrying entries only) --------
# The CAN alert firmware upload goes through FileTransfer, not OTAUpdater - the gateway accepting
# the file says nothing about the CAN nodes it then reflashes on their own, over the bus. Node
# count and role both come from what is actually on the wire (no devices.yaml list to maintain).

GATEWAY_MAC = "a1b2c3d4e5f7"


def test_match_can_node_topic() -> None:
    assert ota._match_can_node_topic(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", GATEWAY_MAC) == ("alert1", "availability")
    assert ota._match_can_node_topic(f"iot/dtos/{GATEWAY_MAC}/alert2/info", GATEWAY_MAC) == ("alert2", "info")
    assert ota._match_can_node_topic(f"iot/dtos/{GATEWAY_MAC}/availability", GATEWAY_MAC) is None  # no node segment
    assert ota._match_can_node_topic("iot/dtos/othermac/alert1/availability", GATEWAY_MAC) is None  # wrong gateway
    assert ota._match_can_node_topic(f"iot/dtos/{GATEWAY_MAC}/alert1/common", GATEWAY_MAC) is None  # not avail/info


def _make_can_file_transfer(tmp_path: Path, *, pio_env: Optional[str] = "nanoatmega328_alert") -> "ota.FileTransfer":
    entry = ota.FileEntry(name="CAN alert firmware upload", device_path="/canAlertFw.bin",
                          local_path=_write(tmp_path, "canAlertFw.bin", b"fake-can-image"), pio_env=pio_env)
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address=GATEWAY_MAC, project_name="x"),
        ota.MQTTConfig(host="broker"),
        entry,
    )
    transfer._on_connected()  # simulates a successful connect: subscribes if pio_env is set
    return transfer


def _seed_can_node_online(transfer: "ota.FileTransfer", node: str) -> None:
    """Sets a node's discovery baseline directly, bypassing message delivery: the real gap
    between "upload finished" and "node actually reboots" is tens of seconds,
    which the scripted MQTT double has no notion of - stating the baseline outright, rather than
    scripting a message for the discovery phase to happen to catch, is what a real discovery
    window reliably would too, just without racing wall-clock timing to prove it in a test."""
    transfer._can_node_state[node] = {"availability": "online", "info": None, "info_fresh": False, "saw_offline": False}


def test_ordinary_file_transfer_skips_can_verification_entirely(tmp_path: Path) -> None:
    entry = ota.FileEntry(name="Server config", device_path="/config/server.json",
                          local_path=_write(tmp_path, "x.json", b"{}"))
    transfer = ota.FileTransfer(
        ota.DeviceConfig(mac_address=GATEWAY_MAC, project_name="x"), ota.MQTTConfig(host="broker"), entry)
    scripted = _ScriptedMQTT(transfer._on_message)
    transfer.mqtt_client = scripted  # type: ignore  # deliberate test double for the MQTT client
    transfer._on_connected()
    assert scripted.subscribed == []  # no CAN-node wildcard subscriptions for a plain file
    assert transfer._verify_after_transfer() is True


def test_can_upload_subscribes_the_wildcard_topics_on_connect(tmp_path: Path) -> None:
    transfer = _make_can_file_transfer(tmp_path)
    scripted = _ScriptedMQTT(transfer._on_message)
    transfer.mqtt_client = scripted  # type: ignore  # deliberate test double for the MQTT client
    transfer._on_connected()
    assert f'iot/dtos/{GATEWAY_MAC}/+/availability' in scripted.subscribed
    assert f'iot/dtos/{GATEWAY_MAC}/+/info' in scripted.subscribed


def test_warns_and_succeeds_when_pio_env_has_no_role_suffix(tmp_path: Path) -> None:
    transfer = _make_can_file_transfer(tmp_path, pio_env="noUnderscoreAtAll")
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is True


def test_warns_and_succeeds_when_no_live_node_matches_the_role(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.2)
    transfer = _make_can_file_transfer(tmp_path)
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, [])  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is True


def test_a_node_of_a_different_role_is_not_watched(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    # Future-proofing: a second node TYPE (e.g. a CAN-bridged irrigation node) coexisting on the
    # same bus must not be dragged into an alert-firmware upload's verification.
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.2)
    transfer = _make_can_file_transfer(tmp_path)
    messages = [_fake_message(f"iot/dtos/{GATEWAY_MAC}/irrigation1/availability", {"state": "online"})]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is True  # nothing of role "alert" was there to verify


def test_an_already_offline_node_is_not_watched(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.2)
    transfer = _make_can_file_transfer(tmp_path)
    messages = [_fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"})]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is True  # skipped, same as the gateway's own OTA cascade would


def test_a_single_matching_node_succeeds(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.0)  # 0: discovery never runs its loop body at all
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    transfer = _make_can_file_transfer(tmp_path)
    _seed_can_node_online(transfer, "alert1")
    messages = [
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"}),  # the reboot itself
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/info", {"fw": 1399, "git": "1234abcd", "dirty": 0}),
    ]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is True


def test_multiple_matching_nodes_all_succeed(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.0)  # 0: discovery never runs its loop body at all
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    transfer = _make_can_file_transfer(tmp_path)
    _seed_can_node_online(transfer, "alert1")
    _seed_can_node_online(transfer, "alert2")
    messages = [
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"}),
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert2/availability", {"state": "offline"}),
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/info", {"fw": 1399, "git": "1234abcd", "dirty": 0}),
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert2/info", {"fw": 1399, "git": "1234abcd", "dirty": 0}),
    ]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is True


def test_one_of_two_nodes_never_returning_fails_the_whole_check(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.0)  # 0: discovery never runs its loop body at all
    monkeypatch.setattr(ota, "CAN_NODE_REBOOT_TIMEOUT_PER_NODE_SECONDS", 0.05)
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    transfer = _make_can_file_transfer(tmp_path)
    _seed_can_node_online(transfer, "alert1")
    _seed_can_node_online(transfer, "alert2")
    # Only alert1 comes back; alert2 never does.
    messages = [
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"}),
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/info", {"fw": 1399, "git": "1234abcd", "dirty": 0}),
    ]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is False


def test_a_node_reporting_the_wrong_build_fails(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.0)  # 0: discovery never runs its loop body at all
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    transfer = _make_can_file_transfer(tmp_path)
    _seed_can_node_online(transfer, "alert1")
    messages = [
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"}),
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/info", {"fw": 1398, "git": "51142aae", "dirty": 0}),
    ]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    assert transfer._verify_after_transfer() is False


def test_a_dirty_node_build_warns_but_still_succeeds(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch, caplog: pytest.LogCaptureFixture) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.0)  # 0: discovery never runs its loop body at all
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    transfer = _make_can_file_transfer(tmp_path)
    _seed_can_node_online(transfer, "alert1")
    messages = [
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"}),
        _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/info", {"fw": 1399, "git": "1234abcd", "dirty": 1}),
    ]
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, messages)  # type: ignore  # deliberate test double for the MQTT client
    with caplog.at_level(logging.WARNING):
        assert transfer._verify_after_transfer() is True
    assert any("dirty" in r.message.lower() for r in caplog.records)


# ---------------------------------------------------------------------------
# Fleet status: one wildcard subscription across every ESP device and CAN node, read-only.
# ---------------------------------------------------------------------------

def test_status_flag_parses_and_defaults_to_false() -> None:
    parser = ota.build_arg_parser()
    assert parser.parse_args(["--status"]).status is True
    assert parser.parse_args([]).status is False


def test_fleet_status_on_connect_subscribes_all_four_wildcards() -> None:
    status = ota.FleetStatus(ota.MQTTConfig(host="broker"))
    status.mqtt_client = _ScriptedMQTT(status._on_message)  # type: ignore  # deliberate test double for the MQTT client
    status._on_connect(None, None, None, 0, None)
    assert set(cast(_ScriptedMQTT, status.mqtt_client).subscribed) == {
        'iot/dtos/+/availability', 'iot/dtos/+/info',
        'iot/dtos/+/+/availability', 'iot/dtos/+/+/info',
    }


def test_fleet_status_on_connect_does_nothing_on_a_failed_connect() -> None:
    status = ota.FleetStatus(ota.MQTTConfig(host="broker"))
    status.mqtt_client = _ScriptedMQTT(status._on_message)  # type: ignore  # deliberate test double for the MQTT client
    status._on_connect(None, None, None, 1, None)
    assert cast(_ScriptedMQTT, status.mqtt_client).subscribed == []


def test_fleet_status_on_message_routes_device_and_can_node_topics() -> None:
    status = ota.FleetStatus(ota.MQTTConfig(host="broker"))
    status._on_message(None, None, _fake_message("iot/dtos/AABBCCDDEEFF/availability", {"state": "online"}))
    status._on_message(None, None, _fake_message("iot/dtos/AABBCCDDEEFF/info", {"git": "1234abcd", "fw": 42}))
    status._on_message(None, None, _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/availability", {"state": "offline"}))
    status._on_message(None, None, _fake_message(f"iot/dtos/{GATEWAY_MAC}/alert1/info", {"git": "deadbeef", "fw": 7}))
    assert status.entries[("AABBCCDDEEFF", None)] == {"availability": "online", "info": {"git": "1234abcd", "fw": 42}}
    assert status.entries[(GATEWAY_MAC, "alert1")] == {"availability": "offline", "info": {"git": "deadbeef", "fw": 7}}


def test_fleet_status_on_message_ignores_unrelated_topics() -> None:
    status = ota.FleetStatus(ota.MQTTConfig(host="broker"))
    status._on_message(None, None, _fake_message("iot/dtos/AABBCCDDEEFF/common", {"whatever": 1}))
    status._on_message(None, None, _fake_message("iot/stod/AABBCCDDEEFF/availability", {"state": "online"}))
    assert status.entries == {}


def test_fleet_status_on_message_survives_malformed_json() -> None:
    status = ota.FleetStatus(ota.MQTTConfig(host="broker"))
    status._on_message(None, None, _fake_message("iot/dtos/AABBCCDDEEFF/info", "not json"))
    assert status.entries[("AABBCCDDEEFF", None)]["info"] is None


def test_format_fleet_status_flags_current_and_outdated_builds(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        ("a1b2c3d4e5f6", None): {"availability": "online", "info": {"git": "1234abcd", "fw": 42}},
        ("a1b2c3d4e5f7", "alert1"): {"availability": "online", "info": {"git": "deadbeef", "fw": 7}},
    }
    report = ota.format_fleet_status(entries, _cli_projects())
    assert "Sample sensor  (a1b2c3d4e5f6)" in report    # named as the menu names it: friendly name and MAC
    assert "online" in report and "1234abcd (current)" in report
    assert "deadbeef (outdated, expected 1234abcd)" in report


def test_format_fleet_status_flags_dirty_builds_and_missing_info(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        ("a1b2c3d4e5f6", None): {"availability": "online", "info": {"git": "1234abcd", "fw": 42, "dirty": 1}},
        ("deadbeefcafe", None): {"availability": "offline", "info": None},
    }
    report = ota.format_fleet_status(entries, _cli_projects())
    assert "[dirty]" in report
    assert "deadbeefcafe" in report and "no info" in report


def test_format_fleet_status_groups_by_project(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        ("a1b2c3d4e5f6", None): {"availability": "online", "info": {"git": "1234abcd"}},
        (GATEWAY_MAC, None): {"availability": "online", "info": {"git": "1234abcd"}},
    }
    report = ota.format_fleet_status(entries, _cli_projects())
    thermo, gateway = report.split("CAN gateway", 1)
    assert "Thermometer  (project_esp8266_thermo)" in thermo
    assert "Sample sensor" in thermo and "Sample gateway" not in thermo
    assert "Sample gateway" in gateway


def test_format_fleet_status_leaves_out_a_project_nothing_answered_from(
        monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        ("a1b2c3d4e5f6", None): {"availability": "online", "info": {"git": "1234abcd"}},
    }
    report = ota.format_fleet_status(entries, _cli_projects())
    assert "Thermometer" in report
    assert "CAN gateway" not in report          # no empty heading for a project that is all quiet


def test_format_fleet_status_tells_two_devices_of_the_same_name_apart(
        monkeypatch: pytest.MonkeyPatch) -> None:
    # devices.yaml may give the same friendly name to a device in each of two projects. The
    # project heading and the MAC are what make the two lines readable as different devices.
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    projects = _cli_projects()
    for project in projects:
        project.devices[0].friendly_name = "Sample device"
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        ("a1b2c3d4e5f6", None): {"availability": "online", "info": {"git": "1234abcd"}},
        (GATEWAY_MAC, None): {"availability": "offline", "info": {"git": "1234abcd"}},
    }
    report = ota.format_fleet_status(entries, projects)
    assert "Sample device  (a1b2c3d4e5f6)" in report
    assert f"Sample device  ({GATEWAY_MAC})" in report


def test_format_fleet_status_indents_a_gateways_nodes_under_it(
        monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        (GATEWAY_MAC, "alert2"): {"availability": "online", "info": {"git": "1234abcd"}},
        (GATEWAY_MAC, None): {"availability": "online", "info": {"git": "1234abcd"}},
        (GATEWAY_MAC, "alert1"): {"availability": "online", "info": {"git": "1234abcd"}},
    }
    device, node1, node2 = ota.format_fleet_status(entries, _cli_projects()).splitlines()[1:]
    assert device.startswith("  Sample gateway") and GATEWAY_MAC in device
    assert node1.startswith("    alert1") and node2.startswith("    alert2")


def test_format_fleet_status_keeps_nodes_of_a_gateway_that_did_not_answer(
        monkeypatch: pytest.MonkeyPatch) -> None:
    # Only the node's retained topics arrived. Its subtopic alone says nothing about whose node it
    # is, so the gateway still gets its line - just without a state of its own to report.
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        (GATEWAY_MAC, "alert1"): {"availability": "online", "info": {"git": "1234abcd"}},
    }
    report = ota.format_fleet_status(entries, _cli_projects()).splitlines()
    assert report[1].strip() == f"Sample gateway  ({GATEWAY_MAC})"      # named, but no columns
    assert report[2].startswith("    alert1") and "online" in report[2]


def test_format_fleet_status_files_an_unlisted_mac_under_its_own_heading(
        monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota.git_utils, "get_git_hash", lambda: 0x1234ABCD)
    entries: Dict[tuple[str, Optional[str]], Dict[str, Any]] = {
        ("a1b2c3d4e5f6", None): {"availability": "online", "info": {"git": "1234abcd"}},
        ("aabbccddeeff", None): {"availability": "online", "info": {"git": "1234abcd"}},
        ("ddeeff001122", "alert9"): {"availability": "online", "info": {"git": "1234abcd"}},
    }
    report = ota.format_fleet_status(entries, _cli_projects())
    known, unlisted = report.split(ota._FLEET_STATUS_UNLISTED_HEADING, 1)
    assert "Sample sensor" in known and "aabbccddeeff" not in known
    assert "aabbccddeeff" in unlisted                    # an unknown device
    assert "ddeeff001122" in unlisted and "alert9" in unlisted   # and an unknown gateway's node


def test_format_fleet_status_reports_nothing_answered() -> None:
    assert "No device answered" in ota.format_fleet_status({}, _cli_projects())


# --- Rollout order: devices.yaml's `rollout` section ------------------------

_ROLLOUT_DEVICES_YAML = """
projects:
  - name: Thermometer
    pio_project: project_esp8266_thermo
    devices:
      - mac: a1b2c3d4e5f6
        friendly_name: Sample sensor
  - name: CAN gateway
    pio_project: project_esp32_can
    devices:
      - mac: a1b2c3d4e5f7
        friendly_name: Sample gateway
        files:
          - name: "CAN alert firmware upload"
            local_path: fw.bin
            pio_env: nanoatmega328_alert
            device_path: /canAlertFw.bin
"""


def _rollout_manager(tmp_path: Path, rollout: str) -> "tuple[ota.DeviceManager, list[ota.ProjectEntry]]":
    """A DeviceManager over a devices.yaml carrying the given `rollout` block, already loaded."""
    (tmp_path / "devices.yaml").write_text(_ROLLOUT_DEVICES_YAML + rollout, encoding="utf-8")
    manager = ota.DeviceManager(str(tmp_path / "otaUpdate.py"))
    return manager, manager.load()


def test_parse_rollout_keeps_the_order_given(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  steps:
    - mac: a1b2c3d4e5f7
    - mac: a1b2c3d4e5f6
""")
    steps = manager.parse_rollout(projects)
    assert [s.device.mac for s in steps] == ["a1b2c3d4e5f7", "a1b2c3d4e5f6"]
    assert steps[0].project.pio_project == "project_esp32_can"


def test_parse_rollout_inherits_the_section_default_and_takes_an_override(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  soak_seconds: 120
  steps:
    - mac: a1b2c3d4e5f6
      soak_seconds: 900
    - mac: a1b2c3d4e5f7
""")
    steps = manager.parse_rollout(projects)
    assert steps[0].soak_seconds == 900.0        # the step's own
    assert steps[1].soak_seconds == 120.0        # the section default
    assert steps[1].reboot_timeout == ota.DEFAULT_REBOOT_TIMEOUT_SECONDS


def test_parse_rollout_without_a_section_yields_no_steps(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, "")
    assert manager.parse_rollout(projects) == []


def test_parse_rollout_resolves_before_firmware_to_the_devices_file_entries(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  steps:
    - mac: a1b2c3d4e5f7
      before_firmware:
        - "CAN alert firmware upload"
""")
    step = manager.parse_rollout(projects)[0]
    assert [f.name for f in step.before_firmware] == ["CAN alert firmware upload"]
    assert step.before_firmware[0].pio_env == "nanoatmega328_alert"


def test_parse_rollout_unknown_mac_raises(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  steps:
    - mac: aabbccddeeff
""")
    with pytest.raises(ValueError, match="aabbccddeeff"):
        manager.parse_rollout(projects)


def test_parse_rollout_repeated_mac_raises(tmp_path: Path) -> None:
    # Updating one device twice in a run is never what was meant, and the second pass would find
    # it already current and skip - hiding the typo instead of reporting it.
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  steps:
    - mac: a1b2c3d4e5f6
    - mac: a1b2c3d4e5f6
""")
    with pytest.raises(ValueError, match="more than once"):
        manager.parse_rollout(projects)


def test_parse_rollout_before_firmware_the_device_does_not_accept_raises(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  steps:
    - mac: a1b2c3d4e5f6
      before_firmware:
        - "CAN alert firmware upload"
""")
    with pytest.raises(ValueError, match="CAN alert firmware upload"):
        manager.parse_rollout(projects)


def test_parse_rollout_step_without_a_mac_raises(tmp_path: Path) -> None:
    manager, projects = _rollout_manager(tmp_path, """
rollout:
  steps:
    - soak_seconds: 60
""")
    with pytest.raises(ValueError, match="mac"):
        manager.parse_rollout(projects)


# --- SoakWatcher: proving an updated device stayed up ------------------------

MAC = "a1b2c3d4e5f6"


def _watcher(**kwargs: Any) -> "ota.SoakWatcher":
    params: Dict[str, Any] = {"soak_seconds": 0.5, "baseline_timeout": 0.05}
    params.update(kwargs)
    return ota.SoakWatcher(ota.MQTTConfig(host="broker"), MAC, **params)


class _SoakMQTT:
    """MQTTClient stand-in for SoakWatcher. Which list a loop() call draws from follows the
    watcher's own drain flag rather than the clock, so a message lands on the side of the baseline
    the test meant it to whatever the machine is doing."""

    def __init__(self, watcher: "ota.SoakWatcher", baseline: list[Any], soak: list[Any]) -> None:
        self._watcher = watcher
        self._baseline = list(baseline)
        self._soak = list(soak)
        self.subscribed: list[str] = []
        self.disconnected = False

    def connect(self) -> bool:
        self._watcher._on_connect(None, None, None, 0, None)
        return True

    def subscribe(self, topic: str) -> None:
        self.subscribed.append(topic)

    def loop(self, timeout: float = 0.1) -> None:
        del timeout
        queue = self._soak if self._watcher.baseline_done else self._baseline
        if queue:
            self._watcher._on_message(None, None, queue.pop(0))

    def disconnect(self) -> None:
        self.disconnected = True


def _online(mac: str = MAC) -> Any:
    return _fake_message(f"iot/dtos/{mac}/availability", {"state": "online"})


def _drive(watcher: "ota.SoakWatcher", baseline: list[Any], soak: list[Any]) -> "tuple[Optional[str], _SoakMQTT]":
    double = _SoakMQTT(watcher, baseline, soak)
    watcher.mqtt_client = double  # type: ignore[assignment]  # deliberate test double for the MQTT client
    return watcher.run(), double


def test_soak_subscribes_to_the_three_topics_a_drop_shows_up_on() -> None:
    watcher = _watcher()
    _, double = _drive(watcher, [_online()], [])
    assert double.subscribed == [f"iot/dtos/{MAC}/availability",
                                 f"iot/dtos/{MAC}/info",
                                 f"iot/dtos/{MAC}/diag"]


def test_soak_also_watches_the_can_nodes_when_asked() -> None:
    watcher = _watcher(watch_nodes=True)
    _, double = _drive(watcher, [_online()], [])
    # The nodes answer availability and info; diag is the ESP-side Connectivity's, so they have none.
    assert f"iot/dtos/{MAC}/+/availability" in double.subscribed
    assert f"iot/dtos/{MAC}/+/info" in double.subscribed
    assert f"iot/dtos/{MAC}/+/diag" not in double.subscribed


def test_soak_holds_when_nothing_arrives_after_the_baseline() -> None:
    watcher = _watcher()
    reason, double = _drive(watcher, [_online()], [])
    assert reason is None
    assert double.disconnected is True


def test_soak_drains_the_retained_update_aftermath_without_failing() -> None:
    # Everything the update itself left retained answers the subscription at once: the device is
    # online, it published info as it started, and diag for the reboot's own outage. None of that
    # is a fresh drop, and a soak that called it one could never pass.
    watcher = _watcher()
    reason, _ = _drive(watcher, [
        _online(),
        _fake_message(f"iot/dtos/{MAC}/info", {"git": "5f14ea69", "boot": 12}),
        _fake_message(f"iot/dtos/{MAC}/diag", {"cause": "MQTT_CONNECTION_LOST", "n": 3}),
    ], [])
    assert reason is None


def test_soak_fails_when_the_device_goes_offline() -> None:
    watcher = _watcher()
    reason, _ = _drive(watcher, [_online()], [
        _fake_message(f"iot/dtos/{MAC}/availability", {"state": "offline"}),
    ])
    assert reason is not None and "went offline" in reason


def test_soak_fails_on_a_restart_and_names_the_stage_the_last_run_reached() -> None:
    # info is published once per startup, so a second one is a restart; boot 9 is BrokerConnect,
    # which says the run before it never got past connecting to the broker.
    watcher = _watcher()
    reason, _ = _drive(watcher, [_online()], [
        _fake_message(f"iot/dtos/{MAC}/info", {"git": "5f14ea69", "boot": 9}),
    ])
    assert reason is not None and "restarted" in reason and "boot stage 9" in reason


def test_soak_fails_on_a_reconnect_that_left_no_restart_behind() -> None:
    # diag goes out on every offline->online transition, which catches the drop that does not
    # reboot the device and so publishes no new info.
    watcher = _watcher()
    reason, _ = _drive(watcher, [_online()], [
        _fake_message(f"iot/dtos/{MAC}/diag", {"cause": "MQTT_CONNECTION_LOST", "n": 4}),
    ])
    assert reason is not None
    assert "dropped its connection" in reason and "MQTT_CONNECTION_LOST" in reason and "#4" in reason


def test_soak_reports_the_first_signal_not_the_last() -> None:
    watcher = _watcher()
    reason, _ = _drive(watcher, [_online()], [
        _fake_message(f"iot/dtos/{MAC}/availability", {"state": "offline"}),
        _fake_message(f"iot/dtos/{MAC}/info", {"git": "5f14ea69", "boot": 9}),
    ])
    assert reason is not None and "went offline" in reason


def test_soak_fails_on_a_node_that_drops_behind_its_gateway() -> None:
    watcher = _watcher(watch_nodes=True)
    reason, _ = _drive(watcher, [_online()], [
        _fake_message(f"iot/dtos/{MAC}/alert1/availability", {"state": "offline"}),
    ])
    assert reason is not None and f"{MAC}/alert1" in reason


def test_soak_refuses_to_start_against_a_device_that_is_not_online() -> None:
    watcher = _watcher()
    reason, _ = _drive(watcher, [
        _fake_message(f"iot/dtos/{MAC}/availability", {"state": "offline"}),
    ], [])
    assert reason is not None and "not online as the soak starts" in reason


# --- Rollout plan: what one fleet snapshot says is left to do ----------------

CURRENT = "5f14ea69"
OLD = "3c82d528"


def _rollout_steps() -> "list[ota.RolloutStep]":
    """The canary thermometer, then the gateway carrying its CAN alert image."""
    thermo, gateway = _cli_projects()
    return [
        ota.RolloutStep(project=thermo, device=thermo.devices[0], soak_seconds=900.0),
        ota.RolloutStep(project=gateway, device=gateway.devices[0],
                        before_firmware=[gateway.devices[0].files[0]]),
    ]


def _entry(git: str, state: str = "online", dirty: int = 0) -> "Dict[str, Any]":
    return {"availability": state, "info": {"git": git, "dirty": dirty}}


def test_rollout_plan_marks_an_outdated_device_pending() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {("a1b2c3d4e5f6", None): _entry(OLD)}, CURRENT)
    assert planned[0].status is ota.StepStatus.PENDING
    assert planned[0].reported == OLD


def test_rollout_plan_skips_a_device_already_on_this_build() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {("a1b2c3d4e5f6", None): _entry(CURRENT)}, CURRENT)
    assert planned[0].status is ota.StepStatus.SKIPPED_CURRENT


def test_rollout_plan_updates_a_device_whose_build_is_dirty() -> None:
    # The hash matches but the tree it came from did not, so what is on the device is not this
    # build and saying "current" would be a lie.
    planned = ota.build_rollout_plan(_rollout_steps(),
                                     {("a1b2c3d4e5f6", None): _entry(CURRENT, dirty=1)}, CURRENT)
    assert planned[0].status is ota.StepStatus.PENDING


def test_rollout_plan_skips_a_device_that_did_not_answer() -> None:
    # Nothing came back for the thermometer at all: it is off, and the rest of the fleet carries on.
    planned = ota.build_rollout_plan(_rollout_steps(), {("a1b2c3d4e5f7", None): _entry(OLD)}, CURRENT)
    assert planned[0].status is ota.StepStatus.SKIPPED_OFFLINE
    assert planned[1].status is ota.StepStatus.PENDING


def test_rollout_plan_skips_a_device_that_answered_offline() -> None:
    planned = ota.build_rollout_plan(
        _rollout_steps(), {("a1b2c3d4e5f6", None): _entry(OLD, state="offline")}, CURRENT)
    assert planned[0].status is ota.StepStatus.SKIPPED_OFFLINE


def test_rollout_plan_picks_up_a_gateway_whose_nodes_were_left_behind() -> None:
    # The ESP32 is on this build but alert1 is not. Skipping here would leave the node on the old
    # image with nothing in the order that would ever return to it.
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f7", None): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert1"): _entry(OLD),
    }, CURRENT)
    assert planned[1].status is ota.StepStatus.PENDING


def test_rollout_plan_skips_a_gateway_whose_nodes_are_current_too() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f7", None): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert1"): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert2"): _entry(CURRENT),
    }, CURRENT)
    assert planned[1].status is ota.StepStatus.SKIPPED_CURRENT


def test_rollout_plan_keeps_the_order_the_steps_came_in() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {}, CURRENT)
    assert [p.step.device.mac for p in planned] == ["a1b2c3d4e5f6", "a1b2c3d4e5f7"]


def test_format_rollout_plan_lists_each_step_with_its_soak_and_extras() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f6", None): _entry(OLD),
        ("a1b2c3d4e5f7", None): _entry(OLD),
    }, CURRENT)
    lines = ota.format_rollout_plan(planned, CURRENT).splitlines()
    assert CURRENT in lines[0]
    assert lines[2].startswith("  1. Thermometer") and "Sample sensor" in lines[2]
    assert "pending" in lines[2] and "soak 900s" in lines[2]
    assert lines[3].startswith("  2. CAN gateway") and "Sample gateway" in lines[3]
    assert "soak 300s" in lines[3]
    # The gateway's pre-firmware transfer is listed under it, so the order inside a step is visible.
    assert lines[4].strip() == "+ CAN alert firmware upload"


def test_format_rollout_plan_names_the_project_on_every_line() -> None:
    # The order runs across projects, so the heading --status groups under is no help here; two
    # devices of the same friendly name are only told apart by the project beside them.
    thermo, gateway = _cli_projects()
    thermo.devices[0].friendly_name = "Sample device"
    gateway.devices[0].friendly_name = "Sample device"
    planned = [ota.PlannedStep(ota.RolloutStep(project=thermo, device=thermo.devices[0]),
                               ota.StepStatus.PENDING),
               ota.PlannedStep(ota.RolloutStep(project=gateway, device=gateway.devices[0]),
                               ota.StepStatus.PENDING)]
    lines = ota.format_rollout_plan(planned, CURRENT).splitlines()
    assert "Thermometer" in lines[2] and "CAN gateway" in lines[3]


def test_format_rollout_plan_says_so_when_there_is_no_order() -> None:
    assert "no steps" in ota.format_rollout_plan([], CURRENT)


def test_format_rollout_summary_shows_what_became_of_each_step() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f6", None): _entry(OLD),
        ("a1b2c3d4e5f7", None): _entry(OLD),
    }, CURRENT)
    planned[0].status = ota.StepStatus.DONE
    planned[1].status = ota.StepStatus.FAILED
    planned[1].detail = "a1b2c3d4e5f7 went offline during the soak"
    summary = ota.format_rollout_summary(planned, CURRENT)
    assert "done" in summary and "failed" in summary
    assert "went offline during the soak" in summary
    # A finished step says what it left the device on, not only what discovery found before it.
    assert f"{OLD} -> {CURRENT}" in summary


# --- run_rollout: order, stopping, and what the summary is left holding ------

class _RecordingRun:
    """Stands in for _run_rollout_step: records the MACs it was asked for, and fails on one."""

    def __init__(self, fail_on: Optional[str] = None, reason: str = "went offline during the soak") -> None:
        self.seen: list[str] = []
        self._fail_on = fail_on
        self._reason = reason

    def __call__(self, entry: "ota.PlannedStep", config_manager: Any, mqtt_config: Any) -> Optional[str]:
        del config_manager, mqtt_config
        self.seen.append(entry.step.device.mac)
        return self._reason if entry.step.device.mac == self._fail_on else None


def _planned(*statuses: "ota.StepStatus") -> "list[ota.PlannedStep]":
    return [ota.PlannedStep(step, status) for step, status in zip(_rollout_steps(), statuses, strict=True)]


def test_run_rollout_sends_every_pending_step_in_order(monkeypatch: pytest.MonkeyPatch) -> None:
    runner = _RecordingRun()
    monkeypatch.setattr(ota, "_run_rollout_step", runner)
    planned = _planned(ota.StepStatus.PENDING, ota.StepStatus.PENDING)
    assert ota.run_rollout(planned, cast(Any, None), cast(Any, None)) is True
    assert runner.seen == ["a1b2c3d4e5f6", "a1b2c3d4e5f7"]
    assert [p.status for p in planned] == [ota.StepStatus.DONE, ota.StepStatus.DONE]


def test_run_rollout_leaves_a_skipped_step_alone(monkeypatch: pytest.MonkeyPatch) -> None:
    runner = _RecordingRun()
    monkeypatch.setattr(ota, "_run_rollout_step", runner)
    planned = _planned(ota.StepStatus.SKIPPED_OFFLINE, ota.StepStatus.PENDING)
    assert ota.run_rollout(planned, cast(Any, None), cast(Any, None)) is True
    assert runner.seen == ["a1b2c3d4e5f7"]
    assert planned[0].status is ota.StepStatus.SKIPPED_OFFLINE


def test_run_rollout_stops_at_the_first_failure(monkeypatch: pytest.MonkeyPatch) -> None:
    # No board here can roll back, so a build that fails one device must not reach the next: every
    # device it is sent to afterwards is another one needing a cable.
    runner = _RecordingRun(fail_on="a1b2c3d4e5f6")
    monkeypatch.setattr(ota, "_run_rollout_step", runner)
    planned = _planned(ota.StepStatus.PENDING, ota.StepStatus.PENDING)
    assert ota.run_rollout(planned, cast(Any, None), cast(Any, None)) is False
    assert runner.seen == ["a1b2c3d4e5f6"]                      # the gateway was never touched
    assert planned[0].status is ota.StepStatus.FAILED
    assert planned[0].detail == "went offline during the soak"
    assert planned[1].status is ota.StepStatus.NOT_REACHED


def test_run_rollout_summary_names_the_step_that_stopped_it(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "_run_rollout_step", _RecordingRun(fail_on="a1b2c3d4e5f6"))
    planned = _planned(ota.StepStatus.PENDING, ota.StepStatus.PENDING)
    ota.run_rollout(planned, cast(Any, None), cast(Any, None))
    summary = ota.format_rollout_summary(planned, CURRENT)
    assert "failed" in summary and "not reached" in summary
    assert "went offline during the soak" in summary


# --- validate_args: the flag combinations the parser cannot turn back itself --

def _complaint(*argv: str) -> Optional[str]:
    return ota.validate_args(ota.build_arg_parser().parse_args(list(argv)))


def test_rollout_alone_is_accepted() -> None:
    assert _complaint("--rollout") is None
    assert _complaint("--rollout", "--dry-run") is None
    assert _complaint("--rollout", "--yes") is None


def test_rollout_refuses_a_target_or_an_action() -> None:
    # It has its own order to walk, so a device or an action beside it names a second intention.
    assert _complaint("--rollout", "--device", "a1b2c3d4e5f6") is not None
    assert _complaint("--rollout", "--device", "a1b2c3d4e5f6", "--firmware") is not None
    assert _complaint("--rollout", "--ota-timeout", "30") is not None
    assert _complaint("--rollout", "--upload-port", "/dev/ttyUSB0") is not None


def test_answers_that_stand_alone_refuse_the_rollout() -> None:
    assert _complaint("--list", "--rollout") is not None
    assert _complaint("--status", "--rollout") is not None


def test_rollout_companions_need_the_rollout() -> None:
    assert _complaint("--dry-run") is not None
    assert _complaint("--yes") is not None
    assert _complaint("--device", "a1b2c3d4e5f6", "--firmware", "--yes") is not None


def test_existing_combinations_still_judged_the_same_way() -> None:
    assert _complaint("--device", "a1b2c3d4e5f6", "--firmware") is None
    assert _complaint("--firmware") is not None                     # an action with no device
    assert _complaint("--list", "--device", "a1b2c3d4e5f6") is not None
    assert _complaint("--device", "a1b2c3d4e5f6", "--firmware", "--upload-port", "/dev/x") is not None


# --- CanNodePresence: the nodes behind a gateway that has just restarted -----

GW = "a1b2c3d4e5f7"


class _PresenceMQTT:
    """MQTTClient stand-in for CanNodePresence: each loop() hands over the next scripted message."""

    def __init__(self, checker: "ota.CanNodePresence", messages: list[Any]) -> None:
        self._checker = checker
        self._messages = list(messages)
        self.subscribed: list[str] = []
        self.disconnected = False

    def connect(self) -> bool:
        self._checker._on_connect(None, None, None, 0, None)
        return True

    def subscribe(self, topic: str) -> None:
        self.subscribed.append(topic)

    def loop(self, timeout: float = 0.1) -> None:
        del timeout
        if self._messages:
            self._checker._on_message(None, None, self._messages.pop(0))

    def disconnect(self) -> None:
        self.disconnected = True


def _node_avail(node: str, state: str) -> Any:
    return _fake_message(f"iot/dtos/{GW}/{node}/availability", {"state": state})


def _presence(nodes: list[str], messages: list[Any],
              per_node: float = 0.25) -> "tuple[Optional[str], _PresenceMQTT]":
    checker = ota.CanNodePresence(ota.MQTTConfig(host="broker"), GW, nodes, timeout_per_node=per_node)
    double = _PresenceMQTT(checker, messages)
    checker.mqtt_client = double  # type: ignore[assignment]  # deliberate test double for the MQTT client
    return checker.run(), double


def test_can_node_presence_passes_once_every_node_is_back() -> None:
    reason, double = _presence(["alert1", "alert2"],
                               [_node_avail("alert1", "online"), _node_avail("alert2", "online")])
    assert reason is None
    assert double.subscribed == [f"iot/dtos/{GW}/+/availability"]
    assert double.disconnected is True


def test_can_node_presence_names_the_node_that_never_returned() -> None:
    # The gateway came up on MQTT and held its soak, but alert2 never answered over the bus - so
    # its availability stays where init() left it, and nothing else in the rollout would notice.
    reason, _ = _presence(["alert1", "alert2"], [_node_avail("alert1", "online")])
    assert reason is not None and "alert2" in reason and "alert1" not in reason


def test_can_node_presence_still_waits_after_a_node_reports_offline_first() -> None:
    # init() leaves every node's availability retained as offline, so that is what answers the
    # subscription first; the wait is for the online that follows it.
    reason, _ = _presence(["alert1"],
                          [_node_avail("alert1", "offline"), _node_avail("alert1", "online")])
    assert reason is None


def test_can_node_presence_ignores_another_gateways_nodes() -> None:
    reason, _ = _presence(["alert1"], [
        _fake_message("iot/dtos/aabbccddeeff/alert1/availability", {"state": "online"}),
    ])
    assert reason is not None and "alert1" in reason


def test_can_node_presence_has_nothing_to_wait_for_without_nodes() -> None:
    # A device with no CAN nodes behind it: the check is not something to skip at the call site.
    checker = ota.CanNodePresence(ota.MQTTConfig(host="broker"), "a1b2c3d4e5f6", [])
    assert checker.run() is None


def test_rollout_plan_records_the_live_nodes_of_a_step() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f7", None): _entry(OLD),
        ("a1b2c3d4e5f7", "alert1"): _entry(OLD),
        ("a1b2c3d4e5f7", "alert2"): _entry(OLD, state="offline"),
    }, CURRENT)
    # Only the one that answered online is expected back: the other was never going to be reached.
    assert planned[1].nodes == ["alert1"]
    assert planned[0].nodes == []


# --- _run_rollout_step: that the checks are actually reached ----------------

class _StubConfigManager:
    def get_firmware_path(self, pio_project: str) -> Path:
        return Path(f"/nonexistent/{pio_project}/firmware.bin")


def _stub_step(monkeypatch: pytest.MonkeyPatch, *, upload_ok: bool = True,
               soak: Optional[str] = None, presence: Optional[str] = None) -> "list[str]":
    """Runs one gateway step with every worker stubbed out, and reports which ones it reached."""
    reached: list[str] = []

    class _Updater:
        def __init__(self, *args: Any, **kwargs: Any) -> None: del args, kwargs
        def run(self) -> bool:
            reached.append("firmware")
            return upload_ok

    class _Soak:
        def __init__(self, *args: Any, **kwargs: Any) -> None: del args, kwargs
        def run(self) -> Optional[str]:
            reached.append("soak")
            return soak

    class _Presence:
        def __init__(self, *args: Any, **kwargs: Any) -> None: del args, kwargs
        def run(self) -> Optional[str]:
            reached.append("presence")
            return presence

    monkeypatch.setattr(ota, "OTAUpdater", _Updater)
    monkeypatch.setattr(ota, "SoakWatcher", _Soak)
    monkeypatch.setattr(ota, "CanNodePresence", _Presence)
    _, gateway = _cli_projects()
    entry = ota.PlannedStep(ota.RolloutStep(project=gateway, device=gateway.devices[0]),
                            ota.StepStatus.PENDING, nodes=["alert1"])
    reached.append(f"result={ota._run_rollout_step(entry, cast(Any, _StubConfigManager()), cast(Any, None))}")
    return reached


def test_rollout_step_checks_the_nodes_after_the_gateway_soak(monkeypatch: pytest.MonkeyPatch) -> None:
    assert _stub_step(monkeypatch) == ["firmware", "soak", "presence", "result=None"]


def test_rollout_step_fails_when_a_node_never_came_back(monkeypatch: pytest.MonkeyPatch) -> None:
    reached = _stub_step(monkeypatch, presence="CAN node(s) did not come back: alert1")
    assert reached[-1] == "result=CAN node(s) did not come back: alert1"


def test_rollout_step_does_not_reach_the_nodes_when_the_soak_failed(monkeypatch: pytest.MonkeyPatch) -> None:
    reached = _stub_step(monkeypatch, soak="went offline during the soak")
    assert "presence" not in reached


def test_rollout_step_does_not_soak_an_upload_that_failed(monkeypatch: pytest.MonkeyPatch) -> None:
    reached = _stub_step(monkeypatch, upload_ok=False)
    assert reached == ["firmware", "result=firmware upload did not complete"]


# --- CAN cascade: what an upload reached, and what it could not -------------

def _cascade_transfer(tmp_path: Path, *, confirmed: "list[str]", missed: "list[str]",
                      pio_env: Optional[str] = "nanoatmega328_alert") -> "ota.FileTransfer":
    entry = ota.FileEntry(name="CAN alert firmware upload", device_path="/canAlertFw.bin",
                          local_path=_write(tmp_path, "fw.bin", b"nanoatmega328_alert\x00fw"),
                          pio_env=pio_env)
    transfer = ota.FileTransfer(ota.DeviceConfig(mac_address=GW, project_name="project_esp32_can"),
                                ota.MQTTConfig(host="broker"), entry)
    transfer.nodes_confirmed = list(confirmed)
    transfer.nodes_missed = list(missed)
    return transfer


def test_cascade_notes_name_the_nodes_left_on_the_old_image(tmp_path: Path) -> None:
    notes = ota._can_cascade_notes(_cascade_transfer(tmp_path, confirmed=["alert1"], missed=["alert2"]))
    assert notes == ["offline, not reflashed: alert2"]


def test_cascade_notes_say_when_nothing_answered_at_all(tmp_path: Path) -> None:
    # Every node off: not a failure, but a run that reflashed nothing should not read as a clean one.
    notes = ota._can_cascade_notes(_cascade_transfer(tmp_path, confirmed=[], missed=["alert1", "alert2"]))
    assert "offline, not reflashed: alert1, alert2" in notes
    assert any("no CAN node answered" in n for n in notes)


def test_cascade_notes_stay_silent_on_a_clean_run(tmp_path: Path) -> None:
    assert ota._can_cascade_notes(_cascade_transfer(tmp_path, confirmed=["alert1", "alert2"], missed=[])) == []


def test_cascade_notes_stay_silent_for_an_ordinary_file(tmp_path: Path) -> None:
    # No pio_env means no CAN nodes behind the transfer at all, so there is nothing to report.
    assert ota._can_cascade_notes(_cascade_transfer(tmp_path, confirmed=[], missed=[], pio_env=None)) == []


def test_verify_records_the_nodes_it_could_not_reach(tmp_path: Path,
                                                    monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "CAN_NODE_DISCOVERY_TIMEOUT_SECONDS", 0.05)
    monkeypatch.setattr(ota, "CAN_NODE_REBOOT_TIMEOUT_PER_NODE_SECONDS", 0.05)
    transfer = _cascade_transfer(tmp_path, confirmed=[], missed=[])
    transfer.mqtt_client = _ScriptedMQTT(transfer._on_message, [  # type: ignore[assignment]  # deliberate test double
        _node_avail("alert1", "online"),
        _node_avail("alert2", "offline"),
    ])
    # alert1 is watched and never reports a reboot, so the verification fails; alert2 was off, so
    # the cascade never had it to reach and it is recorded as left behind rather than as a failure.
    assert transfer._verify_after_transfer() is False
    assert transfer.nodes_missed == ["alert2"]
    assert transfer.nodes_confirmed == []


def test_can_node_presence_budget_grows_with_the_bus() -> None:
    # The gateway asks each node in turn over the bus, so two nodes take twice the waiting of one.
    one = ota.CanNodePresence(ota.MQTTConfig(host="broker"), GW, ["alert1"], timeout_per_node=30.0)
    many = ota.CanNodePresence(ota.MQTTConfig(host="broker"), GW,
                               ["alert1", "alert2", "irrigation1"], timeout_per_node=30.0)
    assert one.timeout == 30.0
    assert many.timeout == 90.0


def test_rollout_plan_does_not_hold_a_step_pending_for_a_node_that_is_off() -> None:
    # alert2 is on the old image but switched off, so this run cannot reach it whatever it does.
    # Holding the step would re-send the gateway's firmware on every rollout and still not update
    # the node; the run that finds alert2 back on the bus is the one that picks it up.
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f7", None): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert1"): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert2"): _entry(OLD, state="offline"),
    }, CURRENT)
    assert planned[1].status is ota.StepStatus.SKIPPED_CURRENT
    assert planned[1].nodes == ["alert1"]


def test_rollout_plan_picks_a_gateway_up_once_its_node_is_back_on_the_bus() -> None:
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f7", None): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert1"): _entry(CURRENT),
        ("a1b2c3d4e5f7", "alert2"): _entry(OLD),
    }, CURRENT)
    assert planned[1].status is ota.StepStatus.PENDING
    assert planned[1].nodes == ["alert1", "alert2"]


def test_rollout_plan_counts_every_node_role_behind_a_gateway() -> None:
    # A second kind of node on the same bus is no different to the first: the plan waits for both.
    planned = ota.build_rollout_plan(_rollout_steps(), {
        ("a1b2c3d4e5f7", None): _entry(OLD),
        ("a1b2c3d4e5f7", "alert1"): _entry(OLD),
        ("a1b2c3d4e5f7", "irrigation1"): _entry(OLD),
    }, CURRENT)
    assert planned[1].nodes == ["alert1", "irrigation1"]


class _SlowSoakMQTT(_SoakMQTT):
    """A loop() that takes long enough to carry the clock past the soak deadline checked the turn
    before it - which is when a heartbeat gets a negative remaining to print."""

    def loop(self, timeout: float = 0.1) -> None:
        super().loop(timeout)
        time.sleep(0.05)


def test_soak_heartbeat_never_counts_below_zero(monkeypatch: pytest.MonkeyPatch,
                                                caplog: pytest.LogCaptureFixture) -> None:
    monkeypatch.setattr(ota, "SOAK_HEARTBEAT_SECONDS", 0.01)
    watcher = _watcher(soak_seconds=0.06, baseline_timeout=0.01)
    watcher.mqtt_client = _SlowSoakMQTT(watcher, [_online()], [])  # type: ignore[assignment]  # deliberate test double
    with caplog.at_level(logging.INFO):
        assert watcher.run() is None
    beats = [r.message for r in caplog.records if "holding," in r.message]
    assert beats, "the heartbeat never fired, so nothing was pinned down"
    assert all("-" not in beat.split("holding, ")[1] for beat in beats), beats


# --- A late reboot: what the device says about it, rather than a guess -------

def _late_updater(tmp_path: Path, info: "Optional[Dict[str, Any]]") -> "ota.OTAUpdater":
    """An updater past the transfer, having seen the device go offline but not come back within
    its budget. `info` is what the device reports during the diagnosis window, if anything.

    The budget is zero so that it is already spent: the wait for it runs no passes at all, which
    puts whatever the double has to deliver squarely in the window that follows, whatever the
    machine is doing."""
    updater = _make_ota_updater(tmp_path, reboot_timeout=0.0)
    messages = [] if info is None else [_fake_message(updater.device_config.info_topic, info)]
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, messages)  # type: ignore[assignment]  # deliberate test double
    updater._saw_offline_since_start = True
    updater._info_is_fresh = False
    return updater


def test_a_device_that_never_comes_back_is_still_only_a_guess(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "REBOOT_DIAGNOSIS_WINDOW_SECONDS", 0.05)
    updater = _late_updater(tmp_path, None)
    assert updater._verify_after_transfer() is False
    assert "may be stuck rebooting" in updater._late_reboot_report()


def test_a_late_report_names_the_reset_and_the_stage_the_last_run_reached(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    # The device answers after the budget: reset reason 1 is a watchdog on an ESP8266, and boot 9
    # says the run before it died at BrokerConnect. Guessing "stuck rebooting" throws that away,
    # and it is what someone would otherwise go and read off the retained topic by hand.
    monkeypatch.setattr(ota, "REBOOT_DIAGNOSIS_WINDOW_SECONDS", 5.0)
    updater = _late_updater(tmp_path, {"git": "aa6c3b4d", "rr": 1, "boot": 9})
    assert updater._verify_after_transfer() is False        # a late answer is still a failure
    report = updater._late_reboot_report()
    assert "reset reason 1" in report and "boot stage 9" in report and "aa6c3b4d" in report
    assert "stuck rebooting" not in report


def test_a_late_report_says_unknown_for_fields_the_device_left_out(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ota, "REBOOT_DIAGNOSIS_WINDOW_SECONDS", 5.0)
    updater = _late_updater(tmp_path, {"git": "aa6c3b4d"})
    assert updater._verify_after_transfer() is False
    assert "reset reason unknown" in updater._late_reboot_report()


def test_the_diagnosis_window_is_not_entered_when_the_device_never_went_offline(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    # Nothing to diagnose: the transfer landed but the device never restarted, so there is no
    # boot to ask about and no reason to wait another window for one.
    monkeypatch.setattr(ota, "REBOOT_DIAGNOSIS_WINDOW_SECONDS", 30.0)
    updater = _make_ota_updater(tmp_path, reboot_timeout=0.0)
    updater.mqtt_client = _ScriptedMQTT(updater._on_message, [])  # type: ignore[assignment]  # deliberate test double
    started = time.time()
    assert updater._verify_after_transfer() is False
    assert time.time() - started < 5.0


def test_normalization_deduplicates_decoded_certificates_in_first_occurrence_order() -> None:
    second = _CERTIFICATE.replace(b"MAA=", b"MDE=")
    # Alternate unused padding bits decode to the same DER bytes.
    duplicate = _CERTIFICATE.replace(b"MAA=", b"MAB=")
    assert ota.normalize_certificate_bundle(_CERTIFICATE + second + duplicate) == _CERTIFICATE + second


@pytest.mark.parametrize("as_bytes", [False, True])
def test_normalization_accepts_utf8_bom_and_rewraps_base64(as_bytes: bool) -> None:
    encoded = base64.b64encode(bytes(range(100))).decode("ascii")
    bundle = '\ufeff' + _CERTIFICATE.decode().replace("MAA=", encoded).replace('\n', '\r\n')
    expected_lines = '\n'.join(encoded[i:i + 64] for i in range(0, len(encoded), 64))
    expected = _CERTIFICATE.decode().replace("MAA=", expected_lines).encode("ascii")
    assert ota.normalize_certificate_bundle(bundle.encode('utf-8') if as_bytes else bundle) == expected


@pytest.mark.parametrize("certificate", [b"", b"not PEM", _CERTIFICATE.replace(b"MAA=", b"!!!"),
                                         _CERTIFICATE.replace(b"CERTIFICATE", b"PRIVATE KEY"),
                                         _CERTIFICATE.replace(b"MAA=", b""), _CERTIFICATE + b"trailing data"])
def test_normalization_rejects_anything_but_certificate_blocks(certificate: bytes) -> None:
    with pytest.raises(ValueError, match="certificate") as error:
        ota.normalize_certificate_bundle(certificate)
    assert "trailing data" not in str(error.value)


@pytest.mark.parametrize("value", ["yes", 1, None])
def test_render_server_json_rejects_a_non_boolean_ha_discovery(value: object) -> None:
    with pytest.raises(ValueError, match="haDiscovery"):
        ota.render_server_json(_SECRET_FIELDS, {"haDiscovery": value})


def test_render_server_json_keeps_a_boolean_ha_discovery() -> None:
    assert json.loads(ota.render_server_json(_SECRET_FIELDS, {"haDiscovery": False}))["haDiscovery"] is False


# --- A broker that stops answering -------------------------------------------

class _GoneClient:
    """paho.Client whose connection is no longer there."""

    def loop(self, timeout: float = 0.1) -> Any:
        del timeout
        return ota.mqtt.MQTT_ERR_CONN_LOST


def test_a_lost_broker_connection_is_an_error() -> None:
    client = ota.MQTTClient(ota.MQTTConfig(host="broker"))
    client.client = _GoneClient()  # type: ignore[assignment]  # deliberate test double for paho's client
    with pytest.raises(ConnectionError):
        client.loop()


class _LostSoakMQTT(_SoakMQTT):
    """Loses the broker as soon as the soak itself begins."""

    def loop(self, timeout: float = 0.1) -> None:
        if self._watcher.baseline_done:
            raise ConnectionError("lost the connection to the broker")
        super().loop(timeout)


def test_soak_does_not_hold_when_the_broker_connection_is_lost() -> None:
    watcher = _watcher()
    double = _LostSoakMQTT(watcher, [_online()], [])
    watcher.mqtt_client = double  # type: ignore[assignment]  # deliberate test double for the MQTT client
    reason = watcher.run()
    assert reason is not None and "lost the connection" in reason
    assert double.disconnected is True


@pytest.mark.parametrize("kind", ["file", "command"])
def test_a_broker_that_never_accepts_the_connection_times_out(tmp_path: Path, kind: str) -> None:
    device = ota.DeviceConfig(mac_address="AABBCCDDEEFF", project_name="x")
    config = ota.MQTTConfig(host="broker")
    worker: Any = (ota.CommandSender(device, config, ota.CommandEntry(name="reboot", cmd="reboot"))
                   if kind == "command" else
                   ota.FileTransfer(device, config, ota.FileEntry(name="f", device_path="/f"),
                                    ota.FileDataProvider(_write(tmp_path, "f.bin", b"x"))))
    worker.timer_start = time.time() - (worker.timeout_seconds + 1)
    worker._process_state()
    assert worker.state == ota.TransferState.ERROR
