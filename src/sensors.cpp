// Additional sensors: DS18B20 temperature and myStrom PV switch.
#include "sensors.h"
#include "app_globals.h"
#include "meter_value.h"
#include "log_buffer.h"
#include "debug_log.h"
#include "diag_log.h"
#include <ArduinoJson.h>

#if SMGW_DIAG
// myStrom read outcome+duration as a device_logs code (see diag_log.h). Used only
// inside myStrom_request(), where `started` is in scope.
#define MS_DIAG(idx) Log_AddWithoutTransmit(200000 + (idx) * 20000 + \
  (int)(millis() - started > 19999UL ? 19999UL : millis() - started))
#else
#define MS_DIAG(idx)
#endif

// Temperature vars
#define ONE_WIRE_BUS 4
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature Temp_sensors(&oneWire);
unsigned long last_temperature  = 0;
bool read_temperature           = false;
int current_temperature         = METER_VALUE_NONE;

// After a failed request, myStrom is skipped for a while: every attempt runs
// in loop() and blocks it (and with it the web interface) for up to the
// timeout. If the myStrom accepted the connection but answered too slowly
// (5003, 5005), it is alive, so it is retried after 1 min; otherwise after
// 5 min. The pause runs from the start of the failed attempt and the short one
// is just under 1 min, so with TAF14 = 60 s the next store retries (measured
// from the end, the timeout would make it skip that store). Whenever no value
// was read (failure, pause, no WiFi), solar and temperature are
// METER_VALUE_NONE, so the backend gets a gap (NULL) instead of a stale value
// or 0.
static const unsigned long MYSTROM_RETRY_MS      = 5UL * 60 * 1000;
static const unsigned long MYSTROM_SLOW_RETRY_MS = 55UL * 1000;
static const int           MYSTROM_TIMEOUT_S     = 2;   // 1.5.2: a good read arrives <0.3 s, a failing one never answers, so fail fast (was 10)
static const int           MYSTROM_ATTEMPTS      = 2;   // 1.5.2: one immediate retry on a no-response/truncated read (5003/5005)
static unsigned long mystrom_failed_at = 0; // millis() at the start of the last failed attempt, 0 = none
static unsigned long mystrom_retry_ms  = MYSTROM_RETRY_MS; // pause after that failure
static unsigned long mystrom_ok_at     = 0; // millis() of the last success, 0 = none
static int           mystrom_power     = 0; // W, from the last successful request (display only)

// One request attempt. Returns 1 = ok (values written), 0 = no response / truncated
// headers (5003/5005 — a retry is worthwhile: the socket answers in <0.3 s or not at
// all), -1 = other failure (no connection / bad status / parse — a retry won't help).
static int myStrom_try()
{
  WiFiClient client;
  // WiFiClient::setTimeout() takes seconds (connect and every read). This runs in
  // loop() and blocks it, so keep it short: a good myStrom answers in <0.3 s.
  client.setTimeout(MYSTROM_TIMEOUT_S);
  const unsigned long started = millis();   // per-attempt, for MS_DIAG
  if (!client.connect(mystrom_PV_IP, 80)) { Log_Add(5000); return -1; }

  client.println(F("GET /report HTTP/1.0"));
  client.print(F("Host: ")); client.println(mystrom_PV_IP);
  client.println(F("Connection: close"));
  if (client.println() == 0) { Log_Add(5001); client.stop(); return -1; }

  char status[32] = {0};
  client.readBytesUntil('\r', status, sizeof(status));
  // 5003 no response within the timeout, 5004 status other than 200 OK, 5005 end of
  // headers not found. 5003/5005 are logged WITHOUT forcing an upload (on a slow
  // myStrom they recur almost every store; an immediate TLS upload each time starves
  // the next read on the single-core ESP32-C3 — a self-reinforcing log/upload storm).
  if (status[0] == '\0') { Log_AddWithoutTransmit(5003); MS_DIAG(2); client.stop(); return 0; }
  if (strcmp(status + 9, "200 OK") != 0) { Log_Add(5004); client.stop(); return -1; }

  char endOfHeaders[] = "\r\n\r\n";
  if (!client.find(endOfHeaders)) { Log_AddWithoutTransmit(5005); MS_DIAG(4); client.stop(); return 0; }

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, client);
  if (error) { Log_Add(5002); client.stop(); return -1; }

  LastMeterValue.temperature = doc["temperature"].as<float>() * 100;
  // energy_since_boot is in Ws and can be negative (e.g. a battery that charges and
  // discharges). Stored in 0.1 Wh (Ws / 360): as Ws, int32 would overflow at ~596 kWh
  // (as<int>() then returns 0), in 0.1 Wh only at ~214 MWh.
  LastMeterValue.solar       = (int32_t)lround(doc["energy_since_boot"].as<double>() / 360.0);
  mystrom_power     = (int)lroundf(doc["power"].as<float>());
  MS_DIAG(0);
  client.stop();
  return 1;
}

// Requests /report and writes solar and temperature to LastMeterValue. A field
// myStrom answers in <0.3 s or not at all (a failing read ran into the whole
// timeout), so on a no-response/truncated read (5003/5005) we retry immediately,
// up to MYSTROM_ATTEMPTS times, instead of waiting out a long timeout — a fresh
// request usually hits the fast path. Returns false if no value was read.
static bool myStrom_request()
{
  if (mystrom_failed_at != 0 && millis() - mystrom_failed_at < mystrom_retry_ms) return false;
  // No WiFi (e.g. the boot snapshot runs before the connection is up): skip
  // without counting it as a failure, so it neither logs 5000 nor starts the pause.
  if (!wifi_connected) return false;

  const unsigned long reqStarted = millis();   // the pause runs from the first attempt
  int r = -1;
  for (int attempt = 0; attempt < MYSTROM_ATTEMPTS; attempt++) {
    r = myStrom_try();
    if (r == 1) { mystrom_ok_at = millis(); mystrom_failed_at = 0; return true; }
    if (r != 0) break;   // hard failure: a retry would not help
    // r == 0: no response / truncated -> try once more right away
  }

  // Every attempt failed: skip myStrom for a while (short for 5003/5005, which mean
  // the socket is alive but silent; the longer default otherwise).
  mystrom_failed_at = reqStarted;
  mystrom_retry_ms  = (r == 0) ? MYSTROM_SLOW_RETRY_MS : MYSTROM_RETRY_MS;
  return false;
}

void myStrom_get_Meter_value()
{
  if (mystrom_PV_object.isChecked() && myStrom_request()) return;
  LastMeterValue.solar       = METER_VALUE_NONE;
  // Without myStrom the temperature comes from the DS18B20 (see telegramTask)
  if (mystrom_PV_object.isChecked()) LastMeterValue.temperature = METER_VALUE_NONE;
}

int myStrom_state()
{
  if (mystrom_failed_at != 0) return 2;
  if (mystrom_ok_at != 0)     return 1;
  return 0;
}

uint32_t myStrom_ago_min()
{
  unsigned long at = mystrom_failed_at != 0 ? mystrom_failed_at : mystrom_ok_at;
  return at != 0 ? (millis() - at) / 60000UL : 0;
}

int myStrom_power() { return mystrom_power; }

void handle_temperature()
{
  if (temperature_object.isChecked())
  {
    if (read_temperature == true && millis() - last_temperature > 20000)
    {
      last_temperature = millis();
      Temp_sensors.requestTemperatures();
      read_temperature = false;
    }
    else if (read_temperature == false && millis() - last_temperature > 1000)
    {
      last_temperature = millis();
      float raw_temp = Temp_sensors.getTempCByIndex(0) * 100;
      // -127 degC (-12700 in raw units) = sensor error / not connected -> no value
      current_temperature = raw_temp > -10000 ? (int)raw_temp : METER_VALUE_NONE;
      read_temperature = true;
    }
  }
}
