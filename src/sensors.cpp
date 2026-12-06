// Additional sensors: DS18B20 temperature and myStrom PV switch.
#include "sensors.h"
#include "app_globals.h"
#include "meter_value.h"
#include "log_buffer.h"
#include "debug_log.h"
#include "time_utils.h"
#include <ArduinoJson.h>

// Temperature vars
#define ONE_WIRE_BUS 4
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature Temp_sensors(&oneWire);
unsigned long last_temperature  = 0;
bool read_temperature           = false;
int current_temperature         = METER_VALUE_NONE;

// 1.5.3: the myStrom read runs in its own task (mystromTask), triggered once per
// store (TAF14/TAF7 cadence). A socket read waiting for data is I/O-wait and yields
// the CPU, so even on the single-core ESP32-C3 it does not starve loop()/telegramTask
// (unlike a CPU-bound TLS call). We can therefore wait a long time to catch a very
// slow socket (the field myStrom answers in <0.3 s or very late) WITHOUT blocking
// loop(). The store does not commit a reading until the task has resolved its value
// (fresh value, or a gap on any failure), so a reading is never uploaded while its
// myStrom read is still in flight. A failure stores METER_VALUE_NONE, never a stale
// value, so the backend gets a NULL gap.
static const int MYSTROM_TIMEOUT_S = 30;  // generous: the task may block, loop() does not

static unsigned long mystrom_ok_at     = 0; // millis() of the last successful read, 0 = none (status UI)
static unsigned long mystrom_failed_at = 0; // millis() of the last failed read,     0 = none (status UI)
static int           mystrom_power     = 0; // W, from the last successful read (display only)

// Handoff task -> store. 32-bit scalars: word-aligned reads/writes are atomic on the
// ESP32, so no lock. Publish order: values first, then g_ms_ready last (release).
static volatile int32_t g_ms_solar   = METER_VALUE_NONE;
static volatile int32_t g_ms_temp    = METER_VALUE_NONE;
static volatile bool    g_ms_request = false;  // the store asks for a fresh read
static volatile bool    g_ms_ready   = false;  // the task has resolved it (fresh value or gap)

// One request attempt (runs in mystromTask). On success writes g_ms_solar/g_ms_temp
// and returns 1; returns 0 on a no-response/truncated read (5003/5005), -1 on any
// other failure (no connection / bad status / parse).
static int myStrom_try()
{
  WiFiClient client;
  // WiFiClient::setTimeout() takes seconds (connect and every read). This runs in a
  // dedicated task, so a long timeout only blocks that task (I/O-wait yields the CPU).
  client.setTimeout(MYSTROM_TIMEOUT_S);
  if (!client.connect(mystrom_PV_IP, 80)) { Log_Add(5000); return -1; }

  client.println(F("GET /report HTTP/1.0"));
  client.print(F("Host: ")); client.println(mystrom_PV_IP);
  client.println(F("Connection: close"));
  if (client.println() == 0) { Log_Add(5001); client.stop(); return -1; }

  char status[32] = {0};
  // readBytesUntil() does not null-terminate; if a (misconfigured) host sends a
  // status line >= sizeof(status) bytes with no '\r', the buffer would be full
  // with no terminator and strcmp() below reads past it. Cap at sizeof-1 and
  // terminate explicitly at the actual length read.
  size_t statusLen = client.readBytesUntil('\r', status, sizeof(status) - 1);
  status[statusLen] = '\0';
  // 5003 no response within the timeout, 5004 status other than 200 OK, 5005 end of
  // headers not found. 5003/5005 are logged WITHOUT forcing an upload (on a slow
  // myStrom they recur almost every store; an immediate TLS upload each time starves
  // the next read on the single-core ESP32-C3 — a self-reinforcing log/upload storm).
  if (status[0] == '\0') { Log_AddWithoutTransmit(5003); client.stop(); return 0; }
  if (strcmp(status + 9, "200 OK") != 0) { Log_Add(5004); client.stop(); return -1; }

  char endOfHeaders[] = "\r\n\r\n";
  if (!client.find(endOfHeaders)) { Log_AddWithoutTransmit(5005); client.stop(); return 0; }

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, client);
  if (error) { Log_Add(5002); client.stop(); return -1; }

  int32_t temp  = (int32_t)(doc["temperature"].as<float>() * 100);
  // energy_since_boot is in Ws and can be negative (e.g. a battery that charges and
  // discharges). Stored in 0.1 Wh (Ws / 360): as Ws, int32 would overflow at ~596 kWh
  // (as<int>() then returns 0), in 0.1 Wh only at ~214 MWh.
  int32_t solar = (int32_t)lround(doc["energy_since_boot"].as<double>() / 360.0);
  g_ms_temp     = temp;
  g_ms_solar    = solar;                                // publish values ...
  mystrom_power = (int)lroundf(doc["power"].as<float>());
  client.stop();
  return 1;
}

// Worker task: when the store asks for a value (g_ms_request), do one read (up to
// MYSTROM_TIMEOUT_S) and publish the result — the fresh value, or a gap on any
// failure. One attempt per store trigger (TAF14/TAF7 cadence); no pause between
// stores, because blocking this task is free, so every store gets a fresh chance to
// catch the slow socket. Only this task does myStrom network I/O.
void mystromTask(void *pvParameters)
{
  (void)pvParameters;
  for (;;) {
    if (g_ms_request && !g_ms_ready) {
      // No WiFi yet (e.g. the boot snapshot runs before the connection is up) skips
      // the attempt without counting it as a failure, so the status UI shows "not
      // requested" rather than "failed" during that window.
      bool attempt = mystrom_PV_object.isChecked() && wifi_connected;
      int  r       = attempt ? myStrom_try() : -1;
      if (r == 1) { mystrom_ok_at = millis(); mystrom_failed_at = 0; }
      else {
        g_ms_solar = METER_VALUE_NONE;   // gap, never a stale value
        g_ms_temp  = METER_VALUE_NONE;
        if (attempt) mystrom_failed_at = millis();
      }
      g_ms_ready = true;                 // release: the store may now commit
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// Store interface (called from MeterValue_store, which is telegram-timestamped).
// The store requests a read and defers committing until the task has resolved it,
// so a reading never reaches the upload buffer while its myStrom read is in flight.
bool myStrom_resultReady()            { return g_ms_ready; }
void myStrom_requestRead()            { g_ms_request = true; }
void myStrom_applyResult(MeterValue &v) { v.solar = g_ms_solar; v.temperature = g_ms_temp; }
void myStrom_resetResult()            { g_ms_request = false; g_ms_ready = false; }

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
      // Thermometer-only: no telegram ever refreshes LastMeterValue, so each
      // valid reading does (temperature + timestamp). A sensor error leaves the
      // timestamp stale, and the store skips it as a frozen reading (1201).
      if (thermo_only_object.isChecked() && current_temperature != METER_VALUE_NONE)
      {
        unsigned long epoch = Time_getEpochTime();
        if (Time_isPlausible(epoch))
        {
          MeterValue v  = MeterValue_getLast();
          v.temperature = current_temperature;
          v.timestamp   = epoch;
          MeterValue_setLast(v);
        }
      }
    }
  }
}
