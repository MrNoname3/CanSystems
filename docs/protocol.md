# Protocol: MQTT, on-device configuration, OTA

What travels between the nodes, the gateway and the server. The overview is in the
[README](../README.md); the OTA tool's own usage is in [`ota/README.md`](../ota/README.md).

## MQTT scheme

- Device → server: `iot/dtos/<mac>/<subtopic>`; server → device: `iot/stod/<mac>/<subtopic>`.
- A device takes no retained message: the broker would hand a command over again on every
  reconnect. Commands are published without the retain flag.
- Every node publishes a retained `availability` topic (LWT) and a retained `info` topic
  (fw version = git commit count, git hash, dirty flag, reset reason, and `boot`: how far the
  previous run's startup got as a `BootStage` ordinal — `0` when nothing was recorded, `12` once
  the main loop had the device).
- The info topic's `rr` is the SDK's own enum on the ESP nodes. On the CAN nodes it is the
  bitmask `ResetHandler::getResetReason()` builds — MCUSR in bits 0-3, a deliberate-restart flag
  in bit 4, and why in bits 5-7. Read it back as three fields rather than looking a value up:

  | Bits | What they carry |
  |------|-----------------|
  | 0-3 | MCUSR as the hardware left it. `0x05` is a power-on (brown-out comes up with it), `0x04` a brown-out while running — the urboot envs set BOD to 4.3 V — and `0x08` a reset pin *or* a hang the watchdog caught: urboot consumes EXTRF, so the two look alike. A whole `rr` of `0x00` means the node is not running urboot, the only bootloader that hands MCUSR on. |
  | 4 | Set when the reset came from `restartMCU()`. Those always arrive through the watchdog, so bit 3 is set alongside. |
  | 5-7 | The `ResetHandler::RestartCause` ordinal, meaningful only while bit 4 is set. The enum is the list; a new cause needs no change here. |
- After every reconnect the node publishes a retained `diag` topic: the cause of the last
  disconnect (MQTT status or `NETWORK_LOST`), its UTC timestamp, the offline duration in
  seconds (measured from client-side detection, i.e. up to ~2x keepalive after the actual
  drop), a since-boot reconnect counter, and `pingRetry`, the keep-alive pings the TCP client
  refused to take since boot — those are retried rather than dropped, so the count is what tells
  a keep-alive loss caused here apart from one the network caused. Kept in RAM only: an outage
  that ends in the offline-watchdog MCU reset is reported by the `info` topic's reset reason
  instead.
- CAN sub-devices get their own sub-tree: `iot/dtos/<mac>/alert1/{availability,info,ota,button}`.
  An alert node takes `{"Colors":[r,g,b]}` on its `iot/stod` topic to set the LEDs, and
  `{"Sound":n,"Volume":v}` to play a track - with `Colors` if it should light up while playing.
- The gateway hands out CAN addresses on its own `can` subtopic. A node with nothing in EEPROM
  answers on an address it derives from its unique id (`0x300 | (crc16(uid) & 0xFF)`) and
  announces itself there every 5 seconds; the gateway keeps what it hears for 30 seconds. Both
  answers go to the subtopic the question arrived on:

  ```
  {"list":true}                            -> {"waiting":[{"uid":"a1b2c3d4e5f60708","at":789}]}
  {"assign":{"uid":"a1b2c3d4e5f60708","id":26}}   -> {"type":1,"cmd":9,"err":0}   (ACK)
  ```

  `assign` refuses an `id` of 0, the master's, one a driver already answers on, or one from the
  provisional block; the node itself refuses a request that did not come from the master or that
  names an address it no longer holds. On success it stores the pair and restarts.
- Home Assistant MQTT discovery is opt-in via `"haDiscovery": true` in `server.json`;
  when disabled, the nodes actively retract their previously published entities.

## On-device configuration (LittleFS)

| File | Purpose |
|------|---------|
| `/config/server.json`  | Wi-Fi + MQTT credentials, server URL/port, `haDiscovery` toggle |
| `/config/mosq-ca.crt`  | CA certificate for TLS server validation (NTP sync runs first for X.509) |
| `/config/tube.json`    | Geiger tube type (rad node only) |

`server.json` is rendered per device by `ota/otaUpdate.py` from `ota/secrets.yaml`
(git-ignored secrets) + `ota/devices.yaml` (non-secret fields); the first LittleFS image of a
fresh device is flashed over USB by the tool's **Initial provisioning** action, which stages
the device's `/config/*` files into the transient, git-ignored `data/` directory and runs
`uploadfs`. See [`ota/README.md`](../ota/README.md).

## OTA and file transfer

**ESP firmware / files (MQTT):** `ota/otaUpdate.py` sends files as base64 pieces with per-piece
ACK. A firmware upload must carry a `binId`, which the running firmware checks against its own
PIO env before accepting the transfer; from there it streams into the Updater and reboots. Other
files go to a temp file, are MD5-verified and renamed into place (file names are allow-listed).
The 100-byte piece size is deliberate — larger pieces measured slower in practice.

**CAN device firmware (two-stage):** the ATmega firmware is first uploaded to the gateway's
LittleFS as `/canAlertFw.bin` (this also auto-triggers the CAN OTA), then streamed over the CAN
bus one `OtaCanFrame::dataPieceSize` chunk per frame — the eighth data byte carries the piece's
place in the stream — checked against a CRC16 over the whole image. The ATmega stages it to its
SPI flash (W25Q64); on reset the urboot **dual-boot** bootloader programs the MCU from SPI
flash. Result: `{"OTA":"[OK]"}` / `{"OTA":"[ERR]"}` on the device's `ota` subtopic.

Every node expecting that file is updated from the one upload, **one transfer at a time**: they
share a CAN bus and a controller that holds a single frame, so running them together finishes no
sooner and keeps each node in transfer twice as long. A node that is not answering its ping is
skipped rather than queued, and the image's checksum is computed once for the whole batch.
