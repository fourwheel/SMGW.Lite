#pragma once
// ---------------------------------------------------------------------------
// pin_bruteforce — TEST-ONLY optical PIN brute force for the Iskraemeco MT631.
//
// Experimental tool, not part of a release. It drives the IR LED on TX_PIN to
// type 4-digit PINs on the meter's optical interface (short light pulses to
// increment a digit, a ~3 s pause auto-advances to the next digit) and watches
// the pushed telegram: while the PIN protects the extended data set the meter
// sends only whole-kWh 1.8.0 and no momentary power, so a telegram that carries
// 1.7.0 or a sub-kWh 1.8.0 means the PIN just unlocked it.
//
// Runs in its own FreeRTOS task so a full sweep (hours to days) survives without
// a browser open. It holds Sema_Serial only for the brief pulses, so telegramTask
// keeps reading and loop() keeps serving the web UI and calling the backend.
//
// Only for the operator's own meter. The tried PIN is sent to the configured
// log.php as a GET parameter, so the sweep can be followed and resumed.
// ---------------------------------------------------------------------------
#include <Arduino.h>

enum class PinBruteState : uint8_t {
  IDLE,            // never started
  RUNNING,         // sweeping
  DONE_FOUND,      // a PIN unlocked the meter (see PinBrute_foundPin)
  DONE_EXHAUSTED,  // swept the whole range, nothing unlocked
  STOPPED          // stopped by the user
};

// Worker task (created once in setup(); idles until PinBrute_start()).
void PinBrute_task(void* pvParameters);

// Resume a sweep that was active before a restart (call once in setup(),
// after the task has been created).
void PinBrute_begin();

// Begin a sweep from fromPin down to toPin (inclusive). logUrl may be empty.
// A sweep already running is replaced. Returns false on an invalid range.
bool PinBrute_start(const String& logUrl, int fromPin, int toPin);

// Ask the running sweep to stop (picked up between attempts).
void PinBrute_stop();

// Status for the web UI (JSON) and the control/status HTML page.
String PinBrute_statusJson();

// Web handlers, registered in Webserver_UrlConfig().
void Webserver_PinBrutePage();    // /pinBrute      status + start/stop form
void Webserver_PinBruteStart();   // /pinBruteStart ?log=&from=&to=
void Webserver_PinBruteStop();    // /pinBruteStop
void Webserver_PinBruteStatus();  // /pinBruteStatus (JSON)
