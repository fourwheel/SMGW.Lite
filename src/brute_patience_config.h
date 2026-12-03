#pragma once
// ---------------------------------------------------------------------------
// Brute Patience — configuration.
//
// "Brute Patience" (formerly "PIN brute force") recovers the 4-digit PIN of the
// operator's OWN meter over its optical interface. The name is deliberate: this
// is a slow, patient, legitimate recovery of one's own access code — a full
// sweep takes many hours — not an attack. It only ever runs on the meter the
// device is physically clipped to.
//
// Auto-start: the sweep begins on its own a short time after boot, but ONLY when
// the attached meter looks like a locked Iskra meter (manufacturer code "ISK"
// and only whole-kWh 1.8.0 values, i.e. the extended data set is still PIN-
// protected). An already-unlocked meter, or a meter of another make, is left
// untouched. Progress can be followed through the log.php calls (device id +
// tried PIN) and, reliably and stored, through the authenticated 9xxx log codes
// in device_logs. The found PIN is reported both as an "event=success" log.php
// call and as the authenticated code 90000+PIN.
//
// A sweep that has finished (a PIN was found, or every pass was swept) is
// remembered in NVS and does NOT auto-start again on the next boot. A sweep
// interrupted by a restart resumes from its last checkpoint. To start over on a
// device, clear its "brutepat" NVS namespace (or bump it here) — see
// brute_patience.cpp.
// ---------------------------------------------------------------------------

// Overridable from the build command (e.g. -DBRUTEPAT_AUTOSTART=0) so a
// boot/backend test can flash an autostart-off binary without editing this file.
#ifndef BRUTEPAT_AUTOSTART
#define BRUTEPAT_AUTOSTART        1
#endif

// Where each tried PIN is reported (live trace). http:// or https:// (https is
// sent with certificate validation disabled — enough for a log endpoint). This
// is the unauthenticated live trace only (it may be answered with 403 and store
// nothing); the reliable, stored record is the authenticated 9xxx log codes.
// Leave empty ("") to run without the live trace.
#define BRUTEPAT_AUTOSTART_LOG    "https://api.smartmeterlite.de/v4/log.php"

// Sweep start: the sweep goes UP from here and wraps around, covering all 10000
// PINs (default 0000 -> 0001 -> ... -> 9999).
#define BRUTEPAT_AUTOSTART_START  0

// Seconds after boot before the autostart sweep begins, so WiFi and the clock
// are up and the first telegrams have been parsed (also the window in which the
// locked-Iskra auto-start condition is evaluated).
#define BRUTEPAT_AUTOSTART_DELAY_S 30

// Manufacturer code (OBIS 0-0:96.1.0, 3 uppercase letters in meter_model) the
// meter must report for the auto-start to fire. "ISK" = Iskraemeco. Empty ("")
// disables the manufacturer requirement (any locked meter would auto-start).
#ifndef BRUTEPAT_REQUIRE_MFR
#define BRUTEPAT_REQUIRE_MFR      "ISK"
#endif

// ---------------------------------------------------------------------------
// Endurance / stability test (TEST-ONLY).
//
// On a meter whose PIN is ALREADY active, the unlock check is always positive,
// so a normal sweep would "find" the PIN on the very first attempt and stop.
// Set BRUTEPAT_ENDURANCE to 1 to ignore the unlock result entirely and play
// through all 10000 attempts, so the optical PIN entry can be verified to run
// stably over thousands of PINs. This build uses its own NVS namespace, so a
// device always starts a fresh full pass when first flashed with it. The
// endurance build also skips the locked-Iskra auto-start gate.
// ---------------------------------------------------------------------------
#ifndef BRUTEPAT_ENDURANCE
#define BRUTEPAT_ENDURANCE        0
#endif

// Force-locked preview (TEST-ONLY). Makes the unlock check always report
// "locked" (as if the PIN had never been entered), everywhere: the auto-start
// gate then fires on an already-unlocked meter, the sweep runs and never stops
// on a (false) find, and the status/tile shows the locked, running state. Use it
// only to preview the running UI on a meter that is in fact unlocked. Build with
// -DBRUTEPAT_FORCE_LOCKED=1. Uses its own NVS namespace so the real sweep state
// is untouched.
#ifndef BRUTEPAT_FORCE_LOCKED
#define BRUTEPAT_FORCE_LOCKED     0
#endif

// Device id reported in the log.php calls, overriding the configured backend ID
// (to tag a test device, e.g. "P1N", without reconfiguring it). Empty "" = use
// the device's own backend_ID.
#ifndef BRUTEPAT_LOG_ID
#define BRUTEPAT_LOG_ID           ""
#endif

// Priming pulses sent right after the wake/prompt transition, before the real
// digits. The MT631 swallows the first increment pulse after the prompt comes
// up (the manual PIN assistant needs no wake, so it never saw this), which made
// the first PIN digit come out one too low (e.g. 5015 entered as 4015). These
// extra pulse(s) absorb that loss so every digit is entered faithfully. Also
// settable live per sweep via the `prime` query arg on /brutePatienceStart.
#ifndef BRUTEPAT_PRIME_PULSES
#define BRUTEPAT_PRIME_PULSES     1
#endif

// Extra full passes to run after the first pass finishes without a hit. A rare
// mis-entry could skip the real PIN once, so the whole 10000-PIN range is swept
// again this many more times before the sweep gives up ("exhausted"). 4 here
// means five complete passes in total. The count is kept in NVS, so a restart
// mid-run does not reset it. (A found PIN stops immediately regardless.)
#ifndef BRUTEPAT_EXTRA_PASSES
#define BRUTEPAT_EXTRA_PASSES     4
#endif

// Manual PIN entry (from the web UI): how many times a single operator-entered
// PIN is typed, stopping early as soon as it unlocks the meter. Tolerates the
// occasional swallowed pulse without the operator retrying by hand.
#ifndef BRUTEPAT_MANUAL_TRIES
#define BRUTEPAT_MANUAL_TRIES     2
#endif

// One-time resume correction (build flag only, normally undefined). After the
// first-digit fix, a device that already ran the buggy sweep had actually
// entered PINs 1000 LOWER than logged (first digit -1 == -1000). Flashing the
// fixed firmware with -DBRUTEPAT_RESUME_START_OVERRIDE=4000 makes the resume
// keep each device's own checkpoint but continue from start 4000 instead of the
// stored value, so the meter sequence carries on seamlessly from where it was.
// (No #define here: only normal resume unless the build flag sets it.)
