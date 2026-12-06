# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

Firmware for an ESP32 that reads a German digital electricity meter's optical
interface (SML / IEC 62056-21 telegrams), stores readings in a local ring
buffer, and uploads them to a PHP/MySQL backend (`backend/`) over TLS. It
imitates parts of a real Smart Meter Gateway (TAF 6/7/14) without being a
certified one. Two build targets: `esp32c3` (single-core) and
`esp32-nodemcu`/`esp32dev` (dual-core) — this difference matters a lot for
timing-sensitive code (see Architecture below).

## Build / flash / test

PlatformIO project, no separate test suite — verification is: it compiles for
both environments, and (for anything touching telegram parsing, storage, or
timing) a build is tested on a real device before being considered done.

```bash
# Build (verify compiles) — do this for BOTH envs after any src/ change
pio run -e esp32c3
pio run -e esp32-nodemcu

# Flash over USB serial
pio run -e esp32c3 -t upload

# Flash over OTA (ArduinoOTA, no auth) — device IP, not upload_port from platformio.ini
pio run -e esp32c3 -t upload --upload-port <device-ip>

# Serial monitor
pio run -e esp32c3 -t monitor
```

On Windows, if `pio` isn't on PATH, use the full path:
`"$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe"`.

`src/build_info.h` is auto-generated at build time by
`scripts/gen_build_time.py` (embeds the git branch and timestamp) — never
edit it by hand. **Release binaries must only be built on `main`** after
merging; check the generated `BUILD_BRANCH_STR` is `"main"` before treating a
build as a release artifact.

First-time setup: copy `src/wifi_credentials.h.example` →
`src/wifi_credentials.h` (gitignored). Backend setup is documented in
`backend/database_setup.md` and `backend/FW_UPDATE.md`.

## Versioning

`src/version.h` (`FIRMWARE_VERSION`) and `CHANGELOG.md` must be updated with
every change, in the same commit. `CONFIG_VERSION` in the same file is the
IotWebConf NVS config schema version — bump it only when the parameter layout
actually changes (see Architecture → persistence below), not on every release.

## Architecture

### Concurrency model (the thing most bugs come from)

`loop()` runs at priority 3. Several FreeRTOS tasks run alongside it, created
in `main.cpp::setup()`:

- `telegramTask` (prio 2) — owns all UART reads via `handle_Telegram_receive()`
  (telegram.cpp). Equal priority to the backend upload tasks is deliberate: on
  the single-core `esp32c3`, a lower-priority telegramTask gets starved by a
  multi-second TLS upload and telegrams pile up in the UART buffer.
- `supervisorTask` (prio 4, above `loop()`) — watchdog; must stay able to
  preempt a busy-looping `loop()`.
- `BrutePatience_task` (prio 1) — optical PIN recovery sweep (see below).
- `mystromTask` (prio 1) — does the myStrom (WiFi smart-plug PV sensor) HTTP
  read. Split into its own task specifically because a blocking socket read
  is I/O-wait and yields the CPU even on the single-core C3, whereas doing the
  same read inline in `loop()`/`MeterValue_store()` would block telegram
  reception for the read's whole timeout. The store (`meter_store.cpp`)
  requests a read via `myStrom_requestRead()` and defers committing
  (`meter_store_deferred`) until `myStrom_resultReady()` is true — a reading
  is never uploaded while its myStrom value is still in flight. When touching
  this path, keep in mind `handle_MeterValue_store()`'s normal 1 Hz throttle
  is intentionally bypassed only while a store is actually deferred
  (`taf_store_deferred_pending`) — letting that flag get stuck true turns
  `loop()` into a busy-loop, and letting it reset too eagerly defeats the
  "fetch myStrom once per store, not once per retry" design the polling
  interval depends on.

Shared state between `telegramTask` and `loop()`/the store path
(`LastMeterValue`, the meter value ring buffer) is protected by
`Sema_MeterBuffer`; backend upload vs. new data arriving is protected by
`Sema_Backend`. A function that reads/writes either must take the matching
semaphore — grep for the existing `xSemaphoreTake`/`Give` pairs around a
variable before adding a new call site.

### Telegram parsing (`telegram.cpp`)

Two protocols, tried in order: SML (most meters) then IEC 62056-21 (timeout
delimited only). SML frames are now parsed as soon as the buffer holds a
complete frame (start escape `1b1b1b1b 01010101` … end escape `1b1b1b1b 1a` +
3 trailing bytes), not only after the 30 ms inter-telegram gap — this exists
specifically so telegrams that piled up during a telegramTask stall are
drained one at a time instead of overflowing the 1024 B app buffer (log code
`3001`). **There is deliberately no CRC check** on the trailing bytes (tried
once, reverted — not worth the complexity here); the 30 ms gap timeout
remains the fallback trigger and the only trigger for IEC.

### Storage (`meter_store.cpp`, `meter_value.cpp`)

A packed ring buffer (`MeterValues`), written from both ends to prioritize
TAF7 (timed mark) entries over TAF14 (interval) entries without TAF7 ever
being starved for space:
- `override=true` (TAF7 mark / boot snapshot / manual TAF6) writes ascending
  from index 0.
- `override=false` (TAF14) writes descending from the last index, and may be
  overwritten by TAF7 when the buffer is full (TAF14 may not overwrite TAF7).

A store is skipped (not an error) when the value is unchanged since the last
successful store — except TAF7-class stores, which always record their own
entry, and TAF14, which re-stores every 15 min anyway as an "alive"
heartbeat. `METER_VALUE_NONE` (`INT32_MIN`) is the sentinel for "no value"
(myStrom down, no DS18B20, etc.) and is translated to `NULL` for the backend
— never 0, which would be a real reading.

### Backend protocol / OTA (`backend_client.cpp`, `ota_pull.cpp`, `backend/`)

Firmware ≥ 1.4.0 reports `fw`/`hw` on every backend call; the backend answers
with an `fw_update` object when a different version is centrally assigned
(`backend/fw_targets.php`), the device downloads via `fw_download.php`,
verifies SHA-256, flashes, and self-validates post-boot (rolls back to the
previous firmware if the post-update backend check doesn't succeed within
15 min, or on an early crash). Full protocol and server layout:
`backend/FW_UPDATE.md`. `fw_targets.php`, `backend/credentials.php`, and
`backend/fw_releases/*.bin` are not in git (gitignored; live only on the
server) — `manifests/v<version>/<hw>/manifest.json` in this repo is the
source of truth for version/sha256/size pairs, copied into
`fw_releases/v<version>/<hw>/` on the server (by hand or via
`fw_fetch.php`, which pulls a tagged GitHub release).

### Optical PIN recovery ("Brute Patience", `brute_patience.cpp`)

Auto-starts only when the attached meter looks like a locked Iskra meter
(extended data set still PIN-locked + manufacturer code `ISK`) — never pokes
an already-unlocked meter or a different make. Runs as its own low-priority
task so a multi-hour sweep doesn't interfere with telegram reception.

### Core code prefixes

Each roughly maps to one `.cpp`/`.h` pair: `Log_` (log_buffer.cpp, the
*Eichlog*-style event log, numeric codes), `Telegram_` (telegram.cpp),
`MeterValue_` (meter_value.cpp / meter_store.cpp), `Param_`
(IotWebConf parameter groups, defined in main.cpp / app_globals.h), `Time_`
(time_utils.cpp), `Webclient_` (backend_client.cpp, outbound), `Webserver_`
(webserver_*.cpp, the device's own config UI), `BrutePatience_`
(brute_patience.cpp), `myStrom_` (sensors.cpp).

### Persistence (NVS / IotWebConf / RTC)

Parameter storage layout (IotWebConf groups/params, `CONFIG_VERSION`) and any
`RTC_NOINIT`-style persistence are load-bearing for every device already
deployed in the field — changing either without a deliberate migration plan
bricks or resets existing devices. Treat these as requiring explicit sign-off
before changing, not something to refactor opportunistically.

Since 1.5.4 the connection settings (WiFi, AP password, thing name, backend
endpoint/ID/token) are also kept as a rescue copy in the NVS namespace
`rescue` (`config_rescue.cpp`). It is only written when the IotWebConf blob
reads back cleanly and the values are plausible, and used (RAM only) when the
blob is unreadable or a required field is missing. Its key names are part of
the persistent layout as well; 1.6.0's import reads them as a fallback.

## Remote devices must stay recoverable

Several devices run unattended in the field with no physical access (e.g.
N41, TA7). A change must never be able to leave a device unreachable or
unable to pull a further firmware update, because the only way back from
that is a site visit:
- **The IotWebConf/NVS config layout is the most dangerous part of this
  codebase to touch.** A bad parameter-group/schema change (without bumping
  `CONFIG_VERSION` and a real migration, or bumping it incorrectly) can make
  an already-deployed device read garbage WiFi credentials or parameters on
  its next boot — which can strand it with no WiFi *and* no config AP to fix
  it from. See the Persistence section above; this is the same constraint,
  called out again here because it's the single most likely way to actually
  brick a field device, not just a correctness bug.
- Never touch OTA/`ArduinoOTA`/backend-update plumbing (`ota_pull.cpp`,
  `OTA_setup()`, the `fw`/`hw` report, SHA-256 check) without keeping a way
  for the device to receive the *next* fix — the existing rollback-on-failed-
  post-update-check is what currently guarantees that; don't weaken it.
- Never change the WiFi connect/AP-fallback logic
  (`handle_wifi_setup_lifecycle()`, `handle_check_wifi_connection()`) in a way
  that could strand a device without WiFi and without its config AP.

## Conventions

- Comments and log/commit messages in English.
- Prefer the simple fix over one that also handles a rare edge case — this
  firmware runs unattended on hardware that's hard to reach for debugging, so
  simple and well-understood beats defensive-but-complex.
- When a design choice is non-obvious (why *this* timeout, why *this* task
  priority, why no CRC check), a short comment explaining the *why* is
  expected — several of the trickiest bugs in this codebase came from that
  context being missing.
