#pragma once
// ---------------------------------------------------------------------------
// pin_bruteforce autostart — TEST-ONLY configuration.
//
// When PINBRUTE_AUTOSTART is 1 the device begins a PIN sweep on its own a short
// time after boot, without anyone opening /pinBrute. This is for the case where
// you are NOT on the same network as the meters: set your log.php URL below,
// build, flash both devices, and follow the progress through the log.php calls
// (each carries the device id and the tried PIN). The result (the PIN that
// unlocked the meter) arrives as an "event=success" call.
//
// A sweep that has finished (a PIN was found, or the whole range was swept) is
// remembered in NVS and does NOT autostart again on the next boot. A sweep
// interrupted by a restart resumes from its last checkpoint regardless of this
// flag. To start over on a device, clear its "pinbrute" NVS namespace (or flash
// with the range changed) — see pin_bruteforce.cpp.
// ---------------------------------------------------------------------------

// Overridable from the build command (e.g. -DPINBRUTE_AUTOSTART=0) so a
// boot/backend test can flash an autostart-off binary without editing this file.
#ifndef PINBRUTE_AUTOSTART
#define PINBRUTE_AUTOSTART        1
#endif

// Where each tried PIN is reported. http:// or https:// (https is sent with
// certificate validation disabled — enough for a log endpoint). Leave empty
// ("") to sweep without reporting (then you can only read the result on
// /pinBrute once you are back on the devices' network).
#define PINBRUTE_AUTOSTART_LOG    "https://api.smartmeterlite.de/v4/log.php"

// Sweep start: the sweep goes UP from here and wraps around, covering all 10000
// PINs (e.g. 5000 -> 5001 -> ... -> 9999 -> 0000 -> ... -> 4999).
#define PINBRUTE_AUTOSTART_START  5000

// Seconds after boot before the autostart sweep begins, so WiFi and the clock
// are up and the first telegrams have been parsed.
#define PINBRUTE_AUTOSTART_DELAY_S 30
