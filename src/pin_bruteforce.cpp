#include "pin_bruteforce.h"
#include "app_globals.h"
#include "serial_scan.h"
#include "meter_value.h"
#include "telegram.h"   // last_telegram_parsed
#include "debug_log.h"
#include "pin_bruteforce_config.h"
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>

// ---------------------------------------------------------------------------
// Timing — defaults tuned for the Iskraemeco MT631 (MS2020 base meter):
//   - a short light pulse increments the shown digit by one,
//   - after ~3 s with no pulse the meter auto-advances to the next digit,
//   - after the 4th digit's wait the PIN is checked; a wrong PIN just returns
//     the display to its initial state (no lockout, no growing delay).
// All of these are overridable per sweep via query args, because the second
// test meter may need different values.
// ---------------------------------------------------------------------------
#define PINBRUTE_LED_ON        LOW    // TX level that lights the IR LED (active-low driver)
#define PINBRUTE_PULSE_MS      300    // length of one light pulse (100 ms was too short for the MT631 to register; 300 ms verified on a real MT631)
#define PINBRUTE_GAP_MS        400    // pause between two pulses of the same digit (matches the PIN Assistant default)
#define PINBRUTE_SETTLE_MS     3200   // wait that makes the meter advance to the next digit
#define PINBRUTE_WAKE_PULSES   1      // pulses to bring up the PIN prompt from the initial display
#define PINBRUTE_WAKE_MS       3500   // wait after the wake pulse(s) for the display test + prompt
#define PINBRUTE_POSTCHECK_MS  1000   // settle after the 4th digit before reading the telegram
#define PINBRUTE_READWINDOW_MS 6000   // max wait for one fresh telegram in the read window
#define PINBRUTE_CONFIRM       2      // consecutive "unlocked" telegrams needed to declare success

// ---------------------------------------------------------------------------
// State (read from the web handler on the other core, hence volatile).
// ---------------------------------------------------------------------------
static volatile PinBruteState s_state = PinBruteState::IDLE;
static volatile bool s_stopRequested  = false;
static volatile int  s_currentPin     = -1;  // PIN currently / last tried
static volatile int  s_foundPin       = -1;  // PIN that unlocked the meter, -1 if none
static volatile long s_attempts       = 0;   // PINs tried in this sweep
static volatile int  s_startPin       = 5000;  // sweep goes UP from here, wrapping 9999 -> 0000, over all 10000 PINs
static volatile long s_nextIdx        = 0;     // next index into the wrap sequence (0..9999); the resume point

// Config for the current sweep (only written while IDLE/stopped -> no lock needed).
static char s_logUrl[200] = {0};
static int  s_pulseMs     = PINBRUTE_PULSE_MS;
static int  s_gapMs       = PINBRUTE_GAP_MS;
static int  s_settleMs    = PINBRUTE_SETTLE_MS;
static int  s_wakePulses  = PINBRUTE_WAKE_PULSES;
static int  s_wakeMs      = PINBRUTE_WAKE_MS;

// A start is handed to the task through this flag so the sweep always runs on
// the worker task, never on the web-server core.
static volatile bool s_startRequested = false;

// If >0, the task waits until this millis() before the sweep begins — used for
// the autostart/resume boot delay so WiFi, the clock and the first telegrams
// are up. A manual start from /pinBrute sets it to 0 (begin at once).
static volatile unsigned long s_startAtMs = 0;

// ---------------------------------------------------------------------------
// Persistence — a separate NVS namespace (not IotWebConf's and not RTC memory,
// so the storage layout is untouched), so a restart mid-sweep resumes where it
// left off. Checkpointed every few PINs to spare the flash; cleared when the
// sweep finishes, finds a PIN or is stopped.
// ---------------------------------------------------------------------------
#define PINBRUTE_NVS           "pinbrute3"  // bumped again in 1.4.10 (ascending wrap-around order) so devices start fresh instead of resuming an older sweep
#define PINBRUTE_CHECKPOINT    10     // write the current PIN to NVS every N attempts

static void PinBrute_persistStart()
{
  Preferences p;
  if (!p.begin(PINBRUTE_NVS, false)) return;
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
  p.end();
}

static void PinBrute_persistIdx(long idx)
{
  Preferences p;
  if (!p.begin(PINBRUTE_NVS, false)) return;
  p.putInt("idx", (int)idx);
  p.end();
}

// Terminal state: the sweep stops (found / exhausted / stopped). "done" keeps
// the autostart from starting the same sweep again on the next boot; "found"
// (>= 0) survives a restart so /pinBrute still shows the result.
static void PinBrute_persistDone(int found)
{
  Preferences p;
  if (!p.begin(PINBRUTE_NVS, false)) return;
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
static void PinBrute_pulse(int ms)
{
  xSemaphoreTake(Sema_Serial, portMAX_DELAY);
  mySerial.end();
  pinMode(TX_PIN, OUTPUT);
  digitalWrite(TX_PIN, PINBRUTE_LED_ON);
  delay(ms);
  digitalWrite(TX_PIN, !PINBRUTE_LED_ON);
  mySerial.begin(SerialScan_getActiveBaud(), SerialScan_getActiveConfig(), RX_PIN, TX_PIN);
  xSemaphoreGive(Sema_Serial);
}

// ---------------------------------------------------------------------------
// Type one 4-digit PIN: wake the prompt, then for each digit send that many
// pulses and let the meter auto-advance. Digit 0 = no pulses, just the wait.
// ---------------------------------------------------------------------------
static void PinBrute_enterPin(int pin)
{
  const int d[4] = { (pin / 1000) % 10, (pin / 100) % 10, (pin / 10) % 10, pin % 10 };

  for (int i = 0; i < s_wakePulses; i++) {
    PinBrute_pulse(s_pulseMs);
    if (i + 1 < s_wakePulses) vTaskDelay(pdMS_TO_TICKS(s_gapMs));
  }
  vTaskDelay(pdMS_TO_TICKS(s_wakeMs));

  for (int k = 0; k < 4; k++) {
    for (int p = 0; p < d[k]; p++) {
      PinBrute_pulse(s_pulseMs);
      vTaskDelay(pdMS_TO_TICKS(s_gapMs));   // gap after each pulse; the long wait below advances the digit
    }
    vTaskDelay(pdMS_TO_TICKS(s_settleMs));
  }
  vTaskDelay(pdMS_TO_TICKS(PINBRUTE_POSTCHECK_MS));
}

// ---------------------------------------------------------------------------
// A telegram that proves the extended data set is unlocked: momentary power is
// present, or 1.8.0 is no longer a whole-kWh multiple (10000 * 0.1 Wh = 1 kWh).
// ---------------------------------------------------------------------------
static bool PinBrute_looksUnlocked(const MeterValue& v)
{
  if (v.meter_value_180 == 0) return false;  // nothing read yet
  if (v.power_import != 0 || v.power_export != 0 || v.net_power != 0) return true;
  if ((v.meter_value_180 % 10000UL) != 0) return true;
  return false;
}

// Wait for the next freshly parsed telegram (up to PINBRUTE_READWINDOW_MS).
// Returns false if the meter stayed silent for the whole window.
static bool PinBrute_waitFreshTelegram(unsigned long& lastSeen)
{
  const unsigned long start = millis();
  while (millis() - start < PINBRUTE_READWINDOW_MS) {
    if (s_stopRequested) return false;
    if (last_telegram_parsed != lastSeen) { lastSeen = last_telegram_parsed; return true; }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return false;
}

// Read window after a PIN: let telegramTask read at least one fresh telegram
// (loop() may also call the backend meanwhile). A locked meter is settled with
// a single telegram; only a candidate unlock is confirmed over several.
static bool PinBrute_checkUnlocked()
{
  unsigned long lastSeen = last_telegram_parsed;
  if (!PinBrute_waitFreshTelegram(lastSeen)) return false;       // silent -> treat as locked
  if (!PinBrute_looksUnlocked(MeterValue_getLast())) return false;

  for (int i = 1; i < PINBRUTE_CONFIRM; i++) {                   // candidate -> confirm
    if (!PinBrute_waitFreshTelegram(lastSeen)) return false;
    if (!PinBrute_looksUnlocked(MeterValue_getLast())) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// log.php — one GET per attempt (and one on success). The tried PIN travels in
// the query string, as requested, so the sweep can be followed and resumed.
// Plain HTTP only (test tool); failures are ignored so the sweep never stalls.
// ---------------------------------------------------------------------------
static void PinBrute_logPhp(int pin, const char* event)
{
  if (s_logUrl[0] == 0 || !wifi_connected) return;

  char pin4[8];
  snprintf(pin4, sizeof(pin4), "%04d", pin);

  String url = s_logUrl;
  url += (strchr(s_logUrl, '?') ? '&' : '?');
  url += "id=";      url += backend_ID;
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

// ---------------------------------------------------------------------------
// Worker task.
// ---------------------------------------------------------------------------
void PinBrute_task(void* pvParameters)
{
  for (;;) {
    if (!s_startRequested) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
    s_startRequested = false;
    s_stopRequested  = false;
    s_state    = PinBruteState::RUNNING;
    s_foundPin = -1;
    s_attempts = 0;

    // Boot/resume delay: let WiFi, the clock and the first telegrams come up
    // before the first pulse (a manual start sets s_startAtMs = 0).
    while (s_startAtMs && (long)(s_startAtMs - millis()) > 0) {
      if (s_stopRequested) break;
      vTaskDelay(pdMS_TO_TICKS(200));
    }
    s_startAtMs = 0;

    DLOG("PinBrute: sweep up from "); DLOGLN(s_startPin);
    PinBrute_persistStart();

    // Ascending sweep over all 10000 PINs, wrapping 9999 -> 0000: index k maps
    // to pin (start + k) mod 10000. s_nextIdx is the resume point.
    for (long k = s_nextIdx; k < 10000; k++) {
      if (s_stopRequested) { s_state = PinBruteState::STOPPED; PinBrute_persistDone(-1); break; }

      int pin = (s_startPin + (int)k) % 10000;
      s_currentPin = pin;
      s_attempts   = k + 1;
      if (k % PINBRUTE_CHECKPOINT == 0) PinBrute_persistIdx(k);
      PinBrute_logPhp(pin, "try");
      PinBrute_enterPin(pin);

      if (PinBrute_checkUnlocked()) {
        s_foundPin = pin;
        s_state    = PinBruteState::DONE_FOUND;
        PinBrute_persistDone(pin);
        PinBrute_logPhp(pin, "success");
        DLOG("PinBrute: FOUND "); DLOGLN(pin);
        break;
      }
    }

    if (s_state == PinBruteState::RUNNING) { s_state = PinBruteState::DONE_EXHAUSTED; PinBrute_persistDone(-1); }
  }
}

// ---------------------------------------------------------------------------
// Control API.
// ---------------------------------------------------------------------------
bool PinBrute_start(const String& logUrl, int startPin, long startIdx)
{
  if (startPin < 0 || startPin > 9999 || startIdx < 0 || startIdx >= 10000) return false;
  if (s_state == PinBruteState::RUNNING) PinBrute_stop();

  strncpy(s_logUrl, logUrl.c_str(), sizeof(s_logUrl) - 1);
  s_logUrl[sizeof(s_logUrl) - 1] = 0;
  s_startPin = startPin;
  s_nextIdx  = startIdx;     // 0 for a fresh sweep, the resume index otherwise
  s_currentPin = -1;
  s_startAtMs = 0;           // begin at once; PinBrute_begin() overrides for the boot delay
  s_startRequested = true;   // the task leaves IDLE/finished and begins
  return true;
}

void PinBrute_stop()
{
  s_stopRequested  = true;
  s_startRequested = false;
  PinBrute_persistDone(-1);
}

// Called once from setup() after the task exists. Three cases, in order:
//  1. a sweep was active before a restart (crash, power loss, OTA)  -> resume
//     it from the last checkpoint;
//  2. PINBRUTE_AUTOSTART and no sweep has finished yet              -> start a
//     fresh sweep (for when you are not on the devices' network);
//  3. otherwise                                                     -> idle,
//     but show a PIN that an earlier sweep already found.
void PinBrute_begin()
{
  Preferences p;
  bool   active = false, done = false;
  int    foundP = -1, startP = PINBRUTE_AUTOSTART_START;
  long   idxP   = 0;
  String logP   = "";
  if (p.begin(PINBRUTE_NVS, true)) {          // read-only; missing namespace -> all defaults
    active = p.getBool("active", false);
    done   = p.getBool("done", false);
    foundP = p.getInt("found", -1);
    startP = p.getInt("start", PINBRUTE_AUTOSTART_START);
    idxP   = p.getInt("idx", 0);
    logP   = p.getString("log", "");
    s_pulseMs    = p.getInt("pulse",  PINBRUTE_PULSE_MS);
    s_gapMs      = p.getInt("gap",    PINBRUTE_GAP_MS);
    s_settleMs   = p.getInt("settle", PINBRUTE_SETTLE_MS);
    s_wakePulses = p.getInt("wake",   PINBRUTE_WAKE_PULSES);
    s_wakeMs     = p.getInt("wakems", PINBRUTE_WAKE_MS);
    p.end();
  }

  if (foundP >= 0) { s_foundPin = foundP; s_state = PinBruteState::DONE_FOUND; }

  if (active) {
    DLOG("PinBrute: resuming at idx "); DLOGLN(idxP);
    PinBrute_start(logP, startP, idxP);
    s_startAtMs = millis() + (unsigned long)PINBRUTE_AUTOSTART_DELAY_S * 1000;
  }
#if PINBRUTE_AUTOSTART
  else if (!done) {
    DLOGLN("PinBrute: autostart");
    PinBrute_start(PINBRUTE_AUTOSTART_LOG, PINBRUTE_AUTOSTART_START, 0);
    s_startAtMs = millis() + (unsigned long)PINBRUTE_AUTOSTART_DELAY_S * 1000;
  }
#endif
}

// ---------------------------------------------------------------------------
// Status.
// ---------------------------------------------------------------------------
static const char* PinBrute_stateStr()
{
  switch (s_state) {
    case PinBruteState::RUNNING:        return "running";
    case PinBruteState::DONE_FOUND:     return "found";
    case PinBruteState::DONE_EXHAUSTED: return "exhausted";
    case PinBruteState::STOPPED:        return "stopped";
    default:                            return "idle";
  }
}

String PinBrute_statusJson()
{
  String j = "{";
  j += "\"state\":\"";   j += PinBrute_stateStr(); j += "\"";
  j += ",\"current\":";  j += String(s_currentPin);
  j += ",\"found\":";    j += String(s_foundPin);
  j += ",\"attempts\":"; j += String(s_attempts);
  j += ",\"total\":10000";
  j += ",\"start\":";    j += String(s_startPin);
  j += "}";
  return j;
}

// ---------------------------------------------------------------------------
// Web handlers.
// ---------------------------------------------------------------------------
void Webserver_PinBruteStatus()
{
  server.send(200, "application/json", PinBrute_statusJson());
}

void Webserver_PinBruteStart()
{
  String log   = server.hasArg("log")   ? server.arg("log")   : "";
  int    start = server.hasArg("start") ? server.arg("start").toInt() : PINBRUTE_AUTOSTART_START;
  if (server.hasArg("pulse"))  s_pulseMs    = constrain(server.arg("pulse").toInt(),  20, 2000);
  if (server.hasArg("gap"))    s_gapMs      = constrain(server.arg("gap").toInt(),    20, 5000);
  if (server.hasArg("settle")) s_settleMs   = constrain(server.arg("settle").toInt(), 500, 10000);
  if (server.hasArg("wake"))   s_wakePulses = constrain(server.arg("wake").toInt(),   0, 20);
  if (server.hasArg("wakems")) s_wakeMs     = constrain(server.arg("wakems").toInt(), 0, 15000);

  bool ok = PinBrute_start(log, start, 0);
  server.sendHeader("Location", "/pinBrute");
  server.send(ok ? 303 : 400, "text/plain", ok ? "started" : "invalid start (expect 0..9999)");
}

void Webserver_PinBruteStop()
{
  PinBrute_stop();
  server.sendHeader("Location", "/pinBrute");
  server.send(303, "text/plain", "stopping");
}

void Webserver_PinBrutePage()
{
  String html;
  html.reserve(4096);
  html += F(
    "<!DOCTYPE html><html lang='de'><head><meta charset='UTF-8'>"
    "<meta name='viewport' content='width=device-width, initial-scale=1.0'>"
    "<title>PIN Brute Force (Test)</title><style>"
    "body{font-family:-apple-system,Segoe UI,sans-serif;background:#111;color:#eee;margin:0;padding:16px;}"
    "h1{font-size:1rem;color:#ff8a3d;}.warn{background:#3a1a1a;border:1px solid #6a2a2a;border-radius:8px;"
    "padding:8px 10px;font-size:.8rem;color:#ffb0a0;margin:10px 0;}"
    ".card{background:#1b1b1b;border:1px solid #333;border-radius:10px;padding:12px;margin:10px 0;max-width:460px;}"
    "label{display:block;font-size:.72rem;color:#aaa;margin:8px 0 2px;}"
    "input{width:100%;background:#222;color:#eee;border:1px solid #444;border-radius:6px;padding:6px 8px;font-size:.9rem;}"
    "button{font-size:.9rem;font-weight:700;border:0;border-radius:8px;padding:8px 14px;margin-top:10px;cursor:pointer;}"
    ".go{background:#1a6b3a;color:#fff;}.stop{background:#99331a;color:#fff;margin-left:8px;}"
    "a{color:#9fcfff;font-size:.75rem;} .big{font-size:1.4rem;font-weight:700;} .ok{color:#5ad16a;} .mut{color:#888;}"
    "table{width:100%;border-collapse:collapse;font-size:.85rem;}td{padding:3px 0;}td:last-child{text-align:right;}"
    "</style></head><body>"
    "<h1>&#128274; PIN Brute Force &mdash; Testwerkzeug</h1>"
    "<div class='warn'>Nur f&#252;r den eigenen Z&#228;hler. Tippt PINs &#252;ber die optische Schnittstelle. "
    "Backend-Calls und Webserver laufen w&#228;hrenddessen normal weiter.</div>"
    "<div class='card'><table>"
    "<tr><td>Status</td><td id='st' class='big'>&#8230;</td></tr>"
    "<tr><td>Aktuelle PIN</td><td id='cur' class='big'>&#8230;</td></tr>"
    "<tr><td>Gefundene PIN</td><td id='fnd' class='big ok'>&#8211;</td></tr>"
    "<tr><td>Versuche</td><td id='att' class='mut'>&#8230;</td></tr>"
    "</table></div>"
    "<div class='card'>"
    "<form action='/pinBruteStart' method='get'>"
    "<label>log.php URL (http, optional &mdash; PIN wird als ?pin=... angeh&#228;ngt)</label>"
    "<input name='log' placeholder='http://example.com/log.php'>"
    "<label>Start-PIN (aufw&#228;rts, umlaufend &#252;ber alle 10000)</label><input name='start' value='5000'>"
    "<button class='go' type='submit'>Start</button>"
    "</form>"
    "<form action='/pinBruteStop' method='get' style='display:inline'>"
    "<button class='stop' type='submit'>Stop</button></form>"
    "</div>"
    "<p><a href='/'>&#8592; Zur&#252;ck</a> &nbsp; <a href='/PinAssistantDeluxe'>PIN Assistant (manuell)</a></p>"
    "<script>"
    "function u(){fetch('/pinBruteStatus').then(r=>r.json()).then(s=>{"
    "document.getElementById('st').textContent=s.state;"
    "document.getElementById('cur').textContent=s.current<0?'\\u2013':String(s.current).padStart(4,'0');"
    "document.getElementById('fnd').textContent=s.found<0?'\\u2013':String(s.found).padStart(4,'0');"
    "document.getElementById('att').textContent=s.attempts+' / '+s.total;"
    "}).catch(()=>{});}"
    "u();setInterval(u,2000);"
    "</script></body></html>");
  server.send(200, "text/html", html);
}
