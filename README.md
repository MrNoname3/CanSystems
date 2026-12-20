# CanSystems

[![CI](https://github.com/MrNoname3/CanSystems/actions/workflows/ci.yml/badge.svg)](https://github.com/MrNoname3/CanSystems/actions/workflows/ci.yml)

Firmware monorepo for a distributed home-IoT system: ESP8266/ESP32 nodes talk to a Mosquitto
broker over MQTT/TLS (with optional Home Assistant auto-discovery), and an ESP32 gateway bridges
a 500 kbit/s CAN bus of ATmega328P devices onto MQTT. Everything — firmware, configuration files,
even the CAN devices' firmware — is updatable over the air through MQTT.

> **About this repository.** This is a personal project built for my own home setup, shared as a
> **reference to draw ideas from** rather than a turnkey product to deploy as-is — the hardware,
> CAN IDs and device list are specific to my installation. If something here is useful to you,
> take the pattern and adapt it. Things it may be worth a look for: a CAN↔MQTT bridge, an
> MQTT-based OTA scheme that also updates the AVR CAN nodes through the ESP32 gateway, a native
> (host) test setup with hardware shims for embedded code, and a one-command release gate
> (build + tests + static analysis + lint/type/format) mirrored in CI.

## Where to find what

| Question | File |
|----------|------|
| Rules for editing, committing, merging | [`AGENTS.md`](AGENTS.md) |
| MQTT topics, CAN commissioning, OTA flow | [`docs/protocol.md`](docs/protocol.md) |
| Clone setup, release gate, CI, dependencies, bench tools | [`docs/development.md`](docs/development.md) |
| OTA tool, `secrets.yaml`, provisioning, fleet rollout | [`ota/README.md`](ota/README.md) |
| Browser installer, releases | [`web/README.md`](web/README.md) |
| ATmega bootloader and fuses | [`bootloader/README.md`](bootloader/README.md) |
| Alert node sound files | [`audio/README.md`](audio/README.md) |

## Architecture

```
                     MQTT over TLS
  Server side  ─────────────────────────  Device side
┌──────────────────┐                  ┌─────────────────────────┐
│ Mosquitto broker │◄────────────────►│ ESP8266 nodes           │
│ Home Assistant   │                  │  • rad    (ENC28J60 LAN)│
│ ota/otaUpdate.py │                  │  • thermo (Wi-Fi)       │
└──────────────────┘                  ├─────────────────────────┤
                                      │ ESP32 CAN gateway       │
                                      │  (LAN8720 Ethernet)     │
                                      └───────────┬─────────────┘
                                          CAN bus │ 500 kbit/s, ext. ID
                                      ┌───────────┴─────────────┐
                                      │ ATmega328P devices      │
                                      │  • alert (LED+MP3+sens.)│
                                      │  • irrigation (pumps)   │
                                      └─────────────────────────┘
```

## Firmware targets (PlatformIO environments)

| Environment                | MCU        | Role |
|----------------------------|------------|------|
| `nanoatmega328_alert`      | ATmega328P | CAN alert node: WS2812 strip, DFPlayer MP3, Si7021 + LDR, pushbutton |
| `nanoatmega328_irrigation` | ATmega328P | CAN irrigation node: 4 pump channels, flow/current safety checks, moisture sensors (CAN-only — see below) |
| `project_esp8266_rad`      | ESP8266    | Geiger counter (CPM → µSv/h) + 433 MHz RF transceiver, ENC28J60 Ethernet |
| `project_esp8266_thermo`   | ESP8266    | DS18B20 multi-probe thermometer (works with zero probes — handy as a test board) |
| `project_esp32_can`        | ESP32      | CAN↔MQTT gateway for the alert nodes, LAN8720 Ethernet |
| `esp8266_wifi_bench`       | ESP8266    | On-demand bench sketch for `lib/wifiSecurity`, the ESP8266 targets' WPA3-SAE / PMF station stack (not built by default) |
| `native_test`              | host       | Native unit-test suite (custom runner + shims) |

The irrigation node is **CAN-only for now**: it publishes `MOISTURE_DATA` and
`IRRIGATION_ERROR` on the bus, but the gateway has no driver registered for its CAN ID, so
those frames are dropped and nothing reaches MQTT or Home Assistant. The node is dormant and a
`CanIrrigationDriver` is future work; `CanMqttGateway` already carries the shared parts
(availability, info, OTA, discovery), so only `processCanFrameArrived()` would need writing.

The `nanoatmega328_bootloader_*` environments only burn the urboot bootloader and fuses
(see [`bootloader/README.md`](bootloader/README.md) for the variants, fuses and rebuild steps).

## How it works

- **MQTT:** every node has its own `iot/dtos/<mac>/…` and `iot/stod/<mac>/…` topics, with retained
  `availability`, `info` and `diag`. CAN nodes get a sub-tree under the gateway, which also hands
  out their CAN addresses.
- **Configuration** lives on each ESP's LittleFS under `/config/`, rendered per device by the OTA
  tool from `ota/secrets.yaml` + `ota/devices.yaml`.
- **OTA:** ESP firmware and files go over MQTT; CAN node firmware goes to the gateway first, which
  streams it over the bus, and the urboot dual-boot bootloader installs it.

Topics, payloads, reset-reason bits, CAN commissioning and the OTA wire flow:
[`docs/protocol.md`](docs/protocol.md).

## Repository layout

| Path | Contents |
|------|----------|
| `src/main_*.cpp` | One entry point per environment (selected via `build_src_filter`) |
| `lib/`           | Feature libraries (task scheduler, MQTT/CAN stacks, drivers, OTA, …) |
| `docs/`          | [Protocol](docs/protocol.md) and [development](docs/development.md) reference |
| `test/`          | Native test suites + `test/_shims/` (Arduino/LittleFS/Update/PubSubClient fakes) |
| `web/`           | Browser firmware and configuration installer for the ESP boards, published with each release — see [`web/README.md`](web/README.md) |
| `ota/`           | Server-side OTA/file-transfer tool + its own [README](ota/README.md) (runtime deps in `ota/requirements.txt`: `paho-mqtt`, `pyyaml`, `tqdm`) |
| `scripts/`       | Build helpers (git version injection, ELF→BIN, library patching, size compare) and the release gate (`release_check.py`) |
| `bootloader/`    | Prebuilt urboot images for the ATmega nodes |
| `data/`          | LittleFS image source — transient and git-ignored; `ota/otaUpdate.py` provisioning generates and clears it |
| `audio/`         | MP3 set for the alert node's DFPlayer SD card (see [`audio/README.md`](audio/README.md)) |
| `work/`          | Working files (downloads, test harnesses, captured logs); the directory is committed, its contents are git-ignored |

## Building and testing

```sh
pio run                                          # build all environments
pio run -e project_esp8266_thermo -t upload      # serial flash one target
pio test -e native_test                          # native test suite
python3 scripts/release_check.py                 # the whole release gate, as CI runs it
```

Setup of a fresh clone, the release gate, CI, releases and the bench tools:
[`docs/development.md`](docs/development.md). Setting up a new device: [`ota/README.md`](ota/README.md).

## Gotchas

- **Cross-project reflash:** a running firmware only accepts an OTA image that names its own
  environment, so converting a board to another project needs a one-time serial flash.
- **CAN IDs** are stored in EEPROM (CRC-protected). A node with none announces itself and is
  given one over the gateway's `can` subtopic (see [`docs/protocol.md`](docs/protocol.md)). Building once with
  `NEW_CAN_ADDRESS` defined in `platformio.ini` (master ID is `MASTER_CAN_ADDRESS=10`) and then
  removing it again writes the pair directly — that is the route for a node that already has an
  address, since only a node still waiting for one is on the commissioning list.
