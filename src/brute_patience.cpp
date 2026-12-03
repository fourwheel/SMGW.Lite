#include "brute_patience.h"
#include "app_globals.h"
#include "serial_scan.h"
#include "meter_value.h"
#include "telegram.h"   // last_telegram_parsed
#include "debug_log.h"
#include "html_style.h"
#include "brute_patience_config.h"
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>

// ---------------------------------------------------------------------------
// Authenticated log codes (device_logs) — the reliable, stored record of a run.
// Unlike the log.php live trace (unauthenticated, may be answered with 403 and
// stored nowhere), these travel through the normal Log_Add() pipeline, so they
// survive and can be read back remotely even when the operator is not on the
// device's own network. The found PIN is encoded as BRUTEPAT_LOG_FOUND_BASE+PIN
// (90000..99999), so it too can be read straight from device_logs.
// ---------------------------------------------------------------------------
#define BRUTEPAT_LOG_STARTED      9000  // fresh sweep started
#define BRUTEPAT_LOG_PASS_DONE    9001  // a full pass finished without a hit, starting the next
#define BRUTEPAT_LOG_EXHAUSTED    9002  // all passes done, no PIN found
#define BRUTEPAT_LOG_STOPPED      9003  // stopped by the user
#define BRUTEPAT_LOG_MANUAL       9004  // a manual PIN attempt was run
#define BRUTEPAT_LOG_SKIPPED      9005  // auto-start skipped (not a locked Iskra meter)
#define BRUTEPAT_LOG_RESUMED      9006  // sweep resumed after a restart
#define BRUTEPAT_LOG_PAUSED       9007  // sweep paused by the user (can be resumed)
#define BRUTEPAT_LOG_UNLOCK_T1    9008  // meter looked unlocked already on the first telegram read
#define BRUTEPAT_LOG_UNLOCK_T2    9009  // meter looked unlocked only on the second (lagging) telegram
#define BRUTEPAT_LOG_FOUND_BASE   90000 // + PIN: the PIN that unlocked the meter

// ---------------------------------------------------------------------------
// Timing — defaults tuned for the Iskraemeco MT631 (MS2020 base meter):
//   - a short light pulse increments the shown digit by one,
//   - after ~3 s with no pulse the meter auto-advances to the next digit,
//   - after the 4th digit's wait the PIN is checked; a wrong PIN just returns
//     the display to its initial state (no lockout, no growing delay).
// All of these are overridable per sweep via query args, because the second
// test meter may need different values.
// ---------------------------------------------------------------------------
#define BRUTEPAT_LED_ON        LOW    // TX level that lights the IR LED (active-low driver)
#define BRUTEPAT_PULSE_MS      300    // length of one light pulse (100 ms was too short for the MT631 to register; 300 ms verified on a real MT631)
#define BRUTEPAT_GAP_MS        400    // pause between two pulses of the same digit (matches the PIN Assistant default)
#define BRUTEPAT_SETTLE_MS     3200   // wait that makes the meter advance to the next digit
#define BRUTEPAT_WAKE_PULSES   1      // pulses to bring up the PIN prompt from the initial display
#define BRUTEPAT_WAKE_MS       3500   // wait after the wake pulse(s) for the display test + prompt
#define BRUTEPAT_POSTCHECK_MS  1000   // settle after the 4th digit before reading the telegram
#define BRUTEPAT_READWINDOW_MS 10000  // max wait for one fresh telegram in the read window
#define BRUTEPAT_READ_TELEGRAMS 2     // telegrams read after a PIN; the PIN counts as found if ANY of them looks unlocked (tolerates one lagging "locked" telegram right after the correct PIN)

// ---------------------------------------------------------------------------
// State (read from the web handler on the other core, hence volatile).
// ---------------------------------------------------------------------------
static volatile BrutePatienceState s_state = BrutePatienceState::IDLE;
static volatile bool s_stopRequested  = false;
static volatile int  s_currentPin     = -1;  // PIN currently / last tried
static volatile int  s_foundPin       = -1;  // PIN that unlocked the meter, -1 if none
static volatile long s_attempts       = 0;   // PINs tried in the current pass (1..10000)
static volatile int  s_startPin       = BRUTEPAT_AUTOSTART_START;  // sweep goes UP from here, wrapping 9999 -> 0000, over all 10000 PINs
static volatile long s_nextIdx        = 0;     // next index into the wrap sequence (0..9999); the resume point

// Config for the current sweep (only written while IDLE/stopped -> no lock needed).
static char s_logUrl[200] = {0};
static int  s_pulseMs     = BRUTEPAT_PULSE_MS;
static int  s_gapMs       = BRUTEPAT_GAP_MS;
static int  s_settleMs    = BRUTEPAT_SETTLE_MS;
static int  s_wakePulses  = BRUTEPAT_WAKE_PULSES;
static int  s_wakeMs      = BRUTEPAT_WAKE_MS;
static int  s_primePulses = BRUTEPAT_PRIME_PULSES;  // pulses absorbed by the meter right after the wake, so the first digit is not short
static volatile int s_passesLeft = BRUTEPAT_EXTRA_PASSES;  // additional full passes to run after the current one finishes without a hit

// A start is handed to the task through this flag so the sweep always runs on
// the worker task, never on the web-server core.
static volatile bool s_startRequested = false;

// Set only by the auto-start path: the task must first confirm the attached
// meter is a locked Iskra meter before it begins (a manual start / a resume of
// an already-active sweep bypasses this gate).
static volatile bool s_gateOnStart = false;

// Manual PIN request (from the web UI): the entered PIN is typed up to
// BRUTEPAT_MANUAL_TRIES times; if a sweep is running it is interrupted for the
// manual attempt and then continues from where it was.
static volatile bool s_manualRequested = false;
static volatile int  s_manualPin       = -1;
static volatile bool s_inManual        = false;  // a manual PIN is being typed/checked right now
static volatile bool s_pauseRequested  = false;  // user asked to halt the sweep (keep position, can resume)

// ETA: when the current run's first attempt was made and how many sweep attempts
// it has done since, so the remaining time for a complete pass can be estimated.
static volatile unsigned long s_runStartMs = 0;
static volatile long s_runTries = 0;

// If >0, the task waits until this millis() before the sweep begins — used for
// the autostart/resume boot delay so WiFi, the clock and the first telegrams
// are up. A manual start from the web UI sets it to 0 (begin at once).
static volatile unsigned long s_startAtMs = 0;

// ---------------------------------------------------------------------------
// Persistence — a separate NVS namespace (not IotWebConf's and not RTC memory,
// so the storage layout is untouched), so a restart mid-sweep resumes where it
// left off. Checkpointed every few PINs to spare the flash; cleared when the
// sweep finishes, finds a PIN or is stopped.
// ---------------------------------------------------------------------------
#if BRUTEPAT_ENDURANCE
#define BRUTEPAT_NVS           "brutepatE"  // endurance/stability test: its own namespace, so the device always starts a fresh full pass
#elif BRUTEPAT_FORCE_LOCKED
#define BRUTEPAT_NVS           "brutepatT"  // force-locked preview build: its own namespace, so the real sweep state is untouched
#else
#define BRUTEPAT_NVS           "brutepat1"  // 1.5.0: fresh namespace (ascending from 0000) so devices start a new sweep instead of resuming an older one
#endif
#define BRUTEPAT_CHECKPOINT    100    // write the current index to NVS every N attempts (1.5.0: 100, was 10, to spare the flash)

static void BrutePatience_persistStart()
{
  Preferences p;
  if (!p.begin(BRUTEPAT_NVS, false)) return;
  p.putBool("active", true);
  p.putBool("done", false);
  p.putInt("found", -1);
  p.putInt("start", s_startPin);
  p.putInt("idx", (int)s_nextIdx);   // 0 on a fresh start, the resume point on a resume
  p.putString("log", s_logUrl);
  p.putInt("pulse", s_pulseMs);
  p.putInt("gap", s_gapMs);
  p.putInt("settle", s_settleMs);
  p.putInt("wake", s_wakePulses);
  p.putInt("wakems", s_wakeMs);
  p.putInt("prime", s_primePulses);
  p.putInt("passes", s_passesLeft);
  p.end();
}

static void BrutePatience_persistIdx(long idx)
{
  Preferences p;
  if (!p.begin(BRUTEPAT_NVS, false)) return;
  p.putInt("idx", (int)idx);
  p.end();
}

// A full pass finished without a hit: remember how many passes are still to run
// and that the next one restarts at index 0, so a restart mid-run keeps the count.
static void BrutePatience_persistPass(int passesLeft, long idx)
{
  Preferences p;
  if (!p.begin(BRUTEPAT_NVS, false)) return;
  p.putInt("passes", passesLeft);
  p.putInt("idx", (int)idx);
  p.end();
}

// Terminal state: the sweep stops (found / exhausted / stopped). "done" keeps
// the autostart from starting the same sweep again on the next boot; "found"
// (>= 0) survives a restart so the page still shows the result.
static void BrutePatience_persistDone(int found)
{
  Preferences p;
  if (!p.begin(BRUTEPAT_NVS, false)) return;
  p.putBool("active", false);
  p.putBool("done", true);
  p.putInt("found", found);
  p.end();
}

// ---------------------------------------------------------------------------
// One light pulse — mirrors Webserver_FlashPulse: take the UART away from
// telegramTask only for the pulse itself, then hand it straight back so the
// meter keeps being read in the gaps and waits.
// ---------------------------------------------------------------------------
static void BrutePatience_pulse(int ms)
{
  xSemaphoreTake(Sema_Serial, portMAX_DELAY);
  mySerial.end();
  pinMode(TX_PIN, OUTPUT);
  digitalWrite(TX_PIN, BRUTEPAT_LED_ON);
  delay(ms);
  digitalWrite(TX_PIN, !BRUTEPAT_LED_ON);
  mySerial.begin(SerialScan_getActiveBaud(), SerialScan_getActiveConfig(), RX_PIN, TX_PIN);
  xSemaphoreGive(Sema_Serial);
}

// ---------------------------------------------------------------------------
// Type one 4-digit PIN: wake the prompt, then for each digit send that many
// pulses and let the meter auto-advance. Digit 0 = no pulses, just the wait.
// ---------------------------------------------------------------------------
static void BrutePatience_enterPin(int pin)
{
  const int d[4] = { (pin / 1000) % 10, (pin / 100) % 10, (pin / 10) % 10, pin % 10 };

  for (int i = 0; i < s_wakePulses; i++) {
    BrutePatience_pulse(s_pulseMs);
    if (i + 1 < s_wakePulses) vTaskDelay(pdMS_TO_TICKS(s_gapMs));
  }
  vTaskDelay(pdMS_TO_TICKS(s_wakeMs));

  // Priming: the meter swallows the first increment pulse after the prompt comes
  // up, which made the first digit one too low. Send pulse(s) to absorb that
  // loss (gap between them, no settle) so the real digits below are faithful.
  for (int i = 0; i < s_primePulses; i++) {
    BrutePatience_pulse(s_pulseMs);
    vTaskDelay(pdMS_TO_TICKS(s_gapMs));
  }

  for (int k = 0; k < 4; k++) {
    if (s_stopRequested || s_pauseRequested) return;   // abandon this entry quickly on stop/pause
    for (int p = 0; p < d[k]; p++) {
      BrutePatience_pulse(s_pulseMs);
      vTaskDelay(pdMS_TO_TICKS(s_gapMs));   // gap after each pulse; the long wait below advances the digit
    }
    vTaskDelay(pdMS_TO_TICKS(s_settleMs));
  }
  vTaskDelay(pdMS_TO_TICKS(BRUTEPAT_POSTCHECK_MS));
}

// ---------------------------------------------------------------------------
// A telegram that proves the extended data set is unlocked: momentary power is
// present, or 1.8.0 is no longer a whole-kWh multiple (10000 * 0.1 Wh = 1 kWh).
// ---------------------------------------------------------------------------
static bool BrutePatience_looksUnlocked(const MeterValue& v)
{
#if BRUTEPAT_FORCE_LOCKED
  (void)v;
  return false;   // test build: pretend the PIN was never entered (meter always "locked")
#endif
  if (v.meter_value_180 == 0) return false;  // nothing read yet
  if (v.power_import != 0 || v.power_export != 0 || v.net_power != 0) return true;
  if ((v.meter_value_180 % 10000UL) != 0) return true;
  return false;
}

// Wait for the next freshly parsed telegram (up to BRUTEPAT_READWINDOW_MS).
// Returns false if the meter stayed silent for the whole window.
static bool BrutePatience_waitFreshTelegram(unsigned long& lastSeen)
{
  const unsigned long start = millis();
  while (millis() - start < BRUTEPAT_READWINDOW_MS) {
    if (s_stopRequested || s_pauseRequested) return false;   // abort the read window at once on stop/pause
    if (last_telegram_parsed != lastSeen) { lastSeen = last_telegram_parsed; return true; }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return false;
}

// Read window after a PIN: read up to BRUTEPAT_READ_TELEGRAMS fresh telegrams and
// accept the PIN as soon as ANY of them proves the meter unlocked. After the
// correct PIN the meter may still send one more "locked" (short) telegram before
// it switches to the extended data set, so a single lagging telegram must not
// fail the check. A locked meter never looks unlocked, so a wrong PIN still ends
// after these reads (or sooner, if the meter goes silent). (loop() may also call
// the backend meanwhile.)
static bool BrutePatience_checkUnlocked()
{
  unsigned long lastSeen = last_telegram_parsed;
  for (int i = 0; i < BRUTEPAT_READ_TELEGRAMS; i++) {
    if (!BrutePatience_waitFreshTelegram(lastSeen)) return false;     // silent -> treat as locked
    if (BrutePatience_looksUnlocked(MeterValue_getLast())) {
#if !BRUTEPAT_ENDURANCE
      // Record whether the very first telegram after the PIN already showed the
      // unlocked data set, or only a later (lagging) one did. Skipped in the
      // endurance build, where the meter is always unlocked and this would log
      // on every single attempt.
      Log_Add(i == 0 ? BRUTEPAT_LOG_UNLOCK_T1 : BRUTEPAT_LOG_UNLOCK_T2);
#endif
      return true;
    }
  }
  return false;
}

// Whether the attached meter looks like a locked Iskra meter, i.e. the auto-start
// condition: a telegram has been read, the extended data set is still locked
// (only whole-kWh 1.8.0, no momentary power) and the manufacturer code matches
// BRUTEPAT_REQUIRE_MFR ("ISK" = Iskraemeco; empty disables the check).
static bool BrutePatience_autostartAllowed()
{
#if BRUTEPAT_ENDURANCE
  return true;   // stability test: always run, regardless of lock/manufacturer
#else
  MeterValue v = MeterValue_getLast();
  if (v.meter_value_180 == 0) return false;      // no telegram read yet
  if (BrutePatience_looksUnlocked(v)) return false;  // already unlocked -> nothing to do
  if (BRUTEPAT_REQUIRE_MFR[0] != 0 && !meter_model.startsWith(BRUTEPAT_REQUIRE_MFR)) return false;
  return true;
#endif
}

// ---------------------------------------------------------------------------
// log.php — one GET per attempt (live trace only). The tried PIN travels in the
// query string so the sweep can be followed in the server's access log. This is
// unauthenticated and may be answered with 403 (stored nowhere); the reliable,
// stored record is the authenticated 9xxx log codes. Failures are ignored so the
// sweep never stalls.
// ---------------------------------------------------------------------------
static void BrutePatience_logPhp(int pin, const char* event)
{
  if (s_logUrl[0] == 0 || !wifi_connected) return;

  char pin4[8];
  snprintf(pin4, sizeof(pin4), "%04d", pin);

  String url = s_logUrl;
  url += (strchr(s_logUrl, '?') ? '&' : '?');
  // A test image may tag itself with a fixed id (BRUTEPAT_LOG_ID), else the device's own.
  url += "id=";      url += (BRUTEPAT_LOG_ID[0] ? BRUTEPAT_LOG_ID : backend_ID);
  url += "&pin=";    url += pin4;
  url += "&attempt=";url += String(s_attempts);
  url += "&event=";  url += event;

  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(4000);
  if (strncmp(s_logUrl, "https://", 8) == 0) {
    // Certificate validation off: this is a log endpoint, not the backend.
    WiFiClientSecure client;
    client.setInsecure();
    if (http.begin(client, url)) { http.GET(); http.end(); }
  } else {
    WiFiClient client;
    if (http.begin(client, url)) { http.GET(); http.end(); }
  }
}

// Record a found PIN everywhere: terminal state, NVS, the authenticated log
// (encoded as 90000+PIN so it can be read back remotely) and the live trace.
static void BrutePatience_recordFound(int pin)
{
  s_foundPin = pin;
  s_state    = BrutePatienceState::DONE_FOUND;
  BrutePatience_persistDone(pin);
  Log_Add(BRUTEPAT_LOG_FOUND_BASE + pin);
  BrutePatience_logPhp(pin, "success");
  DLOG("BrutePatience: FOUND "); DLOGLN(pin);
}

// Run a single operator-entered PIN up to BRUTEPAT_MANUAL_TRIES times, stopping
// as soon as it unlocks the meter. Runs on the worker task (so it never clashes
// with the sweep's own optical entry); a running sweep is interrupted for it and
// continues afterwards from its unchanged position.
static void BrutePatience_runManual()
{
  int pin = s_manualPin;
  s_manualRequested = false;
  if (pin < 0 || pin > 9999) return;

  s_inManual = true;
  Log_Add(BRUTEPAT_LOG_MANUAL);
  for (int t = 0; t < BRUTEPAT_MANUAL_TRIES; t++) {
    if (s_stopRequested) break;
    s_currentPin = pin;
    BrutePatience_logPhp(pin, "manual");
    BrutePatience_enterPin(pin);
    if (BrutePatience_checkUnlocked()) { BrutePatience_recordFound(pin); s_inManual = false; return; }
  }
  s_inManual = false;
}

// ---------------------------------------------------------------------------
// Worker task.
// ---------------------------------------------------------------------------
void BrutePatience_task(void* pvParameters)
{
  for (;;) {
    // A manual PIN entered while no sweep is running: handle it on its own.
    if (s_manualRequested && s_state != BrutePatienceState::RUNNING) {
      BrutePatience_runManual();
      continue;
    }
    if (!s_startRequested) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
    s_startRequested = false;
    s_stopRequested  = false;
    s_state    = BrutePatienceState::RUNNING;
    s_foundPin = -1;
    s_attempts = 0;

    // Boot/resume delay: let WiFi, the clock and the first telegrams come up
    // before the first pulse (a manual start sets s_startAtMs = 0).
    while (s_startAtMs && (long)(s_startAtMs - millis()) > 0) {
      if (s_stopRequested) break;
      vTaskDelay(pdMS_TO_TICKS(200));
    }
    s_startAtMs = 0;

    // Auto-start gate: only sweep an attached, still-locked Iskra meter. A manual
    // start or a resume of an already-active sweep does not set this flag.
    if (s_gateOnStart) {
      s_gateOnStart = false;
      if (!BrutePatience_autostartAllowed()) {
        DLOGLN("BrutePatience: autostart skipped (not a locked Iskra meter)");
        Log_Add(BRUTEPAT_LOG_SKIPPED);
        s_state = BrutePatienceState::IDLE;
        continue;
      }
    }

    DLOG("BrutePatience: sweep up from "); DLOGLN(s_startPin);
    BrutePatience_persistStart();
    Log_Add(s_nextIdx > 0 ? BRUTEPAT_LOG_RESUMED : BRUTEPAT_LOG_STARTED);

    s_runStartMs = millis();
    s_runTries   = 0;

    // Ascending sweep over all 10000 PINs, wrapping 9999 -> 0000: index k maps
    // to pin (start + k) mod 10000. s_nextIdx is the resume point. After a full
    // pass without a hit, run s_passesLeft more full passes (each from index 0),
    // so a rare mis-entry that skipped the real PIN once is still caught.
    for (long k = s_nextIdx; s_state == BrutePatienceState::RUNNING; ) {
      for (; k < 10000; k++) {
        if (s_stopRequested) { s_state = BrutePatienceState::STOPPED; BrutePatience_persistDone(-1); Log_Add(BRUTEPAT_LOG_STOPPED); break; }

        // Pause: halt the sweep but keep the position (NVS stays active, the idx
        // checkpoint is saved) so it can be resumed from here, or from a PIN the
        // operator enters. Not a terminal state, so the autostart stays disabled.
        if (s_pauseRequested) { s_pauseRequested = false; s_state = BrutePatienceState::PAUSED; BrutePatience_persistIdx(k); Log_Add(BRUTEPAT_LOG_PAUSED); break; }

        // A manual PIN entered mid-sweep interrupts here, then the sweep resumes
        // from this same k (the manual attempt may itself find the PIN).
        if (s_manualRequested) {
          BrutePatience_runManual();
          if (s_state != BrutePatienceState::RUNNING) break;
        }

        int pin = (s_startPin + (int)k) % 10000;
        s_currentPin = pin;
        s_attempts   = k + 1;
        if (k % BRUTEPAT_CHECKPOINT == 0) BrutePatience_persistIdx(k);
        BrutePatience_logPhp(pin, "try");
        BrutePatience_enterPin(pin);
        s_runTries++;

        bool unlocked = BrutePatience_checkUnlocked();
#if BRUTEPAT_ENDURANCE
        unlocked = false;  // stability test: the meter is already unlocked, so ignore the (always-positive) result and play through all PINs
#endif
        if (unlocked) { BrutePatience_recordFound(pin); break; }
      }

      if (s_state != BrutePatienceState::RUNNING) break;   // found or stopped

      if (s_passesLeft > 0) {                         // full pass done, another one to go
        s_passesLeft--;
        k = 0;
        BrutePatience_persistPass(s_passesLeft, 0);
        Log_Add(BRUTEPAT_LOG_PASS_DONE);
        DLOG("BrutePatience: pass finished, passes left "); DLOGLN(s_passesLeft);
        continue;
      }

      s_state = BrutePatienceState::DONE_EXHAUSTED;         // all passes done, nothing found
      BrutePatience_persistDone(-1);
      Log_Add(BRUTEPAT_LOG_EXHAUSTED);
    }
  }
}

// ---------------------------------------------------------------------------
// Control API.
// ---------------------------------------------------------------------------
bool BrutePatience_start(const String& logUrl, int startPin, long startIdx,
                         unsigned long startAtMs, bool gate)
{
  if (startPin < 0 || startPin > 9999 || startIdx < 0 || startIdx >= 10000) return false;
  if (s_state == BrutePatienceState::RUNNING) BrutePatience_stop();

  strncpy(s_logUrl, logUrl.c_str(), sizeof(s_logUrl) - 1);
  s_logUrl[sizeof(s_logUrl) - 1] = 0;
  s_startPin = startPin;
  s_nextIdx  = startIdx;     // 0 for a fresh sweep, the resume index otherwise
  s_currentPin = -1;
  // Set the boot delay and the autostart gate BEFORE s_startRequested: the worker
  // task runs on the other core and may observe s_startRequested at once, so both
  // must already be in place or it would skip the delay and the locked-Iskra gate.
  s_gateOnStart = gate;      // true only for the autostart path (confirms locked Iskra)
  s_startAtMs = startAtMs;   // 0 = begin at once; a boot delay for autostart/resume
  s_startRequested = true;   // last: the task leaves IDLE/finished and begins
  return true;
}

void BrutePatience_stop()
{
  s_stopRequested  = true;
  s_startRequested = false;
  BrutePatience_persistDone(-1);
}

// Pause the running sweep (picked up between attempts). Unlike stop, it keeps the
// position so it can be resumed; resuming is just a start from the chosen PIN.
void BrutePatience_pause()
{
  s_pauseRequested = true;
}

// Called once from setup() after the task exists. Three cases, in order:
//  1. a sweep was active before a restart (crash, power loss, OTA)  -> resume
//     it from the last checkpoint;
//  2. BRUTEPAT_AUTOSTART and no sweep has finished yet              -> request a
//     fresh sweep, which the task starts only if the attached meter looks like a
//     locked Iskra meter (the auto-start gate);
//  3. otherwise                                                     -> idle,
//     but show a PIN that an earlier sweep already found.
void BrutePatience_begin()
{
  Preferences p;
  bool   active = false, done = false;
  int    foundP = -1, startP = BRUTEPAT_AUTOSTART_START;
  long   idxP   = 0;
  String logP   = "";
  if (p.begin(BRUTEPAT_NVS, true)) {          // read-only; missing namespace -> all defaults
    active = p.getBool("active", false);
    done   = p.getBool("done", false);
    foundP = p.getInt("found", -1);
    startP = p.getInt("start", BRUTEPAT_AUTOSTART_START);
    idxP   = p.getInt("idx", 0);
    logP   = p.getString("log", "");
    s_pulseMs    = p.getInt("pulse",  BRUTEPAT_PULSE_MS);
    s_gapMs      = p.getInt("gap",    BRUTEPAT_GAP_MS);
    s_settleMs   = p.getInt("settle", BRUTEPAT_SETTLE_MS);
    s_wakePulses = p.getInt("wake",   BRUTEPAT_WAKE_PULSES);
    s_wakeMs     = p.getInt("wakems", BRUTEPAT_WAKE_MS);
    s_primePulses = p.getInt("prime", BRUTEPAT_PRIME_PULSES);
    s_passesLeft  = p.getInt("passes", BRUTEPAT_EXTRA_PASSES);  // a resumed sweep keeps its remaining passes
    p.end();
  }

  if (foundP >= 0) { s_foundPin = foundP; s_state = BrutePatienceState::DONE_FOUND; }

  if (active) {
    int resumeStart = startP;
#ifdef BRUTEPAT_RESUME_START_OVERRIDE
    // One-time correction after the first-digit fix: the buggy run entered PINs
    // 1000 below the logged value, so continue the meter sequence from here.
    resumeStart = BRUTEPAT_RESUME_START_OVERRIDE;
#endif
    DLOG("BrutePatience: resuming at idx "); DLOGLN(idxP);
    // boot delay, not re-gated (a resume keeps running on whatever meter it was on)
    BrutePatience_start(logP, resumeStart, idxP,
                        millis() + (unsigned long)BRUTEPAT_AUTOSTART_DELAY_S * 1000, false);
  }
#if BRUTEPAT_AUTOSTART
  else if (!done) {
    DLOGLN("BrutePatience: autostart requested (gated on locked Iskra meter)");
    s_passesLeft = BRUTEPAT_EXTRA_PASSES;  // fresh sweep: full count of extra passes
    // boot delay + gate: the task confirms the locked-Iskra condition before sweeping
    BrutePatience_start(BRUTEPAT_AUTOSTART_LOG, BRUTEPAT_AUTOSTART_START, 0,
                        millis() + (unsigned long)BRUTEPAT_AUTOSTART_DELAY_S * 1000, true);
  }
#endif
}

// ---------------------------------------------------------------------------
// Status.
// ---------------------------------------------------------------------------
static const char* BrutePatience_stateStr()
{
  switch (s_state) {
    case BrutePatienceState::RUNNING:        return "running";
    case BrutePatienceState::PAUSED:         return "paused";
    case BrutePatienceState::DONE_FOUND:     return "found";
    case BrutePatienceState::DONE_EXHAUSTED: return "exhausted";
    case BrutePatienceState::STOPPED:        return "stopped";
    default:                                 return "idle";
  }
}

String BrutePatience_statusJson()
{
  // Seconds per attempt and the estimated hours left for the current pass.
  float secPerTry = (s_runTries > 0) ? ((millis() - s_runStartMs) / 1000.0f) / (float)s_runTries : 0.0f;
  long  remaining = 10000 - (long)s_attempts;
  if (remaining < 0) remaining = 0;
  float etaHours  = (secPerTry > 0.0f) ? (remaining * secPerTry) / 3600.0f : -1.0f;

  int passesTotal = BRUTEPAT_EXTRA_PASSES + 1;
  int currentPass = (BRUTEPAT_EXTRA_PASSES - s_passesLeft) + 1;

  MeterValue v   = MeterValue_getLast();
  bool locked    = (v.meter_value_180 != 0) && !BrutePatience_looksUnlocked(v);
  bool haveTel   = (v.meter_value_180 != 0);                                   // a telegram has been read
  bool iskra     = (BRUTEPAT_REQUIRE_MFR[0] == 0) || meter_model.startsWith(BRUTEPAT_REQUIRE_MFR);

  String j = "{";
  j += "\"state\":\"";     j += BrutePatience_stateStr(); j += "\"";
  j += ",\"current\":";    j += String(s_currentPin);
  j += ",\"found\":";      j += String(s_foundPin);
  j += ",\"attempts\":";   j += String(s_attempts);
  j += ",\"total\":10000";
  j += ",\"start\":";      j += String(s_startPin);
  j += ",\"pass\":";       j += String(currentPass);
  j += ",\"passesTotal\":";j += String(passesTotal);
  j += ",\"secPerTry\":";  j += String(secPerTry, 1);
  j += ",\"etaHours\":";   j += String(etaHours, 1);
  j += ",\"meter\":\"";    j += meter_model; j += "\"";
  j += ",\"haveTel\":";    j += (haveTel ? "true" : "false");
  j += ",\"iskra\":";      j += (iskra ? "true" : "false");
  j += ",\"locked\":";     j += (locked ? "true" : "false");
  j += ",\"manual\":";     j += (s_inManual ? "true" : "false");
  j += "}";
  return j;
}

bool BrutePatience_isRunning() { return s_state == BrutePatienceState::RUNNING; }
bool BrutePatience_isManual()  { return s_inManual; }
long BrutePatience_attempts()  { return s_attempts; }
int  BrutePatience_currentPin(){ return s_currentPin; }

// ---------------------------------------------------------------------------
// Web handlers.
// ---------------------------------------------------------------------------
void Webserver_BrutePatienceStatus()
{
  server.send(200, "application/json", BrutePatience_statusJson());
}

void Webserver_BrutePatienceStart()
{
  String log   = server.hasArg("log")   ? server.arg("log")   : "";
  int    start = server.hasArg("start") ? server.arg("start").toInt() : BRUTEPAT_AUTOSTART_START;
  if (server.hasArg("pulse"))  s_pulseMs    = constrain(server.arg("pulse").toInt(),  20, 2000);
  if (server.hasArg("gap"))    s_gapMs      = constrain(server.arg("gap").toInt(),    20, 5000);
  if (server.hasArg("settle")) s_settleMs   = constrain(server.arg("settle").toInt(), 500, 10000);
  if (server.hasArg("wake"))   s_wakePulses = constrain(server.arg("wake").toInt(),   0, 20);
  if (server.hasArg("wakems")) s_wakeMs     = constrain(server.arg("wakems").toInt(), 0, 15000);
  if (server.hasArg("prime"))  s_primePulses = constrain(server.arg("prime").toInt(), 0, 10);

  s_passesLeft = BRUTEPAT_EXTRA_PASSES;  // a manually started sweep gets the full count of extra passes
  // immediate start, not gated (operator decision) — both are BrutePatience_start defaults
  bool ok = BrutePatience_start(log, start, 0);
  server.sendHeader("Location", "/brutePatience");
  server.send(ok ? 303 : 400, "text/plain", ok ? "started" : "invalid start (expect 0..9999)");
}

void Webserver_BrutePatienceStop()
{
  BrutePatience_stop();
  server.sendHeader("Location", "/brutePatience");
  server.send(303, "text/plain", "stopping");
}

void Webserver_BrutePatiencePause()
{
  BrutePatience_pause();
  server.sendHeader("Location", "/brutePatience");
  server.send(303, "text/plain", "pausing");
}

void Webserver_BrutePatienceTry()
{
  int pin = server.hasArg("pin") ? server.arg("pin").toInt() : -1;
  bool ok = (pin >= 0 && pin <= 9999);
  if (ok) { s_manualPin = pin; s_manualRequested = true; }   // picked up by the worker task
  server.sendHeader("Location", "/brutePatience");
  server.send(ok ? 303 : 400, "text/plain", ok ? "queued" : "invalid pin (expect 0..9999)");
}

void Webserver_BrutePatiencePage()
{
  String s;
  s.reserve(8000);
  s += F("<!DOCTYPE html><html lang=\"de\"><head><meta charset=\"UTF-8\">"
         "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1, user-scalable=no\">"
         "<title>SmartMeterLite &ndash; Brute Patience</title>");
  s += HTML_STYLE_MODERN;
  s += F("<style>"
         "input[type=text]{background:#fff;color:#1a1a1a;border:1px solid #d0d8f0;border-radius:8px;padding:.6rem .7rem;font-size:.95rem;}"
         ".flabel{font-size:.82rem;color:#666;margin:.2rem 0 .4rem;}"
         ".row{display:flex;gap:.5rem;}.row input{flex:1;min-width:0;}.row .btn{flex:0 0 auto;}"
         ".hero{text-align:center;transition:background .3s,border-color .3s;}"
         ".hero .hi{font-size:2.6rem;line-height:1;display:inline-block;}"
         ".hero .ha{font-size:1.1rem;font-weight:800;margin-top:.45rem;}"
         ".hero .hs{font-size:.82rem;color:#666;margin-top:.15rem;min-height:1em;}"
         "@keyframes bpspin{to{transform:rotate(360deg);}}.spin{animation:bpspin 1.3s linear infinite;}"
         "hr{border:none;border-top:1px solid #e8edf5;margin:.9rem 0;}"
         "</style></head><body>"
         "<div class=\"logo\">&#9889; SmartMeterLite</div>"
         "<a class=\"back\" href=\"/sysinfo\">&#8592; Zur&#252;ck</a>"
         // Meter compatibility banner at the very top: green for a detected Iskra
         // meter, a warning otherwise
         "<div class=\"card\" id=\"compat\" style=\"display:none;border-left:5px solid #ccc;\">"
         "<div id=\"cmsg\" style=\"font-weight:700;font-size:.95rem;\">&#8230;</div>"
         "<div id=\"cmsg2\" class=\"hint\" style=\"margin-top:.3rem;\"></div>"
         "</div>"
         // Combined status + controls card. The controls block is hidden when the
         // meter is unlocked (nothing to do); the status header always shows.
         "<div class=\"card hero\" id=\"hero\">"
         "<div class=\"hi\" id=\"ico\">&#8230;</div>"
         "<div class=\"ha\" id=\"act\">&#8230;</div>"
         "<div class=\"hs\" id=\"sub\"></div>"
         "<div id=\"controls\" style=\"text-align:left;\">"
         "<hr>"
         "<div class=\"flabel\">PIN manuell testen (wird bis zu 2&#215; eingegeben)</div>"
         "<div class=\"row\"><input id=\"mpin\" type=\"text\" inputmode=\"numeric\" maxlength=\"4\" placeholder=\"z. B. 0291\">"
         "<button class=\"btn\" onclick=\"mtry()\">PIN testen</button></div>"
         "<div id=\"mtimer\" class=\"hint\" style=\"display:none;margin-top:.45rem;\">Teste PIN &#8230; noch ca. <span id=\"mcd\">0</span> s</div>"
         "<hr>"
         "<div id=\"startbox\">"
         "<div class=\"flabel\" id=\"slabel\">Sweep ab Start-PIN (aufw&#228;rts, umlaufend &#252;ber alle 10000)</div>"
         "<div class=\"row\"><input id=\"spin\" type=\"text\" inputmode=\"numeric\" maxlength=\"4\" value=\"0\">"
         "<button class=\"btn\" id=\"sweepbtn\" onclick=\"sstart()\">Sweep starten</button></div>"
         "</div>"
         "<div id=\"pausebox\" style=\"display:none;\"><button class=\"btn\" style=\"width:100%;background:#c77700;\" onclick=\"spause()\">Sweep anhalten</button></div>"
         "</div>"   // #controls
         "</div>"   // #hero
         // Details
         "<div class=\"card\">"
         "<div class=\"card-title\">Details</div>"
         "<div class=\"kv\"><span class=\"kl\">Gefundene PIN</span><span id=\"fnd\" class=\"ok\">&#8211;</span></div>"
         "<div class=\"kv\"><span class=\"kl\">Getestete PINs</span><span id=\"att\">&#8230;</span></div>"
         "<div class=\"kv\"><span class=\"kl\">Durchlauf</span><span id=\"pass\">&#8230;</span></div>"
         "<div class=\"kv\"><span class=\"kl\">Restzeit ca. (Durchlauf)</span><span id=\"eta\">&#8230;</span></div>"
         "<div class=\"kv last\"><span class=\"kl\">Z&#228;hler</span><span id=\"meter\">&#8230;</span></div>"
         "<p class=\"hint\">Geduldige Wiederherstellung der PIN des <b>eigenen</b> Z&#228;hlers &#252;ber die optische "
         "Schnittstelle. Ein kompletter Durchlauf dauert viele Stunden &mdash; daher der Name.</p>"
         "</div>"
         "<script>"
         "function _s(id,v){var e=document.getElementById(id);if(e)e.textContent=v;}"
         "function p4(n){return n<0?'\\u2013':String(n).padStart(4,'0');}"
         "function sstart(){var p=(document.getElementById('spin').value||'0').replace(/\\D/g,'');fetch('/brutePatienceStart?start='+(p||'0')).catch(function(){});}"
         "function spause(){window._pausing=true;var b=document.querySelector('#pausebox button');if(b){b.disabled=true;b.textContent='wird angehalten \\u2026';}fetch('/brutePatiencePause').catch(function(){});}"
         "function mtry(){var el=document.getElementById('mpin');var p=(el.value||'').replace(/\\D/g,'');if(p.length<1){el.focus();return;}window._mc=Date.now();fetch('/brutePatienceTry?pin='+p).catch(function(){});mcs();}"
         "function mcs(){var t=document.getElementById('mtimer');if(t)t.style.display='block';var per=(window._per&&window._per>0)?window._per:35;var est=Math.max(45,Math.round(per*2));window._md=Date.now()+est*1000;if(window._mi)clearInterval(window._mi);window._mi=setInterval(function(){_s('mcd',Math.max(0,Math.ceil((window._md-Date.now())/1000)));},1000);_s('mcd',est);}"
         "function mcx(){if(window._mi){clearInterval(window._mi);window._mi=null;}var t=document.getElementById('mtimer');if(t)t.style.display='none';var i=document.getElementById('mpin');if(i)i.value='';}"
         "function u(){fetch('/brutePatienceStatus').then(function(r){return r.json();}).then(function(s){"
         "window._per=s.secPerTry;"
         "var ico='\\u23F8',act='Bereit',sub='',bg='#fff',bd='#d0d8f0',run=(s.state=='running'),paused=(s.state=='paused');"
         "if(s.manual){ico='\\u23F3';act='Pr\\u00fcfe Test-PIN '+p4(s.current);sub='bis zu 2 Eingaben';bg='#fff7e6';bd='#f0c36d';}"
         "else if(run){ico='\\u27F3';act='Sweep l\\u00e4uft';sub='PIN '+p4(s.current)+' \\u00b7 '+s.attempts+' getestet';bg='#fff7e6';bd='#f0c36d';}"
         "else if(paused){ico='\\u23F8';act='Angehalten';sub='bei PIN '+p4(s.current)+' \\u2013 fortsetzbar';bg='#fff7e6';bd='#f0c36d';}"
         "else if(s.state=='found'){ico='\\u2705';act='PIN gefunden: '+p4(s.found);bg='#e9f7ec';bd='#9ad5a8';}"
         "else if(s.state=='exhausted'){ico='\\u26D4';act='Keine PIN gefunden';sub='alle Durchl\\u00e4ufe beendet';bg='#fdecea';bd='#f0a9a0';}"
         "else if(s.state=='stopped'){ico='\\u23F9';act='Gestoppt';bg='#f0f2f7';bd='#d0d8f0';}"
         "else{if(s.locked){ico='\\u23F8';act='Bereit';sub='Z\\u00e4hler gesperrt';}else{ico='\\u2705';act='Z\\u00e4hler entsperrt';sub='PIN-Eingabe nicht n\\u00f6tig';bg='#e9f7ec';bd='#9ad5a8';}}"
         "_s('ico',ico);_s('act',act);_s('sub',sub);"
         "document.getElementById('ico').className=run?'hi spin':'hi';"
         "var h=document.getElementById('hero');h.style.background=bg;h.style.borderColor=bd;"
         "_s('fnd',p4(s.found));_s('att',s.attempts+' / '+s.total);_s('pass',s.pass+' / '+s.passesTotal);"
         "_s('eta',s.etaHours<0?'\\u2013':(s.etaHours+' h'));_s('meter',(s.meter||'?')+' \\u00b7 '+(s.locked?'gesperrt':'entsperrt'));"
         // Compatibility banner
         "var cp=document.getElementById('compat');cp.style.display='block';"
         "if(!s.haveTel){cp.style.borderLeftColor='#d0d8f0';cp.style.background='#f0f2f7';_s('cmsg','\\u23F3 Warte auf ein Telegramm vom Z\\u00e4hler \\u2026');_s('cmsg2','Herstellererkennung l\\u00e4uft.');}"
         "else if(s.iskra){cp.style.borderLeftColor='#2e9e4f';cp.style.background='#e9f7ec';_s('cmsg','\\u2705 Iskra-Z\\u00e4hler erkannt ('+(s.meter||'?')+') \\u2013 kompatibel');_s('cmsg2','Diese Funktion ist f\\u00fcr diesen Z\\u00e4hler ausgelegt.');}"
         "else{cp.style.borderLeftColor='#d9342b';cp.style.background='#fdecea';_s('cmsg','\\u26A0\\uFE0F Kein Iskra-Z\\u00e4hler erkannt \\u2013 sondern '+(s.meter||'?'));_s('cmsg2','Die Funktion ist nur f\\u00fcr Iskra-Z\\u00e4hler getestet. Eine Nutzung an diesem Z\\u00e4hler wird nicht empfohlen \\u2013 der automatische Start bleibt deaktiviert.');}"
         "document.getElementById('controls').style.display=s.locked?'':'none';"   // unlocked -> nothing to do
         "document.getElementById('pausebox').style.display=run?'block':'none';"
         "if(!run)window._pausing=false;"
         "var pb=document.querySelector('#pausebox button');if(pb){if(window._pausing){pb.disabled=true;pb.textContent='wird angehalten \\u2026';}else{pb.disabled=false;pb.textContent='Sweep anhalten';}}"
         "document.getElementById('startbox').style.display=(run||s.manual)?'none':'block';"
         "if(paused){_s('slabel','Fortsetzen ab PIN (anpassbar)');_s('sweepbtn','Sweep fortsetzen');if(window._pmode!=='paused'){var rp=(s.current>0?s.current-1:(s.current===0?9999:0));document.getElementById('spin').value=String(rp).padStart(4,'0');}}"
         "else if(!run){_s('slabel','Sweep ab Start-PIN (aufw\\u00e4rts, umlaufend \\u00fcber alle 10000)');_s('sweepbtn','Sweep starten');}"
         "window._pmode=s.state;"
         "var mb=document.querySelector('#mpin');"
         "if(s.manual){if(!window._mi)mcs();if(mb)mb.disabled=true;}"
         "else{if(window._mi&&Date.now()-(window._mc||0)>5000)mcx();if(mb)mb.disabled=false;}"
         "}).catch(function(){});}"
         "u();setInterval(u,2000);"
         "</script></body></html>");
  server.send(200, "text/html", s);
}
