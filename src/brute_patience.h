#pragma once
// ---------------------------------------------------------------------------
// brute_patience — optical PIN recovery for the operator's own Iskraemeco MT631.
//
// "Brute Patience" (formerly "PIN brute force"): a slow, patient recovery of the
// 4-digit PIN of one's OWN meter over its optical interface. It drives the IR
// LED on TX_PIN to type 4-digit PINs (short light pulses increment a digit, a
// ~3 s pause auto-advances to the next digit) and watches the pushed telegram:
// while the PIN protects the extended data set the meter sends only whole-kWh
// 1.8.0 and no momentary power, so a telegram that carries 1.7.0 or a sub-kWh
// 1.8.0 means the PIN just unlocked it. A full sweep takes many hours — hence
// the name; it is a legitimate self-service recovery, not an attack.
//
// Runs in its own FreeRTOS task so a full sweep survives without a browser open.
// It holds Sema_Serial only for the brief pulses, so telegramTask keeps reading
// and loop() keeps serving the web UI and calling the backend.
//
// Only for the operator's own meter. Milestones are recorded through the
// authenticated log (device_logs) as 9xxx codes; the found PIN is additionally
// encoded as code 90000+PIN so it can be read back remotely without the
// operator being on the device's own network.
// ---------------------------------------------------------------------------
#include <Arduino.h>

enum class BrutePatienceState : uint8_t {
  IDLE,            // never started
  RUNNING,         // sweeping
  PAUSED,          // halted by the user, can be resumed from its position
  DONE_FOUND,      // a PIN unlocked the meter
  DONE_EXHAUSTED,  // swept the whole range, nothing unlocked
  STOPPED          // stopped by the user
};

// Worker task (created once in setup(); idles until BrutePatience_start()).
void BrutePatience_task(void* pvParameters);

// Resume a sweep that was active before a restart, or auto-start a fresh sweep
// when the attached meter looks like a locked Iskra meter (call once in setup(),
// after the task has been created).
void BrutePatience_begin();

// Begin an ascending wrap-around sweep over all 10000 PINs starting at startPin
// (startPin, startPin+1, ... 9999, 0000, ... startPin-1). startIdx is the resume
// index (0 = from the beginning). logUrl may be empty. A running sweep is
// replaced. Returns false on an invalid argument.
bool BrutePatience_start(const String& logUrl, int startPin, long startIdx = 0,
                         unsigned long startAtMs = 0, bool gate = false);

// Ask the running sweep to stop (picked up between attempts).
void BrutePatience_stop();

// Ask the running sweep to pause (keeps its position so it can be resumed).
void BrutePatience_pause();

// Status for the web UI (JSON) and the control/status HTML page.
String BrutePatience_statusJson();

// Lightweight accessors for the start-page status tile (no JSON parsing needed).
bool BrutePatience_isRunning();   // a sweep is actively running
bool BrutePatience_isManual();    // a manual PIN is being typed/checked right now
long BrutePatience_attempts();    // PINs tried in the current pass
int  BrutePatience_currentPin();  // PIN currently / last tried (-1 if none)

// Web handlers, registered in Webserver_UrlConfig().
void Webserver_BrutePatiencePage();    // /brutePatience        status + start/stop/manual form
void Webserver_BrutePatienceStart();   // /brutePatienceStart   ?log=&start=
void Webserver_BrutePatienceStop();    // /brutePatienceStop
void Webserver_BrutePatiencePause();   // /brutePatiencePause   (halt, keep position)
void Webserver_BrutePatienceStatus();  // /brutePatienceStatus  (JSON)
void Webserver_BrutePatienceTry();     // /brutePatienceTry     ?pin=NNNN  (manual PIN, up to N tries)
