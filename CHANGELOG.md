# Changelog

All notable changes to this project will be documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.6.0] - unreleased (test build 1.6.0-t19 for the local long-term tests)

### Fixed in 1.6.0-t19
- **Backend:** `m180` = 0x80000000 is no longer stored as NULL (the t17
  encoding, no device runs t17 any more). Old firmware misreads 1.8.0 as
  exactly that value in the valTime window; as NULL it bypassed the rollback
  and power checks and was stored with the garbage 2.8.0 of the same
  telegram (AB4 2026-12-12 16:03, TE6 12.12 18:01 and 13.12 12:15, 2.8.0 =
  2147483648). It is now rejected again like any implausible value.
- Importing the IotWebConf blob no longer overwrites a working WiFi/backend
  setting (SSID, endpoint, ID, token, AP password) with an empty value from
  the blob when there is no rescue copy to take it from (NVS too full, log
  2013). The own value is kept instead (new log 2016). Seen on tes: after a
  rollback to 1.5.4 the stale blob with an empty backend ID would have been
  re-imported and left the device answering 403.

### Changed in 1.6.0-t18
- Every value field of the wire format is optional and follows only its own
  checkbox: with "Netzbezug (1.8.0)" off, `m180` is left out of `fields=`
  and the buffer (t17 sent it as 0x80000000). The temperature is no longer
  forced into the buffer by the thermometer-only mode; it follows only
  "Temperatursensor" / myStrom. thermo_only keeps its other effects (no
  telegram watchdog, temperature counts as a change, store without 1.8.0).
- **Backend (deploy before any device runs t18):** a manifest without `m180`
  stores 1.8.0 as NULL (before: 0); empty slots are still skipped.

### Changed in 1.6.0-t17
- "Netzbezug (1.8.0)" off now really means "1.8.0 not sent": the value is
  stored as METER_VALUE_NONE and reaches the backend as NULL, also when a
  meter is attached and telegrams keep coming (t16 sent the telegram value).
  Thermometer-only devices (tks) send NULL instead of 0. The "Last Meter
  Value" card shows 1.8.0 without green then; the buffer page shows "-".
- **Backend (deploy before any device runs t17):** `index.php` stores
  0x80000000 in `m180` as NULL. Rollback, power and identical-value checks
  only run between two real 1.8.0 values, and a NULL never replaces the last
  real value they compare against. Older backends would store 214,748,364.8
  Wh instead.

### Changed in 1.6.0-t16
- /config: the group is now called "Messwerte & Sensoren" (t15: "Gesendete
  Daten"), without the hint line; the row "IP to get Meter Values From" sits
  directly below its checkbox.
- /config: the group "Advanced Sys Config" is gone (its only setting, LED
  Blink, is no longer shown). A group whose settings are all hidden is not
  shown.
- "Netzeinspeisung (2.8.0)" (`buf_280`) is on by default. Devices that
  imported their settings from IotWebConf (every device coming from 1.5.x)
  have the value stored and keep it; only new or erased devices (ts3) follow
  the new default.
- /config: "myStrom (PV-Erzeugung + Temperatur)" also sends the temperature
  myStrom delivers: `buf_temp` is now on if the DS18B20 OR myStrom is checked.
  t15 tied `buf_temp` to the DS18B20 only, so saving the settings of a myStrom
  device without DS18B20 (N41) would have stopped sending its temperature.
  t15 only ran on ts3.
- The row "IP to get Meter Values From" only appears while "Get Meter Value
  from other SMGWLite Client" is checked.
- "LED Blink" is no longer shown on /config; the stored value (default on)
  stays in effect.

### Changed in 1.6.0-t15
- /config: the group "Additional Meters & Sensors" is now "Gesendete Daten"
  with one checkbox per value: Netzbezug (1.8.0), Netzeinspeisung (2.8.0),
  myStrom, Temperatursensor. "Netzbezug" off is the thermometer-only mode
  (`thermo_only`). myStrom and the temperature sensor are read and sent
  together (one checkbox sets `mystrom_on`+`buf_solar` / `temp_on`+`buf_temp`;
  shown checked only if both are on). The myStrom IP row only appears while
  myStrom is checked. The NVS keys are unchanged; a device keeps its current
  behaviour until its settings are saved again.
- After a save that changed the backend endpoint, ID or token, the page runs
  the backend connection test (host, certificate, ID & token) and shows the
  result. Offline (AP only) it shows a hint instead.

### Fixed in 1.6.0-t14 (existing since before 1.6.0)
- SML meters that send their seconds counter in an entry's valTime (seen on
  Z19/EMH and AB4/EFR) could not be read for ~5 min every 18 h 12 min
  (2^16 s), logging bursts of 3006 and 1208. The parser took the first 0x52
  byte after the OBIS code as the scaler; while the counter's second byte was
  0x52 (256 s) it read the unit as the value. The list entry is now parsed by
  its structure (status, valTime and unit skipped by their encoded length);
  the old byte scan stays only as a fallback for entries that are not
  encoded as expected. Earlier firmware had a ~68 min gap (4096 s) at the
  same rhythm.

### Fixed in 1.6.0-t13 (existing since before 1.6.0)
- A pulled update on a full NVS lost its automatic rollback: the flags
  written before the restart ("pending", bad_ver) failed silently, so the
  new image confirmed itself on its first boot without the 15 min backend
  check (seen on ts2, 1.5.4 -> 1.6.0-t12, NVS filled like tes). The flags are
  now read back; if they did not stick, the boot partition is switched back,
  the device stays on its firmware, logs 6034 and retries after the backoff.
  Only protects updates started by 1.6.0 or later - 1.5.4 cannot be changed.

### Fixed in 1.6.0-t12 (existing since before 1.6.0)
- False "no serial data for 5 min" (3007) on dual-core devices while
  telegrams kept coming (Z19, ~1-2x per night): the watchdog read millis()
  before the last-byte timestamp written by telegramTask on the other core;
  a byte in between made the difference wrap. The timestamps are now read
  first.

### Fixed in 1.6.0-t11
- The config page reported "saved" even when the NVS rejected a write (seen
  once on tes, nearly full NVS, during the power-cut test): the old value
  silently stayed. It now shows an error and logs 2015. The WiFi setup
  checks its write too (2015 if the new credentials did not reach flash).

### Changed in 1.6.0-t10
- A failed WiFi setup from the home network (no client in the AP) goes back
  to the saved credentials at once instead of holding the forced AP until
  the next supervisor tick; the error now shows after ~25 s instead of more
  than a minute. With a client in the AP the AP stays, as before.

### Fixed in 1.6.0-t10
- WiFi setup page: when the last status polls got no answer at all, the
  spinner kept running for good; it now shows an error.

### Fixed in 1.6.0-t9
- WiFi setup (/wifiSetup) on a device that was online saved a WRONG password
  when the SSID stayed the same (seen on tes and Z19): the WiFi manager went
  on with its online check after the page handler had switched to the AP,
  found the STA down and reconnected with the old credentials; /wifiStatus
  saw "connected, same SSID" and stored the new, never tested password. On
  the next restart the device could not join its WiFi any more. The online
  check now stops when a handler changed the state, and success also needs
  the password the driver runs with to be the new one.

### Fixed in 1.6.0-t8
- Router switched off: t7 first chose the AP that stays up (7016) and only
  switched to the short AP (7015) about 2 min later (seen on Z19 and tks).
  The decision read WiFi.status(), which WiFi.begin() does not reset: it
  still showed WL_CONNECTION_LOST from the beacon timeout of the old
  connection. It now uses the disconnect reasons of each attempt (event
  callback); reasons that only mean "an existing connection ended" (beacon
  timeout, leave, expire) do not count.

### Changed in 1.6.0-t7
- The high-volume routine log entries 1010 (TAF7 trigger), 1011 (TAF14
  trigger), 1017 (value stored) and the value count (100000+n) are only
  logged with the new setting `log_verbose` (Debug, default off). They made
  up most of all entries and flushed the 200-entry ring in ~1.5 h, so after
  the 8 h WiFi tests tks and Z19 had lost the start of the outage (1009,
  7010). A run of 1201 is now collapsed into one entry, as intended (it was
  always broken up by 1011).

- The AP no longer stays up during a router outage. With t4-t6 phones that
  know the AP joined it by themselves every time the router was off (seen
  with two devices during the nightly WiFi-off test). Now the reason decides:
  network not found (router off) -> AP only 30 s per ~2 min as with
  IotWebConf (7015); network there but the connection fails (wrong password,
  new router) or no SSID -> AP stays up with background STA attempts (7016).
  7010 is logged once per outage, 7011 when online again after it.

### Fixed in 1.6.0-t7 (existing since before 1.6.0)
- After a WiFi outage longer than 30 min the backend recovery (7000)
  disconnected WiFi right after it came back, because it counted from the
  last backend success hours ago; the first catch-up upload was aborted and
  repeated 2 min later. It now also counts from the WiFi return.

### Changed in 1.6.0-t6
- WiFi/AP log codes: 7010 AP opened, 7011 AP closed (online again), 7012
  first client joined the AP, 7013 last client left, 7014 STA attempt despite
  a joined client. Only state changes are logged.
- Background STA attempts pause at most 3 min (t4/t5: 10 min) while a client
  is joined: a phone that knows the AP joins it by itself and kept Z19
  offline for ~9 min after the router was back.

### Changed in 1.6.0-t5
- The long-term rollback (t1-t4: previous firmware after 12 h without
  backend within 7 days of an update, logs 6030-6033) is removed again.
  Some installations switch their WiFi off every night, so a long time
  without backend is not a sign of broken firmware. Robustness is ensured by
  testing all cases on the three test devices for several weeks instead.
  The 15-min post-update validation with rollback is unchanged; the OTA code
  is identical to 1.5.4 again. Leftover NVS keys `ota/lt_age`, `ota/lt_fail`
  on tes and tks are no longer read.

### Changed in 1.6.0-t4 (replaces t3, which was not distributed)
- The AP stays up as long as the device is offline. IotWebConf (and t1-t3)
  showed it for only 30 s per ~2 min cycle, too short to catch on site
  (Z19 with a wrong WiFi password). After the unchanged 90 s connect timeout
  the AP opens in AP+STA mode and the STA is retried in the background every
  60 s, each attempt limited to 20 s and then stopped (the core's
  auto-reconnect would otherwise keep retrying and make the AP hop channels).
  Attempts pause while a client is joined, at most 10 min. The AP goes off as
  soon as the STA is connected. After a router outage the device is back
  within ~1 min of the router (before: up to ~2 min).
- No captive portal any more (no DNS catch-all, no redirect of foreign host
  names): it worked badly on iOS. In AP mode the pages are at
  http://192.168.4.1/.

### Changed in 1.6.0-t2
- The import of a readable IotWebConf blob checks every text value. Found
  on the test device tes (nearly full NVS): a settings save under 1.5.4
  never reached the flash, and the blob on flash held an empty backend ID
  and garbage in the last field; 1.6.0-t1 imported that as is, got 403 and
  rolled back after 15 min (as designed). Now:
  - WiFi/backend settings that are garbage, or empty although required
    (e.g. the backend ID), are taken from a valid rescue copy (log 2014,
    `rescue=2`).
  - Other text values with control bytes or without terminator are not
    imported; the field keeps its previous/default value (log 2003).

### Added
- **Rescue copy in 1.6.0.** If the IotWebConf blob cannot be read on the first
  boot, the connection settings come from the 1.5.4 rescue copy (2010) instead
  of the defaults. The copy follows changes made under 1.6.0, so a rollback
  to 1.5.4 with a damaged blob still gets current values. The config backup
  header now covers every non-secret setting of the schema.
- **Thermometer-only mode** (`thermo_only`, group sensors): for devices
  without a meter, only a DS18B20 (tks). Each valid temperature reading
  refreshes the current value and its timestamp, the store accepts 1.8.0 = 0,
  a changed temperature counts as a change, the buffer always holds the
  temperature, and the telegram watchdog (3005/3007) is off. Ported from the
  `thermometer-only` branch, but as an explicit setting instead of being
  derived from the temperature sensor (that would have stored 1.8.0 = 0
  entries on meter devices with a sensor).

### Changed
- IotWebConf replaced completely. Settings live in Preferences, one NVS key
  per setting (namespaces `cfg`, `wifi`); adding/removing settings no longer
  needs a CONFIG_VERSION change that resets all values incl. WiFi.
- First boot imports the old IotWebConf blob read-only (log 2000; 2001 on
  re-import after a rollback/downgrade changed it; 2002 no blob). The blob is
  never written, so a rollback to an older firmware finds it intact.
- New `wifi_manager` reproduces the IotWebConf WiFi state machine (90 s STA
  timeout, AP, config pin). Since 1.6.0-t4 the AP stays up
  until the device is online again (see above).
- New `/config` page generated from the schema: range/length validation,
  HTML escaping, secrets (passwords, backend token) never sent to the browser.
- `cfg` reported to the backend is now the schema id `s1` instead of `2906`.

## [Unreleased]

No firmware change (the 1.5.4 binaries are unchanged); backend and build only.

### Backend
- **Stepping stones for updates.** `FW_STEPPING_STONES` in `config.php`
  (currently `1.5.4`): a device below a stone is offered the stone first,
  whatever version it is assigned, then the next stone or the assigned
  version. Assigning e.g. 1.6.5 to everyone takes a 1.4.6 device through
  1.5.4 automatically. See `FW_UPDATE.md`.
- An update is not offered if the image is larger than the app partition the
  device reports (`app=`, firmware >= 1.5.4).

### Build
- `scripts/check_image_size.py` fails the build (both targets) and deletes
  `firmware.bin` if it exceeds 1310720 bytes, the app slot of the old partition
  table that 11 of 13 field devices still have. Prints the headroom otherwise.

## [1.5.4] - 2026-12-06

Safety net ahead of 1.6.0: a device whose settings blob gets damaged can still
reach the backend, and the backend keeps a copy of every device's settings.

### Added
- **Rescue copy of the connection settings.** WiFi SSID/password, backend
  endpoint/ID/token, thing name and AP password are also kept as separate NVS
  keys in the namespace `rescue` (`src/config_rescue.cpp`, 16 NVS entries
  on the test device). The
  copy is written at boot and after every config save, but only when the
  IotWebConf blob reads back without error and the required fields (all but
  the WiFi password) are plausible, so defaults or garbage never replace a good
  copy. Only changed keys are written, and only while enough NVS stays free for
  a later rewrite of the blob (126 + 75 + 16 free entries). If at boot the blob
  is unreadable, all values from the copy are used; if it is readable, only the
  empty/garbled required fields are, so a deliberate later change is never
  turned back (RAM only; the blob is rewritten by the next normal save).
  New log codes: 2010 copy used, 2011 copy write failed, 2012 copy written,
  2013 copy not written because the NVS is too full.
  Background: on a test device a blob rewrite on a nearly full NVS left the
  blob partly unreadable and the backend ID empty.
- **Config backup on the backend.** Once after boot, after every config save
  and once a day, the meter call carries the non-secret settings as JSON in the
  `X-Cfg-Backup` header (percent-encoded JSON, not in the URL, so not in the
  access log). Passwords and the token are never sent (the backend only keeps
  the token's hash). No backup is sent after a rescue, from an unreadable blob
  or with implausible settings, so the backend's copy is never replaced by
  defaults. If a call carrying the backup is not acknowledged, the next call
  goes without it, so the backup can never block uploads or OTA offers. Keys use the 1.6.0 config-store names, so the
  remote config push planned for 1.6.0 can restore from it.
- Meter call parameters `rescue=<0 none|1 present|2 used at this boot>` and
  `app=<size of the running app partition>` (1310720 = old default partition
  table, 1966080 = min_spiffs since 1.2.5, which can only be flashed via USB).

### Backend
- `store_cfg_backup()` (config.php, called from index.php) stores the header
  in `clients.cfg_backup` / `cfg_backup_at` in its own statement; any error
  (e.g. migration not yet run) is only logged and never affects the meter
  upload. Migration: see `database_setup.md`.

## [1.5.3] - 2026-12-06

Diagnostic release ahead of 1.6.0 (replacement of IotWebConf). Replaces an
earlier, never released 1.5.3 test build (myStrom task) that ran on N41/TA7.

### Added
- Every meter-value call carries the NVS fill level as GET parameter
  `nvs=<used>,<free>,<total entries>,<namespaces>`, readable from the server's
  access log (the backend ignores it). 1.6.0 needs room next to the old
  IotWebConf blob; a test device with leftovers of other firmware had only
  ~100 usable entries left, which corrupted the blob when it was rewritten.

## [1.5.2] - 2026-12-05

Fixes 5 bugs found in a code review of 1.5.1's myStrom/telegram changes: a
use-after-free, an integer-underflow out-of-bounds read, a potential stack
buffer over-read, a torn-read race, and an unchecked partial write. All are
low-probability / admin- or edge-case-triggered, not anything seen in the
field.

### Fixed
- `MeterValue_init_Buffer()` freed and reallocated `MeterValueBuffer` without
  taking `Sema_MeterBuffer`. A config save that changes the buffer layout (via
  `Param_configSaved()`), or the `/MeterValue_init_Buffer` debug endpoint, could
  race a concurrent store or backend upload that was still reading/writing the
  old buffer — a use-after-free. The function now takes `Sema_MeterBuffer`
  around the delete/reallocate, so it waits for any in-flight store/upload
  instead of freeing the buffer under it.
- `getObisRow()` (telegram analysis debug page) computed its loop bound as
  `suffix - 12`; a short or malformed telegram (no CRC check in this codebase)
  could make `suffix - prefix < 12`, underflowing to a huge `size_t` and
  reading far past the telegram buffer. Now returns the "n/a" row immediately
  in that case.
- myStrom's HTTP status-line read (`readBytesUntil()`) does not null-terminate
  its buffer; a status line filling the whole 32-byte buffer with no `\r`
  (e.g. a misconfigured `mystrom_PV_IP` answering with something unexpected)
  left `status[]` without a terminator, and the following `strcmp()` could
  read past it. Now explicitly terminated at the actual bytes read.
- `PrevMeterValue` is written as a whole struct by the store (`loop()`, and on
  the dual-core target a different core than the telegram parsers) but was
  read field-by-field by the parsers' regression check (log `1208`) without a
  lock — the same torn-read risk `LastMeterValue` already has a lock for.
  Added the same `MeterValue_setPrev()`/`MeterValue_getPrev()` pattern and
  used it at the parsers' read sites.
- The log upload's `client.write()` ignored its return value, unlike the
  meter-value upload's `sendRange()`, which already retries in chunks and
  checks for a partial write. A partial write on a weak connection now fails
  the backend ack (CRC only covers what was actually sent) and the unmodified
  log buffer is retried next time, same as before — but it no longer silently
  claims to have sent bytes it didn't.

## [1.5.1] - 2026-12-05

Fixes a myStrom coverage regression (100 % under old, pre-1.4.1 firmware down to
~57 % on N41) and a related telegram-overflow issue, both caused by the myStrom read
blocking the main loop on the single-core ESP32-C3. Rolls up the 1.5.1–1.5.4
field-test builds into one release.

### Added
- WiFi RSSI is reported to the backend: the meter-value and log calls now carry
  `&RSSI=<dBm>` next to `&IP=`. **Backend:** `config.php` stores it in a new
  `clients.rssi` column (`ALTER TABLE clients ADD COLUMN rssi SMALLINT NULL` — see
  `database_setup.md`); older firmware that omits it leaves the column unchanged.

### Changed
- myStrom read moved into its own FreeRTOS task (`mystromTask`), triggered once per
  store (TAF14/TAF7 cadence). A socket read waiting for data is I/O-wait and yields
  the CPU, so even on the single-core ESP32-C3 a long read blocks only that task, not
  `loop()`/`telegramTask`. The timeout is raised to 30 s to catch a very slow-answering
  socket (field data: the myStrom answers in <0.3 s or ran into the whole short
  timeout), without the loop-blocking that forced the short timeout. The store now
  **defers** committing a reading until the task has resolved the value (fresh value,
  or a gap on any failure), so a reading is never uploaded while its myStrom read is
  still in flight; the **timestamp still comes from the SML telegram** (the myStrom
  value may be slightly older). `myStrom_get_Meter_value()` is replaced by the
  request/apply/reset interface in `sensors.h`. No NVS/RTC/buffer-layout change.
- myStrom `5003`/`5005` ("slow": no response / truncated headers within the timeout)
  are logged with `Log_AddWithoutTransmit()` instead of `Log_Add()`, so they no
  longer force an immediate log upload. On a slow myStrom these recur almost every
  store; on the single-core ESP32-C3 the forced TLS upload after each one starved the
  next read, producing more slow failures — a self-reinforcing log/upload storm (seen
  on N41: ~118k log entries in 12 days). The entries are still recorded and travel
  with the next routine upload, so nothing is lost.

### Fixed
- TAF14 readings drifted off the whole-minute grid (interval crept to ~61 s) once the
  myStrom read became asynchronous: the store waited ~1 s (the `handle_MeterValue_store`
  throttle) for the deferred value and anchored the cadence to that later commit pass,
  so each cycle shifted. Now the cadence is anchored to when the TAF14 trigger fired
  (`taf14_trigger_ms`), and while a store is deferred the throttle is bypassed so it
  commits as soon as the value is ready — readings stay on the grid. (This restores the
  "measured from the start of the store attempt" property from 1.4.7.)
- `telegramTask` priority raised from 0 (lowest) to 2 (equal to the backend upload
  tasks). On the single-core ESP32-C3 a multi-second TLS upload starved the priority-0
  telegramTask, so telegrams piled up in the UART and were read as one >1024 B blob
  (`3001` overflow). At equal priority the scheduler round-robins per tick, so
  telegramTask keeps draining the UART while an upload runs.
- SML telegrams are now parsed as soon as a **complete frame** is in the buffer (start
  escape `1b1b1b1b 01010101` … end escape `1b1b1b1b 1a` + 3 trailing bytes), not only
  after the 30 ms inter-telegram gap. Piled-up telegrams are consumed one frame at a
  time instead of accumulating into a `3001` overflow. No CRC check (the trailing bytes
  only confirm the frame arrived); the 30 ms timeout stays as the fallback and the only
  trigger for IEC 62056-21. UART RX buffer raised from the 256 B default to 2 KB so a
  brief telegramTask stall does not lose bytes at the driver level.
- `handle_MeterValue_store()`'s 1 Hz throttle could stay bypassed indefinitely: the
  deferred-myStrom flag was only cleared on a successful commit, so a store rejected
  for an unrelated reason after myStrom had already resolved (most commonly TAF14's
  "unchanged for < 15 min" suppression) left it set, turning `handle_MeterValue_store`
  into a busy-loop running on every `loop()` pass instead of once per second until a
  value actually changed. The flag is now cleared whenever myStrom isn't the reason
  for the rejection, not only on commit.
- A frame-complete SML parse (the pile-up fix above) unconditionally reset the whole
  receive buffer, discarding any already-buffered start of a second, back-to-back
  telegram instead of keeping it for the next pass — defeating part of the point of
  parsing on frame-complete rather than only on the gap timeout. `SML_frameComplete()`
  now reports the frame's end offset so the leftover bytes are shifted to the front
  and kept instead of wiped.
- myStrom's "no WiFi yet" case (e.g. the boot window before the connection is up) was
  counted as a failed read, showing "failed" in the status UI instead of "not
  requested" during that window. Restored: that case is skipped without counting as
  a failure.

Validated in the field on N41 and TA7: myStrom coverage back to ~100 %, `3001`
overflow eliminated.

## [1.5.0] - 2026-12-03

First release that turns the former test-only PIN tool into a real, self-service
feature (hence the minor bump). Rolls up all the brute-force/Brute Patience
development builds and includes the 1.4.8 backend power-check fixes.

### Changed
- **"PIN brute force" renamed to "Brute Patience"** throughout — files (`pin_bruteforce.{h,cpp}`, `pin_bruteforce_config.h` → `brute_patience.{h,cpp}`, `brute_patience_config.h`), symbols (`PinBrute_*`/`PINBRUTE_*` → `BrutePatience_*`/`BRUTEPAT_*`), the web route (`/pinBrute*` → `/brutePatience*`) and all UI text. The name makes clear this is a slow, patient, legitimate recovery of the operator's *own* PIN (a full sweep takes many hours), not an attack.
- The sweep now starts **ascending from 0000** by default (`BRUTEPAT_AUTOSTART_START` 5000 → 0) and runs **five complete passes** before "exhausted" (`BRUTEPAT_EXTRA_PASSES` 2 → 4).
- The NVS checkpoint is written **every 100 attempts** instead of every 10, to spare the flash over the long multi-pass run.
- The per-telegram read window after a PIN was raised from **6 s to 10 s** (`BRUTEPAT_READWINDOW_MS`), giving a slow meter more time to send the telegram that proves the result before the attempt is treated as "silent / locked".
- NVS namespace bumped (`pinbrute3` → `brutepat1`) so devices start the fresh 0000 sweep instead of resuming an older one.

### Added
- **Gated auto-start.** The sweep now auto-starts on boot **only when the attached meter looks like a locked Iskra meter** — a telegram has been read, the extended data set is still PIN-locked (only whole-kWh 1.8.0, no momentary power) and the manufacturer code is `ISK` (`BRUTEPAT_REQUIRE_MFR`). An already-unlocked meter, or a meter of another make, is left untouched (logged as code 9005). This is what lets the firmware ship widely without poking meters that don't need it.
- **Manual PIN entry** in the web UI (`/brutePatienceTry?pin=NNNN`): a single operator-entered PIN is typed up to `BRUTEPAT_MANUAL_TRIES` (**2**) times, stopping as soon as it unlocks the meter. If a sweep is running it is briefly interrupted for the manual attempt and then continues from its unchanged position. The UI shows a live countdown for the attempt.
- **Pause / resume.** A running sweep can be **paused** (`/brutePatiencePause`, state `paused`, logged as code 9007) instead of only stopped; pausing keeps its position (the NVS checkpoint), and it is resumed by starting from a PIN — the field is prefilled with the last tried PIN − 1 and can be edited. A paused sweep also resumes from its checkpoint after a restart.
- **Authenticated, stored run logging** via the normal `Log_Add()` pipeline (new codes **9000** started, **9001** pass finished, **9002** exhausted, **9003** stopped, **9004** manual attempt, **9005** auto-start skipped, **9006** resumed, **9007** paused, **9008** unlocked on the first telegram after the PIN, **9009** unlocked only on the second/lagging telegram). Codes 9008/9009 make it visible whether the two-telegram read window is actually needed in the field. The found PIN is additionally encoded as **90000 + PIN** (90000..99999) so it is stored in `device_logs` and can be read back remotely from Grafana — unlike the `log.php` live trace, which is unauthenticated and may be answered with 403 (stored nowhere). `grafana/dashboards/log_query` knows the new codes.
- A **redesigned status page** (`/brutePatience`) in the start-page style: a coloured status hero with a status icon (a rotating ⟳ while sweeping, ⏳ while checking a manual PIN, ✅ found / meter unlocked, ⏸ paused/ready), the controls at the top (manual PIN test, start / pause / resume), the number of **tested PINs**, the current **pass (x / 5)** and an **estimated time remaining (hours) for the current pass**. On an unlocked meter the controls are hidden (nothing to do). The start-page PIN/INF tile also reflects a running sweep and offers the manual PIN test.
- A **meter-compatibility banner** on `/brutePatience`: once a telegram has been read it shows **green** ("Iskra-Zähler erkannt – kompatibel") for a matching Iskra meter, and a **red warning** otherwise ("Kein Iskra-Zähler erkannt … Nutzung nicht empfohlen"), making clear the feature is meant for Iskra meters. The status JSON gained `iskra` and `haveTel` flags for this.

### Backend
- The device now reports its **full local IPv4** (e.g. `192.168.0.3`) in the `IP` parameter instead of only the last octet. The firmware no longer keeps a shared `IPlastOctet`/`deviceIP` global; the backend client builds the address from `WiFi.localIP()` where it sends it. `config.php` stores the full address in a new `clients.ip_address` column and keeps `ip_last_octet` populated (derived from the IP) so the Grafana "Konfig Troubleshooting" panel and devices still on older firmware keep working unchanged. Requires the migration `ALTER TABLE clients ADD COLUMN ip_address VARCHAR(15) NULL AFTER ip_last_octet;` (see `database_setup.md`).

## [1.4.8] - 2026-12-03

### Fixed
- **Backend:** `index.php` converted the raw kWh values of TA0, TE0 and TA1 to 0.1 Wh only below a limit just above their meter readings (25,000 / 5,000 / 4,500). TA0 passed 25,000 kWh on 2026-11-14; from then on its values were stored unconverted and rejected as `meter_rollback`. The limit is now 1,000,000 for all three: below that a value can only be raw kWh (in 0.1 Wh it would be a meter below 100 kWh).
- **Backend:** `index.php` rejected entries of meters without PIN as `power_out_of_range` when the counter stepped by 1 kWh one minute after the previous entry (60 kW), together with their myStrom and temperature values. Such meters only show whole kWh; with a myStrom value the entries are not identical and are stored every minute. The power check now computes the average power since the meter value last changed (looked up within the last 200 rows) instead of since the last entry. With PIN the counter changes almost every entry, so nothing changes there.
- **Grafana:** the power panels of "Messwerte im Detail" and "Messwerte im Detail mit Einspeisung" (power, min/max, last power, load, feed-in) showed 0 W and spikes of up to 60 kW for meters without PIN. They now compute the power from one change of the counter to the next, i.e. the average between two kWh steps. Mixed series (first without, then with PIN) need no special handling. Without PIN the curve ends at the last kWh step. "Messwerte im Detail mit Einspeisung" is now in the repository too.

## [1.4.7] - 2026-11-22

### Added
- Log codes for myStrom requests that failed without a log entry: `5003` no response within the timeout, `5004` HTTP status other than `200 OK`, `5005` end of the response headers not found. Like `5000`, each is logged once per failed attempt, so at most once per pause (see Fixed). `grafana/dashboards/log_query` knows the new codes.
- myStrom tile on the start page (only with "myStrom PV" enabled): not requested yet / connected with the current power (`power` from `/report`, signed, display only) and the age of the last request / not reachable. It shows the result of the last request, which runs with the meter value stores; the page never triggers one. `/showLastMeterValue` gets `mystrom_state`, `mystrom_power` and `mystrom_ago_min` for it (only with myStrom enabled).

### Changed
- myStrom `energy_since_boot` is stored signed and in 0.1 Wh (Ws / 360) instead of Ws, and sent with the new field token `solar01` instead of `solar`. As Ws it overflowed `int` at ~596 kWh (ArduinoJson then returned 0); in 0.1 Wh the limit is ~214 MWh. The counter can run backwards (e.g. a battery that charges and discharges); negative values were stored as `uint32_t` and arrived as ~4.29 billion. The buffer layout is unchanged (4 bytes). `solar` in `/showLastMeterValue` and the myStrom column in `/showMeterValues` are now in 0.1 Wh too. **Backend:** `index.php` must be updated before this firmware is rolled out (it does not know `solar01` and would misread all fields after it). It converts `solar01` back to Ws, so `meter_value_PV` keeps its unit, and now also reads the old `solar` field signed; for older firmware nothing else changes.

### Fixed
- An unreachable myStrom made the device hard to reach: every store attempt connected to the myStrom synchronously in `loop()` and blocked it, and with it the web interface, for up to the 3 s timeout. This happened once a minute, and on every pass while a refused store was retried, because the request ran before the checks that refuse a store (no 1.8.0 value `1200`, time not synced `1027`). The request now only runs once those checks have passed (still before the unchanged check, which compares solar too), and after a failed request myStrom is skipped for a while: for 55 s if it accepted the connection but answered too slowly (`5003`, `5005`; it is alive, and with TAF14 = 60 s the next store retries), for 5 min otherwise (e.g. `5000`, no connection). The pause runs from the start of the failed attempt. The timeout is 5 s instead of 3 s: on TA7 the myStrom answered many requests only after 3 s, and with these changes the share of values with a myStrom reading rose from ~20 % to ~45-70 %. An unreachable myStrom thus blocks `loop()` for at most ~5 s every 5 min, a slow one at most once per minute, and `5000` is logged at most every 5 min instead of every minute.
- A failed myStrom request stored `solar = 0`, so `energy_since_boot` dropped to 0 in the backend. Whenever no value could be read, solar and temperature are now stored as "no value" (`METER_VALUE_NONE` = `INT32_MIN`, `0x80000000` on the wire) and the backend stores NULL, so the readings get a gap instead of a 0 or a stale value. This applies to a failed myStrom request, the pause after it, a store without WiFi, before the first reading, to solar with myStrom disabled, to a DS18B20 sensor error (-127 degC; it kept the last reading before) to temperature without any sensor (was 0) and to `temperature` / `solar` fetched with "Get Meter Value from other SMGWLite Client" when the other device has no value (`null`, was read as 0). The buffer layout is unchanged. `/` and `/showMeterValues` show `-`, `/showLastMeterValue` sends `null`. **Backend:** `index.php` maps `0x80000000` in `temp` / `solar01` to NULL, and now also stores a missing `temp` field as NULL instead of 0 (`temperature` is `DEFAULT NULL`).
- After a telegram buffer overflow (`3001`) the bytes up to the next pause were parsed as a new telegram. The buffer was reset mid-telegram, so they were only a fragment and always failed with `3006`. They are now dropped until the next pause (30 ms), so `3006` no longer follows `3001`. The overflow typically happens when several telegrams pile up in the UART buffer while `telegramTask` does not run (e.g. during a backend TLS call on the single-core ESP32-C3) and are then read without a pause in between. `3001` is still logged and still triggers a log upload.
- A slow myStrom request shifted the TAF14 cycle: the interval was measured from the end of the store, so a request that ran into the 3 s timeout moved the next store from 60 s to 63 s. It is now measured from the start of the store attempt.
- myStrom is no longer requested without WiFi. The boot snapshot is stored before the WiFi connection is up, so its request always failed, logged `5000` and paused myStrom for 5 min after every boot.

## [1.4.6] - 2026-10-18

### Removed
- The `/setOffline` endpoint. It only set `wifi_connected = false`, which `handle_check_wifi_connection()` reverted within 500 ms (logging 1008), so it had no lasting effect; it was not linked anywhere. To simulate a device without WiFi use the "Set Device offline (Pretend no Wifi)" checkbox under "Debug Helpers".

### Fixed
- Devices whose stagger delay (`staticDelay`, derived from the MAC, shown as `SMGWLite-<n>` in the AP name) is 59 never started the regular backend call: the check required the second of the minute to be *greater* than the delay. They only called after boot and after failed calls, i.e. every ~30 min after `handle_backend_recovery()` had reconnected WiFi (log 7000). The check is now `>=`.
- `fw_backend_test()` (post-update validation, "Check Remote FW Update") busy-looped without a delay while waiting for the response body. On the single-core ESP32-C3 `loop()` (priority 3) then starved `telegramTask` and the upload tasks until the body arrived. It now yields 10 ms per empty poll.
- The WiFi setup (`/wifiSetup`) accepted passwords longer than 32 characters: the connection test used the full password and succeeded, but IotWebConf stores at most 32 characters, so the device saved a truncated password and could not reconnect after the next restart. Such passwords are now rejected with an error page before the connection attempt.

## [1.4.5] - 2026-10-10

### Code structure
- `main.cpp` split into modules, code moved unchanged (no behaviour change): `webserver_pages.cpp` (`/`, `/sysinfo`), `telegram.cpp` (telegramTask, SML/IEC parsers, remote debug fetch, telegram watchdog), `backend_client.cpp` (meter value and log upload tasks), `meter_store.cpp` (storing values, TAF7/TAF14 triggers), `webserver_backend.cpp` (certificate upload, backend connection test), `supervisor.cpp` (WiFi supervision, backend recovery, supervisor task), `sensors.cpp` (DS18B20, myStrom). `main.cpp` keeps the globals, IotWebConf parameters (order unchanged), `setup()`, `loop()` and OTA.

### Removed
- Dynamic TAF (`handle_dynTaf()`, disabled behind `#if 0`) and its three `tafdyn_*` parameters. They were never registered with IotWebConf, so the stored config layout is unchanged (`CONFIG_VERSION` stays `2906`). Log code `1018` keeps its text for old logs.
- The parked TAF7 timestamp flooring (`#if 0` in `MeterValue_store()`, since 1.3.5). Stored values keep the real telegram time, as before.
- Duplicate `CONFIG_PIN` / `STATUS_PIN` / `LED_BUILTIN` defines in `main.cpp`; they are defined once in `app_globals.h` (same values).
- Unused libraries `NTPClient`, `ESPAsyncWebServer` and `AsyncTCP` from `lib_deps` (time sync uses `configTime()`, the web server is the synchronous `WebServer`), and the `NTPClient.h` / `WiFiUdp.h` includes.
- Unused global variables `last_wifi_retry`, `last_meter_value_trigger`, `timestamp_telegram` (only written) and `wifi_reconnection_time` (only read in a commented-out condition of `handle_call_backend()`, removed as well).
- Unused function `Time_isNtpSynced()` (last caller removed in 1.4.0). No unused macros were found.

### Changed
- The log upload no longer sends `token=header` in the URL. It was a switch from the move of the token into the `X-Auth-Token` header (March 2026); the backend reads only the header since then.
- `telegramTask` stack raised from 2048 to 3072 bytes. On an esp32-nodemcu parsing SML telegrams only ~700 bytes were left (Xtensa needs more stack than the RISC-V ESP32-C3 for the same code). Costs 1 KB heap; the lowest free heap seen on an ESP32-C3 in the field was ~104 KB.

### Fixed
- "Get Meter Value from other SMGWLite Client" (debug mode) now also takes over the 2.8.0 value of the other device; before, it was always stored as `0`.
- The meter model (`meter_model`, sent as `model=` with the log upload) was written by two tasks: the parsers in `telegramTask` and the telegram pages of the web server. Only the parsers set it now, and they build it locally and assign it once, so other tasks never read a string that is being built.
- On the dual-core ESP32 (esp32-nodemcu) a stored value or `/showLastMeterValue` could mix fields of two consecutive telegrams (e.g. the new 1.8.0 with the previous timestamp): the parsers replace `LastMeterValue` with a struct copy that is not atomic across cores. Parsers and the remote debug mode now write it, and the store and `/showLastMeterValue` copy it, under a spinlock (`MeterValue_setLast()` / `MeterValue_getLast()`). The ESP32-C3 has one core and was not affected.
- The web handlers that restart the meter UART (`/setSerialConfig`, `/flash`, `/flashlong`) called `mySerial.end()`/`begin()` while `telegramTask` might be reading from it. A new mutex `Sema_Serial` is held by `telegramTask` while it reads (or runs the serial scan) and by these handlers while the UART is off, so the driver is never removed mid-read. Tested on an esp32-nodemcu with a meter attached: 30 `/setSerialConfig` calls in a row, no restart, telegrams continued.
- The WiFi setup page (`POST /wifiSetup`) inserted the selected SSID into the HTML unescaped. A network in range named e.g. `<svg onload=fetch('/restart')>` ran its script in the browser once a user picked it. The SSID is now HTML-escaped there (the scan list already escaped it).
- Backend: `credentials.php.TEMPLATE` reported a failed database connection with `mysqli_error()`, which needs a connection and is a fatal error on PHP 8.0; now `mysqli_connect_error()`. From PHP 8.1 on `mysqli_connect()` throws before that, so existing `credentials.php` files need no change.

## [1.4.4] - 2026-10-08

### Changed
- `1200` (store refused: meter value `<= 0`) is logged at most every 30 min, like `3005`/`3007`. Without a 1.8.0 value the store is retried with every trigger, so a device without a valid meter value (e.g. no meter connected) logged it several times a minute: the log ring filled with it and, since 1.4.2 uploads the log after every non-routine entry, the log went out with every backend call. It still reaches the backend; a valid value restarts the 30-min cycle, so a new occurrence is logged right away.
- Backend: `fw_fetch.php` reports why writing a release failed (e.g. `cannot write smartmeterlite_v1.4.3_esp32c3.bin.tmp: Failed to open stream: Permission denied`) instead of only `writing v1.4.3/esp32c3 failed`.

## [1.4.3] - 2026-10-08

### Added
- Backend: `fw_fetch.php?version=<version>&key=<key>` fetches a release from GitHub into `fw_releases/` &ndash; the manifests from the tag `v<version>`, the binaries from the release &ndash; and writes the binary and `manifest.json` per build target only if size and SHA-256 match. Nothing is fetched until the script is called; it is disabled unless `credentials.php` sets `$_fw_fetch_key` (new in `credentials.php.TEMPLATE`). An existing, different release is only replaced with `&replace=1`. See `backend/FW_UPDATE.md`.

### Fixed
- A firmware pulled from the backend that crashed or hung before its post-update validation was never rolled back: the Arduino core confirmed every new image before `setup()`, and the validation only ran after the first WiFi connect, so such a firmware ended in a restart loop that needed a serial flash. The image now stays unconfirmed (`PENDING_VERIFY`, `verifyRollbackLater()`) until the validation succeeds; if the device restarts before that (crash, watchdog, self-recovery restart, power loss), the bootloader boots the previous firmware, which logs `6028`. Images uploaded via espota or `/update` are confirmed at boot as before. Tested on an ESP32-C3 with a build that aborts in `setup()`: one crash, then the previous firmware ran again.
- A single failed validation attempt rolled back a working firmware and blocked its version for good, e.g. if the router or the backend was briefly unavailable right after the restart. The validation is now retried once per minute (`6027`) and the firmware is only rolled back (`6011`) if it hasn't succeeded within 15 min after boot &ndash; also if WiFi never connects in that time. Meter value and log uploads keep running meanwhile; no other update is started until the validation is done (`6029`), and the "Check Remote FW Update" page says so instead of offering an install.
- The version of a pulled update is now written to `bad_ver` before the restart and removed once it is validated, so a version rolled back by the bootloader is blocked as well (`6025` when it is offered again); a higher version is installed normally. No new NVS keys. An older blocked version is replaced by this and may be installed automatically once more. This is done by the firmware that installs the update, so for the update from 1.4.2 or older to 1.4.3 the rollback works, but 1.4.3 is not blocked afterwards and would be installed again.
- The NVS flags for the validation are now written right after flashing, before the log upload; a restart during that upload booted the new firmware without validation.

## [1.4.2] - 2026-10-04

### Changed
- The log is now uploaded whenever a non-routine entry was logged. `Log_AddEntry()` is replaced by two functions: `Log_Add()`, the normal call, writes the entry and marks the log for upload (`b_send_log_to_backend`); `Log_AddWithoutTransmit()` only writes it and is used at the call sites of routine entries that occur in every cycle (backend call, TAF triggers, store, log upload, time sync, protocol detection, OTA check without result, value count). The log then goes out with the next backend call, i.e. within one interval (usually 2 min). Before, the log was only uploaded after a WiFi (re)connect, a failed log upload, OTA events or `3005`/`3007` &ndash; with the ring buffer covering only ~1 h of normal operation, events like a full meter value buffer, backend failures (`4000`&ndash;`4005`), meter rollbacks, OTA download errors or myStrom errors were usually overwritten before they reached the backend. New log calls are reported by default, since `Log_Add()` is the normal call.
- Regular log uploads only carry the entries written since the last acknowledged upload (oldest first) instead of the whole 200-entry ring, so a device with a persistent error sends a few entries per backend call instead of 2.4 KB. The ring on the device is not cleared &ndash; `/showLogBuffer` and `/sysinfo` still show all entries; only a counter of the acknowledged position is kept (RAM, reset on reboot like the ring). `/sendLog_Task` and `/sendboth_Task` still upload the whole ring. `log.php` needs no change (it restores the order via the lowest uptime, which keeps a chronological subset in order; duplicates are ignored by the unique key).
- `3005`/`3007` (meter silent for 5 min) no longer have their own immediate log upload (`b_send_log_urgent`); like any non-routine code they go out with the next backend call. They are still logged every 30 min while the meter stays silent.
- The number of values to transmit is logged as `100000` + n instead of n: with more than 999 values in the buffer (e.g. after ~16 h without backend) the bare number collided with status codes (1024 showed as "Boot snapshot triggered"). Dashboards understand both ranges.

### Fixed
- A log entry written while a log upload was running could be dropped from the next upload: the upload cleared the pending flag again after success. It is now only cleared right before the buffer is copied &ndash; and no longer when the upload task is skipped because of an OTA update.
- A failed allocation of the log upload buffer is logged (`1002`), so the log stays marked for upload.

## [1.4.1] - 2026-10-04

### Added
- Self-recovery restart: a new supervisor task (priority above `loop()`, so a busy-looping `loop()` can't starve it on the single-core ESP32-C3) restarts the device if `loop()` has not started a new pass for 10 min (`1120`) or a meter value / log upload task has held `Sema_Backend` for 10 min (`1121`/`1122`; timed from taking the semaphore, so waiting for another holder doesn't count). A hung upload task holds `Sema_Backend`, so the device would never call the backend again. All regular blocking is bounded well below 10 min (worst case ~7 min for an OTA pull, ~4 min for a meter upload on a nearly dead link), see the comment at `supervisorTask()`. K12 went silent like this after a normal, acknowledged call without restarting (cause unknown); such a device now recovers by itself. The cause is kept in NVS across the restart and logged on boot (not in RTC_NOINIT memory, see Fixed).
- The reset reason is logged at every boot as `1100` + `esp_reset_reason()` (e.g. `1101` power on, `1104` panic, `1106` task watchdog, `1109` brownout), so it reaches the backend with the first log upload instead of only being shown on `/sysinfo`.
- If no backend call has been acknowledged for 30 min while WiFi reports connected, WiFi is disconnected and IotWebConf reconnects (log `7000`, repeated while the backend stays unreachable). With a backend interval of 13 min or more the limit is two intervals + 5 min instead, so a regular gap between calls never triggers it. Unlike a restart this keeps the RAM buffer, so a backend outage costs no data.

### Fixed
- `index.php` rejects entries with a timestamp more than 10 min in the future (`future_timestamp`). A device with a wrong clock (e.g. garbage system time after a software reset) would otherwise store an entry far in the future, which then becomes the reference for all later entries &ndash; every correct value afterwards was rejected as `older_than_db_prev`. Seen during development of this version: a first draft kept the restart cause in two `RTC_NOINIT_ATTR` variables, which shifted the IDF's own RTC_NOINIT variables that carry the system time across a software reset (`s_esp_rtc_time_us`, `s_rtc_last_ticks`). After an OTA update to a firmware with a different RTC_NOINIT layout the clock read 2055 and the boot snapshot was uploaded with that timestamp. The restart cause is therefore kept in NVS; firmware must not add `RTC_NOINIT_ATTR` variables.
- myStrom fetch blocked `loop()` for up to ~17 min if the myStrom was unreachable or didn't answer: `WiFiClient::setTimeout()` takes seconds, so `setTimeout(1000)` meant 1000 s for the connect and every read. Now 3 s (the debug fetch from another device: 2 s).
- TLS handshakes could take up to 120 s (framework default) for the meter upload, the OTA pull and the connection test page; now 30 s, 30 s and 10 s (the log upload already used 10 s).
- The OTA download had no overall limit &ndash; its 30 s timeout restarts with every received byte, so a trickling download could block `loop()` indefinitely. It is now aborted after 4 min (`6026`, retried after 1 h like any failed download).

## [1.4.0] - 2026-10-02

### Added
- Central firmware assignment: the backend reads the version each device should run from `fw_targets.php` (a `default` for all devices plus per-device entries, `null` exempts a device) next to `config.php`, outside the web root. Every meter value call now reports `fw` and `hw` (build target `esp32c3` / `esp32-nodemcu`, from the IDF target); if the assigned version differs &ndash; newer or older &ndash; the response contains `fw_update` (version, sha256, size) from `fw_releases/v<version>/<hw>/manifest.json`. The device downloads the binary from the new authenticated `fw_download.php` (X-Auth-Token) and flashes it as before (SHA-256 check, post-update validation, rollback). See `backend/FW_UPDATE.md`.
- A version that fails its post-update validation and is rolled back is stored in NVS (`ota`/`bad_ver`) and never installed automatically again (new log code `6025`), so the device can't loop flash &rarr; rollback. It can still be installed from the "Check Remote FW Update" page, which now shows the version assigned in the backend. A failed download is retried after 1 h at the earliest.
- New log codes `4004`/`4005` (HTTP 200 without valid acknowledgement), `6023`/`6024` (download connection failed / non-200).

### Changed
- Uploads only count as successful if the backend acknowledges exactly the sent payload: `index.php` and `log.php` answer with `bytes` and `crc32` (PHP `hash('crc32b')`) of the received body, and the device compares both with what it sent. Before, any HTTP 200 cleared the meter value buffer &ndash; a misconfigured server answering 200 without running the backend made devices drop their data. The response body is now read up to `Content-Length` instead of line by line, and the buffer is cleared only after the body was checked.
- `index.php` stores each batch in one transaction; on a database error it rolls back and answers 500 without acknowledgement, so the device resends. `log.php` also answers 500 if an insert fails. Before, database errors were ignored and still answered with 200.
- `backend_test` answers `{"ok":true,"id":...}` (plus `fw_update`); the "Test Backend Connection" page and the post-update validation require this body instead of just HTTP 200 (the connection test even accepted any response containing "200").
- The backend is now called in every interval even without stored values (empty payload), so a device that receives no telegrams still gets firmware updates and shows up in `clients.last_reading`.

### Removed
- Per-device manifest `fwupdate/<ID>/manifest.json`, the `ota_check` hint and the 24 h fallback check are no longer used by the firmware. The backend keeps serving them for devices up to 1.3.12 (log codes `6001`, `6012`, `6015` only occur there).

## [1.3.12] - 2026-10-01

### Fixed
- Since 1.3.10 there was no TAF7 value at the mark: TAF14 runs on its own seconds interval and drifts to a fixed second (e.g. `:55`), so the "TAF7 fulfilled by TAF14" rule (`1030`, &plusmn;10 s) always applied and the only reading near the mark was the TAF14 one 5 s before it. TAF7 now always stores its own value at the TAF7 mark again, also when the counters haven't changed since the last stored value (only a frozen reading &ndash; no new telegram since &ndash; is still refused and its trigger dropped). Log code `1030` is gone.
- A TAF14 reading stored less than 10 s before the TAF7 value at the mark (by telegram timestamp) is removed again (log `1025`), so the TAF7 mark isn't preceded by a near-duplicate. Unlike the removal logic dropped in 1.3.10, it runs only after the TAF7 store succeeded &ndash; at most once per TAF7 mark, never on a retry &ndash; and only removes the slot if it still holds exactly that TAF14 entry (not after an upload cleared the buffer). It only applies to TAF7 mark stores, not to the boot snapshot or a manual TAF6 store.
- The first value after a reboot (boot snapshot) still had temperature `0` despite the 1.3.11 fix: the parser carries the previous `LastMeterValue.temperature` (still 0) into the first reading and only sets the sensor value after the first-telegram diagnostics, while `loop()` on the other core already stores the boot snapshot as soon as `startup_print_done` is set. `setup()` now also seeds `LastMeterValue.temperature` with the initial sensor reading.

## [1.3.11] - 2026-10-01

### Fixed
- After a reboot the first meter values were stored with temperature `0`: `current_temperature` started at 0 and the DS18B20 was only read later from `loop()`, while telegrams were already being parsed. The sensor is now read once (blocking, ~750 ms) in `setup()` when the temperature sensor is enabled. This also avoids the sensor's 85&nbsp;&deg;C power-on value, which the first read in `handle_temperature()` could return because it happened without a prior `requestTemperatures()`.

## [1.3.10] - 2026-09-28

### Fixed
- Data gaps of up to ~10 minutes around TAF7 marks: the "remove recent non-override entry" logic re-enabled in 1.3.5 removed one more TAF14 entry on every retry of a TAF7 store. When a TAF14 reading with the same counter value had just been stored (low consumption), the TAF7 store was refused by the 1-min cooldown (`1201`) and retried every second, and each retry cleared the next older TAF14 slot (`meter_value_NON_override_i++`) &ndash; observed as 9 consecutive `1025`/`1201` pairs wiping the previous 9 TAF14 values.
- A TAF14 reading taken exactly at the TAF7 mark was deleted and replaced by a TAF7 reading 2&ndash;3 s later. The removal logic is gone entirely (`MeterValue_ClearSlot()` removed). Instead TAF7 is considered fulfilled and stores nothing (new log code `1030`) when the last stored value is a TAF14 reading whose telegram timestamp is within &plusmn;10 s of the TAF7 mark. Otherwise TAF7 stores its own value immediately &ndash; unless the counters (1.8.0, 2.8.0, solar, with myStrom fetched fresh) haven't changed since the last stored value, see next entry.
- TAF7 values could land up to a minute after their TAF7 mark, and the same value could be stored twice with different timestamps: override stores (TAF7, boot snapshot, manual TAF6) with an unchanged value were refused for 1 min, retried every second and then stored late as a duplicate. An override store with an unchanged value is now never stored and its trigger is dropped instead of retried. TAF14 keeps storing an unchanged value again after 15 min as an "alive" heartbeat.

## [1.3.9] - 2026-09-27

### Fixed
- `/showLogBuffer` returned HTTP 200 with an empty body once the log ring buffer was full (it fills in ~1 h of normal operation: ~7 entries per 2 min) and the heap had fragmented. The page was built as one ~28 KB `String` and copied twice on return, needing several such blocks at once; when an allocation fails, the Arduino `String` silently empties itself. The page is now streamed row by row (chunked, like `/showMeterValues`). `Log_BufferToString()` is reduced to the short table excerpt used by `/sysinfo`; rows come from the new `Log_EntryRowByAge()`.

## [1.3.8] - 2026-09-27

### Fixed
- Meter values were stored with 1970 timestamps until the first NTP sync (e.g. after a power outage when the ESP boots faster than the router, or while the internet stays down). The backend rejects them as `older_than_db_prev`, and for a device without DB history they were inserted as 1970 rows. TAF7/TAF14 triggers now only fire once the system time is plausible (new `Time_isSynced()` in `time_utils`), and `MeterValue_store()` additionally refuses a reading whose telegram timestamp predates the sync (trigger stays set, the next telegram is stored). The boot snapshot takes the first value after the sync. A software reset (OTA, restart) keeps the system time, so it is unaffected.
- The first backend call after boot fired immediately instead of "as soon as NTP is ready" as the comment claimed &ndash; the condition `Time_getEpochTime() > 0` was always true. It now waits for `Time_isSynced()`.
- Home page live update computed the telegram age with the browser clock (`Date.now()`) against the device timestamp &ndash; while the device was not time-synced (1970) or whenever the two clocks differed by more than 30s, the status flipped between "PIN eingegeben" (server-rendered) and "Kein Telegramm empfangen" / "Empfange Bytes, kann Telegramm nicht lesen" (script). `/showLastMeterValue` now returns `age_s` computed with the device clock, and the page uses it.

### Changed
- Time sync is more robust, since meter values now depend on it: the three NTP servers now come from three different operators (`ptbtime1.ptb.de`, `de.pool.ntp.org`, `time.cloudflare.com`) instead of all from PTB, and if NTP never succeeds (e.g. UDP/123 blocked) the time is taken from the `Date:` header of the backend's HTTPS response (log and meter-value uploads) &ndash; only while NTP is not synced and only on a deviation of more than 2 s. TLS works without a valid time (`MBEDTLS_HAVE_TIME_DATE` is off in the Arduino SDK), so the log upload right after WiFi connect can deliver the time. SNTP setup moved to `Time_begin()` in `time_utils`.

### Added
- Home page shows a "Warte auf Zeitsynchronisation" status card while the system time is not synced; `/showLastMeterValue` gained a `time_synced` field and the page reloads when it flips.
- Ring-log codes `1027` ("Store skipped: system time not synced"), `1028` ("Time synced via NTP", first sync only) and `1029` ("Time set from backend HTTP Date header"), mapped in the Grafana log query; `1027`/`1029` are suppressed on consecutive repeats.
- Test-only build flag `TEST_NTP_BLOCKED` replaces the NTP servers with unresolvable names to exercise the Date-header fallback without blocking UDP/123 on the router; usage is documented at `Time_begin()`.

## [1.3.7] - 2026-09-27

### Fixed
- Meter values stored while a backend upload was in flight could be lost: the upload task clears the whole ring buffer after HTTP 200, but `loop()` kept writing new entries into it between sending the payload and receiving the response, so those entries were wiped without ever being transmitted. A new mutex (`Sema_MeterBuffer`) now guards the buffer from computing the upload ranges until it is cleared (or the send fails); `handle_MeterValue_store()` only try-locks it and, if the upload holds it, leaves the trigger set so the store is simply retried ~1 s later instead of blocking `loop()`.

### Added
- Ring-log code `1026` ("Store deferred: meter value upload in progress"), suppressed on consecutive repeats; added `1025` and `1026` to the Grafana log query mapping.

## [1.3.6] - 2026-09-15

### Fixed
- `/flashlong` (used by the "Zustand wechseln" button on both PIN Assistant pages to toggle `InF`/`PIN` on/off on the meter's optical interface) sent a 1500&nbsp;ms pulse, but the FNN "Lastenheft Basiszähler" spec that all certified German mME meters implement requires a "langer Tastendruck" of at least ~5 seconds &ndash; a 1.5s pulse falls below even the short-press threshold (&lt;2s) these meters use, so it never registered as a long press and the toggle silently did nothing. Verified against six manufacturers' official manuals (Landis+Gyr, DZG, Iskraemeco, Apator, EFR, ZPA) &ndash; all specify the same ~5s long-press threshold, confirming this wasn't a single-meter quirk. Default long-pulse duration raised to 6000&nbsp;ms.
- `Webserver_Flashlight`'s numpad `digit(0)` button skipped the ~3s settle wait entirely (it returned immediately instead of calling the countdown), so a `0` in the PIN could be advanced past before the meter had accepted it. Now waits the full settle time like every other digit.
- `/sysinfo`'s 2&times;2 quick-link grid (`Systemparameter`/`WLAN-Netzwerke`/`PIN Assistant`/`PIN Assistant Deluxe`) overflowed off-screen on narrow phones &ndash; the `.cfg-link` cards had no `min-width:0`, so the grid tracks grew to fit each card's unshrinkable content instead of wrapping the text. Fixed by letting the cards shrink (`min-width:0` on `.cfg-link`/`.cfg-text`, `overflow-wrap:break-word` on the title) and, since a single long unbreakable word like "Systemparameter" still wrapped awkwardly mid-word in a squeezed 2-column card, by stacking the grid to one column below 480&nbsp;px width (new `.cfg-grid` class replacing the inline grid style in `Webserver_HandleSysInfo()`) so every card gets full width instead.

### Added
- `/flash` and `/flashlong` now accept an optional `ms` query arg to override the pulse duration (clamped to sane bounds server-side), since the "long press" threshold and other timings are meter-model-specific and previously hardcoded for one model.
- Both PIN Assistant pages gained a collapsible "Timing-Einstellungen" panel (short pulse, long pulse, inter-pulse gap, digit-settle wait, all in ms) so a different meter model's thresholds can be dialed in from the UI without a firmware rebuild; values persist per-browser via `localStorage`.
- Hint text for "Zustand wechseln" now explains the actual confirm step: the long pulse only changes the displayed `InF`/`PIN` option, then a single short "Weiter" press commits it and advances the menu &ndash; confirmed against real hardware and cross-checked against six manufacturers' official manuals, so the same instructions work across meter brands, not just one.
- Both PIN Assistant pages gained a 👀 hint reminding the customer to watch the meter's own display during the procedure (the firmware has no way to read it back), and were reworked to fit within one screen on common phones without scrolling (smaller buttons/paddings, shortened hint text, status/progress text sharing one row).

## [1.3.5] - 2026-09-06

### Fixed
- TAF7 (15-min mark) and TAF14 (regular interval) readings could both fire within seconds of the same quarter-hour boundary, producing two closely-spaced buffer entries and shifting the TAF14 cadence to a new, effectively random second-of-minute offset until the next boundary &ndash; `handle_MeterValue_trigger()` now holds TAF14 back for the whole 15s TAF7 window instead of only when TAF7 has already claimed the slot. (A timestamp-flooring approach that also snapped TAF7 entries to the exact TAF7 mark was prototyped in `MeterValue_store()` but parked behind `#if 0` &ndash; it trades real telegram-arrival precision, usually within ~2s of the mark, for a cosmetically exact one.)
- Re-enabled the "remove recent non-override entry" logic in `handle_MeterValue_store()` (previously disabled behind `#if 0`): a TAF14 reading stored in the 10s immediately before a TAF7 trigger is now deleted from the ring buffer so the TAF7 mark isn't cluttered with an almost-duplicate value a few seconds apart &ndash; added `MeterValue_ClearSlot()` to `meter_value.cpp`/`meter_value.h` since the buffer's internal offset helper is no longer reachable from `main.cpp` after the modular split

## [1.3.4] - 2026-09-05

### Fixed
- Remote FW update ring-log entries `6014` ("check triggered by backend hint") were also logged when the user manually clicked "Installieren" on the Remote FW Update page &ndash; `/installRemoteFw` set the same `g_ota_check_requested` flag that the genuine backend hint (parsed from the meter-value response) also sets, so `handle_remote_ota()` could not tell the two apart and always attributed the check to "backend hint". Introduced a separate `g_ota_manual_install_requested` flag and new log code `6022` ("check triggered by manual install confirmation") so the two trigger sources are distinguishable in the log again.

## [1.3.3] - 2026-08-08

### Changed
- Manual firmware update page (`/update`): file upload now goes through `XMLHttpRequest` with a live progress bar instead of a plain form POST, so large `.bin` uploads no longer look frozen
- After a successful flash the page shows the result inline, waits 15s, then polls `/sysinfo` every 2s (up to 15 attempts) and auto-redirects once the device is back online, instead of leaving the user without feedback after the reboot
- Status text now switches to "Warte auf Geräteneustart …" once the 15s wait begins, instead of leaving the upload-success message on screen until it jumps straight to the redirect message
- `POST /update` response is now sent, flushed, and given a short delay before `ESP.restart()` is called, so the client reliably receives the success/error status instead of the connection sometimes dropping mid-response
- WiFi setup (`/wifiSetup` "connecting" page): a wrong password or out-of-range SSID is now detected within seconds instead of only after a blind 40s poll timeout &ndash; `GET /wifiStatus` reports a definitive `failed:true` as soon as `WiFi.status()` returns `WL_CONNECT_FAILED`/`WL_NO_SSID_AVAIL`, or after a 20s cap if the status never resolves
- On detected failure the firmware calls `WiFi.disconnect()` to stop the STA radio from silently retrying in the background, so the AP stays responsive instead of appearing to hang for ~30s
- The failure screen now shows an actual "Erneut versuchen" button back to `/` instead of just static text with no way to retry
- `/wifiScan` results now include the network's channel; selecting a network and submitting `/wifiSetup` passes it along so `WiFi.begin()` can connect directly on that channel instead of scanning all channels &ndash; the multi-channel scan was hopping the shared AP+STA radio and briefly dropping the client's connection to the device's own AP while it searched for the target SSID (channel is cleared again if the SSID field is hand-edited, falling back to auto-scan)
- Failed connection-attempt detection (`WL_CONNECT_FAILED`/`WL_NO_SSID_AVAIL`/20s timeout) now runs unconditionally from the main loop (`handle_wifi_setup_watchdog()`) instead of only when the browser's `/wifiStatus` poll happens to reach the device &ndash; while the STA is retrying a failed handshake it can starve the AP's radio time badly enough that the very poll needed to detect and abort the attempt doesn't get through, previously letting a wrong password lock out the AP indefinitely
- Fixed a false-positive from that same watchdog: `WL_CONNECT_FAILED` can appear transiently for a moment during a handshake that still goes on to succeed, so the watchdog now requires the failure status to persist for 3s before acting, instead of aborting on the first bad reading (which was rejecting connections even with a correct password)
- WiFi credentials from `/wifiSetup` are now held in RAM only until the connection is confirmed to work, and only then written via `iotWebConf.saveConfig()` &ndash; previously they were saved to flash immediately, so a typo'd password permanently overwrote a previously working configuration
- `/wifiScan` network list is now sorted by signal strength (RSSI), strongest first, and shows a spinner next to "Suche nach Netzwerken…" while scanning
- Spinner on the `/wifiSetup` "connecting" page is now centered above the status text instead of sitting to the side of it (it's a block element, so the card's `text-align:center` didn't affect it)
- Home page WiFi setup card: "Verfügbare WLANs anzeigen" no longer uses the same blue as the meter-reading tile (was easy to miss as a button); it's now an amber/gold CTA matching the card's alert styling. "Verbinden" now uses the app's standard blue instead of a dark brown
- `/wifiScan` and `/wifiSetup`: the page is now sent to the browser *before* `WiFi.scanNetworks()` / `WiFi.begin()` is called, with an explicit `flush()`+`delay(300)` in between &ndash; starting that radio activity first was competing with delivery of the very response describing it, which could stall the page (`/wifiScan`) or reset the connection entirely (`ERR_CONNECTION_RESET` on `/wifiSetup`)
- `/wifiSetup` connecting page: each `/wifiStatus` poll now aborts after 5s (`AbortController`) instead of relying on the browser's own connect timeout, which can be tens of seconds and made a transient AP hiccup look like an indefinite hang
- `/wifiScan`: the SSID field in each network's connect form is now `readonly` &ndash; multiple forms on the page share `name="ssid"`, which could let the browser substitute a previously-submitted value (e.g. showing/submitting the old network name instead of the one just clicked)
- `/wifiStatus` now verifies `WiFi.SSID()` actually matches the requested network before reporting success &ndash; previously any `WL_CONNECTED` state was accepted, so if a new attempt failed and the STA fell back to a still-saved previous network, that was wrongly reported as success (showing the wrong network as connected) and the new, never-verified credentials were saved over the working old ones

### Added
- New ring-log codes for the WiFi setup flow: `7002` (connection attempt failed), `7003` (connected to previously-saved network instead of the requested SSID), `7004` (connection confirmed, credentials saved)
- New ring-log codes for the manual `/update` upload: `6101` (`Update.begin()` failed), `6102` (write error during upload), `6103` (`Update.end()` failed), `6104` (upload successful, rebooting)
- `/sysinfo`: WLAN-Netzwerke is now reachable via a permanent quick-link at the top of the page, regardless of connection state &ndash; previously the only way in was the home page's WiFi card, which is hidden once connected

### Changed
- `/sysinfo`: the top of the page now shows "Systemparameter", "WLAN-Netzwerke", "PIN Assistant" and "PIN Assistant Deluxe" as a 2&times;2 grid of quick-links, replacing the single "Konfigurationsseite" link and the PIN Assistant buttons previously buried in the "Helpers" card
- `/wifiSetup`: a candidate password held in RAM (`g_pendingWifiPassword`) is now cleared on every failure path (timeout, definitive connect failure, fallback-to-old-network), not just on confirmed success &ndash; previously it lingered in RAM until overwritten by the next attempt

## [1.3.2] - 2026-08-13

### Fixed
- Negative temperature readings (below 0 degC) were stored as huge near-`UINT32_MAX` values instead of negative ones. `MeterValue.temperature` was declared `uint32_t` even though sub-zero readings are negative, so assigning a negative `int` wrapped around. Changed the field to `int32_t` throughout the firmware (ring-buffer struct, `MeterValue_write`/`MeterValue_read`, local web UI table). The backend's binary parser also unpacked the `temp` field as unsigned; it now converts it to signed via two's complement. The on-wire byte layout is unchanged, so the backend fix is compatible with firmware already deployed in the field.

## [1.3.1] - 2026-08-05

### Added
- WiFi network scan page (`/wifiScan`): lists available networks with signal strength bars and encryption indicator; selecting a network expands an inline form with pre-filled SSID and password field that POSTs to `/wifiSetup`
- `/wifiScanResults` JSON endpoint for async scan polling (returns `{"state":"scanning"}` while running, then `{"state":"done","networks":[...]}`)
- Link to `/wifiScan` added to the AP-mode WiFi setup card on the home page
- Button "WLAN-Netzwerke" added to the Helpers section of the sysinfo page (`/sysinfo`)

## [1.3.0] - 2026-08-01

### Added
- Remote firmware update (OTA pull): `index.php` returns JSON (`received`, `inserted`, `rejected`, `ota_check`) and sets `ota_check: true` when a manifest file exists for the device ID; the device fetches and flashes the update only then (24 h fallback timer as safety net)
- `index.php` response changed from plain text to JSON; `Content-Type: application/json` and `Content-Length` headers added (prevents nginx chunked transfer encoding, which corrupted JSON parsing in the firmware)
- Server-side: `fwupdate/{ID}/manifest.json` (version, filename, sha256, size) and `fwupdate/{ID}/firmware.bin`
- SHA-256 integrity verification of the downloaded binary before flashing, streamed — no full binary buffered in RAM
- Post-OTA validation: after a successful flash the device sets an NVS flag before restarting; on the next boot it contacts the backend to confirm the new firmware works — if the backend is unreachable it rolls back to the previous OTA slot via `esp_ota_set_boot_partition()` and restarts
- 15-minute OTA cooldown after a rollback to prevent flash-rollback loops (log 6020)
- Log buffer uploaded to backend before OTA restart so no entries are lost on reboot
- New module `src/ota_pull.cpp` / `src/ota_pull.h`
- New log codes 6000–6021 for OTA pull lifecycle events
- "Check Remote FW Update" button now fetches the manifest and shows version info before asking for confirmation; no automatic install without user approval (log 6021)

## [1.2.6] - 2026-08-01

### Fixed
- `smlToWatt`: cast raw value to `int64_t` before scaling so negative sign-extended values (Netzeinspeisung) are divided correctly — previously unsigned arithmetic produced a garbage result, causing feed-in power to display as ~1284 kW instead of ~1284 W
- Log 1208 (new): meter rollback detected but value forwarded to backend — replaces the previous hard block (log 1207) so a corrupt high value in `PrevMeterValue` can no longer permanently lock out all subsequent valid telegrams; backend validates monotonicity via its existing `meter_rollback` rejection
- Telegram watchdog: suppress spurious 3005/3007 alerts when "Get Meter Value from other SMGWLite Client" (remote debug mode) is active — no serial telegram is expected in that mode
- Log 3005 text updated: "No valid telegram parsed for 5 min" (was: "No telegram received for 5 min") — clarifies that serial bytes may be arriving but parsing fails
- Log 3007 (new): "No serial data received for 5 min" — fires when the serial interface receives no bytes at all (optical reader likely disconnected); 3005 is suppressed in this case to avoid double-alerting

## [1.2.5] - 2026-07-29

### Changed
- Switch partition scheme to `min_spiffs.csv` on all boards (OTA slot: 1.25 MB → 1.9 MB, SPIFFS: ~1.5 MB → 64 KB); requires one-time serial flash to update partition table
- Exclude auto-generated `src/build_info.h` from version control
- Log 8001: renamed to "No custom cert, using bundled ISRG Root X1" (was: "Error reading cert file")
- Log 1004: renamed to "Feature config applied — buffer reinitialised" (was: "Buffer layout changed, re-initialising")

## [1.2.4] - 2026-07-21

### Changed
- Modular split: extracted ~2440 lines from `main.cpp` into eight new modules:
  - `debug_log.h` — DLOG/DLOGLN/DLOGF macros
  - `serial_scan.h/.cpp` — baud/parity scanner state machine with accessor API
  - `webserver_optical.h/.cpp` — flash pulse handlers and PIN Assistant pages
  - `webserver_main.h/.cpp` — IotWebConf setup, route registration, WiFi setup, system pages (root, sysinfo, OTA, certs, backend test)
  - `meter_value.h/.cpp` — ring-buffer read/write/init, slot counting, working copies (`LastMeterValue`, `PrevMeterValue`), feature flags
  - `webserver_data.h/.cpp` — telegram display, SML/IEC analysis, meter value table, log buffer display
- `app_globals.h` provides `extern` declarations for all cross-module globals
- Removed all ESP8266 dead code (`#if defined(ESP8266)` blocks, `SoftwareSerial`, `ESP8266WiFi.h` / `ESP8266mDNS.h` / `ESP8266HTTPClient.h`) — only ESP32 is supported
- `main.cpp` reduced from ~4828 lines to ~2390 lines (−50%)

## [1.2.3] - 2026-07-18

### Changed
- Dashboard status cards (PIN/INF, Backend/WiFi) are now live-updated every 2 s via the existing `/showLastMeterValue` poll — no page reload needed when connection state changes
- `/showLastMeterValue` JSON response extended with `wifi_connected`, `backend_called`, `backend_ok`, `backend_ago_min`
- AP-mode WiFi setup card auto-disappears (page reload triggered) when WiFi reconnects while the dashboard is open
- `testBackendConnection` page now loads immediately and fetches results asynchronously via `/testBackendConnectionRun` — no blank loading screen while waiting for the network test

### Fixed
- Dashboard no longer shows "Backend nicht erreichbar" on boot before any call was attempted; shows "Backend noch nicht kontaktiert" until `last_call_backend > 0`
- First backend call now fires immediately after NTP sync on boot (no longer waits for the next minute boundary)
- Backend failure retry interval increased from 30 s to 3 minutes — a misconfigured or unreachable endpoint previously caused a blocking connect attempt every 30 s, making the web UI sluggish
- "Backend-Fehler" status card now shows a "Verbindung testen" button (`.btn` style, consistent with PIN Assistant buttons) linking to `/testBackendConnection`

## [1.2.2] - 2026-07-16

### Fixed
- Extend IotWebConf WiFi connection timeout from 30s to 90s to give hidden SSIDs enough time to associate
- Remove redundant `WiFi.begin()` call in reconnect handler that was interrupting IotWebConf's own association cycle, causing the webserver to remain unresponsive during prolonged reconnects

## [1.2.1] - 2026-07-14

### Fixed
- Block new backend calls during OTA update (`ota_active` flag) to prevent TCP stack conflicts that caused intermittent OTA failures

## [1.2.0] - 2026-07-14

### Added
- `FIRMWARE_VERSION` define in `main.cpp` next to `CONFIG_VERSION` for centralized version management
- Sysinfo page: "Firmware Version" and "Config Version" rows in System Info card
- Firmware version (`fw`) and config schema version (`cfg`) transmitted to backend in log call
- Backend: `fw_version VARCHAR(20)` and `cfg_version VARCHAR(10)` columns in `clients` table (migration SQL in `database_setup.md`)
- Backend: `config.php` split into `config.php` (functions, now git-tracked) and `credentials.php` (DB credentials, gitignored); `credentials.php.TEMPLATE` added as setup guide

### Changed
- Backend: `update_client_endpoint()` removed from `authenticate()` — each endpoint calls it directly with its own params, eliminating the redundant double-UPDATE on data calls
- Backend: `update_client_endpoint()` refactored to dynamic SET clause — no optional column is ever accidentally overwritten with NULL

### Fixed
- Fix SML scaler: normalize raw OBIS values to 0.1 Wh storage unit
- Fix silent data loss when obis280 is NULL in TAF0/TAF1 conversion
- Refactor SML extraction: split obisExtractor into raw extraction and unit normalization

## [1.1.0] - initial tagged release

### Added
- TAF7 high-priority snapshots, TAF14 interval readings, dynamic TAF (power delta / ratio)
- MyStrom solar PV integration
- DS18B20 temperature sensor support
- Binary packed ring-buffer with self-describing `fields=` wire format
- HTTPS backend with optional ISRG Root X1 certificate verification
- IotWebConf-based web configuration UI
- Log buffer with periodic POST to `/log.php`
- NTP time synchronization
- OTA firmware update support
