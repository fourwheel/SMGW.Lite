#include "log_buffer.h"
#include "time_utils.h"
#include "app_globals.h"
#include <Arduino.h>
#if defined(ESP32)
#include <esp_system.h>
#endif

static LogEntry logBuffer[LOG_BUFFER_SIZE];
static int logIndex = -1;

// ---------------------------------------------------------------------------
// Log suppression — consecutive duplicate filtering
// Status codes listed here are suppressed when they repeat back-to-back.
// The first occurrence is always written; subsequent identical codes are
// dropped until a different code is logged.
// ---------------------------------------------------------------------------
static const int LOG_SUPPRESS_IDS[] = {1200, 1201, 1206, 1022, 1026, 1027, 1029, 3006, 6000, 6002};
static int last_logged_statusCode = -1; // last code actually written to the buffer

// Set by Log_Add(); the next backend call then uploads the log (main.cpp).
extern volatile bool b_send_log_to_backend;

// Entries written since boot and how many of them the backend has acknowledged,
// so a regular upload only carries the new ones (see Log_CopyForUpload()). RAM
// only, like the ring itself: both restart at 0 after a reboot. The ring is
// never cleared by an upload, so the device keeps showing all entries.
static uint32_t log_written = 0;
static uint32_t log_sent    = 0;
// Writers run on several tasks; the copy for an upload must see the ring
// position and log_written consistently.
static portMUX_TYPE log_mux = portMUX_INITIALIZER_UNLOCKED;

void LogBuffer_reset()
{
  for (int i = 0; i < LOG_BUFFER_SIZE; ++i) {
    logBuffer[i].timestamp  = 0;
    logBuffer[i].uptime     = 0;
    logBuffer[i].statusCode = -1;
  }
  logIndex = -1;
  last_logged_statusCode = -1;
  log_written = 0;
  log_sent    = 0;
}

// High-volume routine entries, logged only with the "log_verbose" setting
// (1.6.0-t7). Together they made up most of all entries (2026-12: ~9000 a day
// on three devices) and pushed a device's 200-entry ring through in ~1.5 h, so
// after a long WiFi outage the events that matter (1009, 7010, ...) were gone.
// Their content is in the meter data and in the access log (transmittedValues).
static bool verboseOnly(int statusCode)
{
  return statusCode == 1010 || statusCode == 1011 || statusCode == 1017
      || statusCode >= LOG_VALUE_COUNT_BASE;
}

bool Log_AddWithoutTransmit(int statusCode)
{
  // Before the duplicate check, so a hidden entry does not break up a run of
  // suppressed duplicates (e.g. 1201 1011 1201 ...).
  if (verboseOnly(statusCode) && !log_verbose_object.isChecked()) return false;

  // Suppress consecutive duplicates for known noisy status codes.
  // Check if this code is in the suppression list.
  bool suppressable = false;
  for (size_t i = 0; i < sizeof(LOG_SUPPRESS_IDS) / sizeof(LOG_SUPPRESS_IDS[0]); i++) {
    if (statusCode == LOG_SUPPRESS_IDS[i]) { suppressable = true; break; }
  }
  if (suppressable && statusCode == last_logged_statusCode) return false;
  last_logged_statusCode = statusCode;

  unsigned long timestamp = Time_getEpochTime();
  unsigned long uptime    = millis(); // ms since boot — monotonic tiebreaker for same-second entries

  portENTER_CRITICAL(&log_mux);
  // Advance ring-buffer write pointer, overwriting oldest entry on wrap.
  logIndex = (logIndex + 1) % LOG_BUFFER_SIZE;
  logBuffer[logIndex].timestamp  = timestamp;
  logBuffer[logIndex].uptime     = uptime;
  logBuffer[logIndex].statusCode = statusCode;
  log_written++;
  portEXIT_CRITICAL(&log_mux);
  return true;
}

void Log_Add(int statusCode)
{
  // Flag set after writing: the upload task clears it right before copying the
  // buffer, so the entry is either already in the copy or sets it again.
  // Not set for a suppressed duplicate — nothing new to upload.
  if (Log_AddWithoutTransmit(statusCode)) b_send_log_to_backend = true;
}

size_t Log_CopyForUpload(uint8_t *out, bool full, uint32_t &upto)
{
  portENTER_CRITICAL(&log_mux);
  upto = log_written;
  size_t bytes;
  if (full)
  {
    // Whole ring in storage order, as before 1.4.2; log.php restores the order.
    bytes = sizeof(logBuffer);
    memcpy(out, logBuffer, bytes);
  }
  else
  {
    // Entries since the last acknowledged upload, oldest first. More than the
    // ring holds means it has overflowed: the oldest of them are gone.
    uint32_t n = upto - log_sent;
    if (n > (uint32_t)LOG_BUFFER_SIZE) n = LOG_BUFFER_SIZE;
    for (uint32_t k = 0; k < n; k++)
    {
      int src = (logIndex - (int)(n - 1 - k) + LOG_BUFFER_SIZE) % LOG_BUFFER_SIZE;
      memcpy(out + k * sizeof(LogEntry), &logBuffer[src], sizeof(LogEntry));
    }
    bytes = n * sizeof(LogEntry);
  }
  portEXIT_CRITICAL(&log_mux);
  return bytes;
}

void Log_MarkSent(uint32_t upto)
{
  portENTER_CRITICAL(&log_mux);
  // Never move back (a full upload may be acknowledged after a newer one), and
  // never past log_written (the ring may have been reset during the upload).
  if ((int32_t)(upto - log_sent) > 0) log_sent = upto;
  if ((int32_t)(log_written - log_sent) < 0) log_sent = log_written;
  portEXIT_CRITICAL(&log_mux);
}

const LogEntry* Log_getRawBuffer() { return logBuffer; }
int             Log_getIndex()     { return logIndex; }

String Log_StatusCodeToString(int statusCode)
{
  switch (statusCode)
  {
  case 1001: return "setup()";
  case 1002: return "Memory Allocation failed";
  case 1003: return "Config saved";
  case 2010: return "Config: settings blob unreadable or incomplete - WiFi/backend settings taken from the rescue copy";
  case 2011: return "Config: writing the rescue copy failed";
  case 2012: return "Config: rescue copy written";
  case 2013: return "Config: rescue copy not written - NVS too full";
  case 2016: return "Config: empty WiFi/backend setting in the blob and no rescue copy - own value kept";
  case 2015: return "Config: saving a setting failed (NVS write rejected) - old value kept";
  case 2014: return "Config: implausible WiFi/backend setting in the blob - value taken from the rescue copy";
  case 2003: return "Config: garbage text value in the IotWebConf blob skipped";
  case 1004: return "Feature config applied - buffer reinitialised";
  case 1005: return "call_backend()";
  case 1006: return "Taf 6 meter reading trigger";
  case 1008: return "WiFi returned";
  case 1009: return "WiFi lost";
  case 1010: return "Taf 7 meter reading trigger";
  case 1011: return "Taf 14 meter reading trigger";
  case 1012: return "call backend trigger";
  case 1013: return "MeterValues_clear_Buffer()";
  case 1014: return "Taf 7-900s meter reading trigger";
  case 1015: return "not enough heap to store value";
  case 1016: return "Buffer full, cannot store non-override value";
  case 1017: return "Meter Value stored";
  case 1018: return "dynamic Taf trigger";
  case 1019: return "Sending Log";
  case 1020: return "Sending Log successful";
  case 1021: return "call_backend successful";
  case 1022: return "taf14 trigger not possible, buffer full";
  case 1023: return "No backend host configured, skipping";
  case 1024: return "Boot snapshot triggered";
  case 1025: return "TAF7: removed TAF14 entry stored <10s before TAF7 value";
  case 1026: return "Store deferred: meter value upload in progress";
  case 1027: return "Store skipped: system time not synced";
  case 1028: return "Time synced via NTP";
  case 1029: return "Time set from backend HTTP Date header (NTP not synced)";
  // 1100 + esp_reset_reason(), logged once at boot
  case 1100: return "Boot: reset reason unknown";
  case 1101: return "Boot: power on";
  case 1102: return "Boot: external reset (reset pin)";
  case 1103: return "Boot: software restart (OTA, user, self-recovery)";
  case 1104: return "Boot: exception/panic";
  case 1105: return "Boot: interrupt watchdog";
  case 1106: return "Boot: task watchdog";
  case 1107: return "Boot: other watchdog";
  case 1108: return "Boot: wake from deep sleep";
  case 1109: return "Boot: brownout (supply voltage dropped)";
  case 1110: return "Boot: SDIO reset";
  case 1111: return "Boot: USB reset";
  case 1112: return "Boot: JTAG reset";
  case 1120: return "Self-recovery restart: main loop hung for 10 min";
  case 1121: return "Self-recovery restart: meter upload hung for 10 min";
  case 1122: return "Self-recovery restart: log upload hung for 10 min";
  case 1200: return "Store refused: meter value <= 0 (logged every 30 min)";
  case 1201: return "current Meter value = previous meter value";
  case 1203: return "Suffix Must not be 0";
  case 1204: return "prefix suffix not correct";
  case 1205: return "Error Buffer Size Exceeded";
  case 1206: return "Buffer Full, cannot store non-override value";
  case 1207: return "meter_value_180 < PrevMeterValue — truncated telegram discarded";
  case 1208: return "meter rollback detected — value forwarded to backend";
  case 3000: return "Complete Telegram received";
  case 3001: return "Telegram Buffer overflow";
  case 3002: return "Telegram timeout";
  case 3003: return "SML Protocoll";
  case 3004: return "IEC Protocoll";
  case 3005: return "No valid telegram parsed for 5 min";
  case 3007: return "No serial data received for 5 min";
  case 3006: return "Serial Msg received but parse failed (check baud/parity)";
  case 3010: return "Serial scan: valid config(s) found — activate manually";
  case 3011: return "Serial scan: no valid configuration found";
  case 3012: return "Serial config: manually set via web UI";
  case 4000: return "Connection to server failed (Cert!?)";
  case 4001: return "Error transmitting Buffer Chunk";
  case 4002: return "Meter values send failed (no HTTP 200)";
  case 4003: return "Log send failed (no HTTP 200)";
  case 4004: return "Meter values: HTTP 200 without valid acknowledgement (bytes/crc32) — buffer kept";
  case 4005: return "Log: HTTP 200 without valid acknowledgement (bytes/crc32)";
  case 5000: return "myStrom_get_Meter_value Connection failed";
  case 5001: return "Failed to connect to myStrom";
  case 5002: return "myStrom_get_Meter_value deserializeJson() failed";
  case 5003: return "myStrom: no response (timeout)";
  case 5004: return "myStrom: HTTP status not 200 OK";
  case 5005: return "myStrom: end of response headers not found";
  case 7000: return "WiFi reconnect: no acknowledged backend call for 30 min (or 2 backend intervals)";
  case 7001: return "Restarting Wifi";
  case 7002: return "WiFi-Setup: connection attempt failed";
  case 7003: return "WiFi-Setup: connected to previously-saved network instead of requested SSID";
  case 7004: return "WiFi-Setup: connection confirmed, credentials saved";
  case 7010: return "WiFi: no connection - AP opened";
  case 7011: return "WiFi: online again after the AP";
  case 7012: return "WiFi: client joined the AP (background attempts paused, max 3 min)";
  case 7013: return "WiFi: last client left the AP";
  case 7014: return "WiFi: STA attempt despite a joined AP client (3 min limit)";
  case 7015: return "WiFi: network not found - AP only briefly (30 s, then 90 s STA)";
  case 7016: return "WiFi: network there but connection fails - AP stays up";
  case 8000: return "Spiffs not mounted";
  case 8001: return "No custom cert, using bundled ISRG Root X1";
  case 8002: return "Cert saved";
  case 8003: return "Error reading cert file";
  case 8004: return "No Cert received";
  case 6000: return "OTA pull: check started";
  case 6001: return "OTA pull: manifest — connection failed (until 1.3.12)";
  case 6002: return "OTA pull: firmware is up to date";
  case 6003: return "OTA pull: update available, starting download";
  case 6004: return "OTA pull: Update.begin() failed (check partition table)";
  case 6005: return "OTA pull: stream write error";
  case 6006: return "OTA pull: SHA256 mismatch — download aborted";
  case 6007: return "OTA pull: Update.end() failed";
  case 6008: return "OTA pull: flash successful — rebooting";
  case 6009: return "OTA pull: post-OTA validation — contacting backend";
  case 6010: return "OTA pull: validation successful — firmware confirmed";
  case 6011: return "OTA pull: validation failed for 15 min — rolling back";
  case 6012: return "OTA pull: manifest — server returned non-200 (until 1.3.12)";
  case 6013: return "OTA pull: fw_update / manifest — invalid or missing fields";
  case 6014: return "OTA pull: check triggered by backend (fw_update offer / ota_check hint)";
  case 6015: return "OTA pull: check triggered by 24 h fallback (until 1.3.12)";
  case 6016: return "OTA pull: skipped — WiFi not connected";
  case 6017: return "OTA pull: skipped — ota_active flag set";
  case 6018: return "OTA pull: skipped — backend ID empty";
  case 6019: return "OTA pull: skipped — backend host empty";
  case 6020: return "OTA pull: cooldown after rollback — skipping for 15 min";
  case 6021: return "OTA pull: check triggered manually";
  case 6022: return "OTA pull: check triggered by manual install confirmation";
  case 6023: return "OTA pull: download — connection failed";
  case 6024: return "OTA pull: download — server returned non-200 (release missing?)";
  case 6025: return "OTA pull: offered version was rolled back before — not installed automatically";
  case 6026: return "OTA pull: download took longer than 4 min — aborted";
  case 6027: return "OTA pull: validation attempt failed — retrying (up to 15 min after boot)";
  case 6028: return "OTA pull: update restarted before validation — bootloader rolled back";
  case 6034: return "OTA pull: update flags not stored (NVS full?) - not started, staying on this firmware";
  case 6029: return "OTA pull: skipped — post-update validation in progress";
  case 6101: return "Manual update: Update.begin() failed";
  case 6102: return "Manual update: write error during upload";
  case 6103: return "Manual update: Update.end() failed";
  case 6104: return "Manual update: upload successful, rebooting";
  case 2000: return "Config: settings imported from the pre-1.6.0 IotWebConf blob";
  case 2001: return "Config: IotWebConf blob changed (older firmware ran) — settings re-imported";
  case 2002: return "Config: no IotWebConf blob — defaults / zero-touch values";
  }
  if (statusCode >= LOG_VALUE_COUNT_BASE) return "# values to transmit: " + String(statusCode - LOG_VALUE_COUNT_BASE);
  if (statusCode < 1000) return "# meter slots to transfer (up to 1.4.1)";
  return "Unknown status code";
}

static String Log_EntryToString(int i)
{
  if (logBuffer[i].statusCode == -1) return "";
  String s = "<tr><td>";
  s += String(i) + "</td><td>";
  s += String(logBuffer[i].timestamp) + "</td><td>";
  s += Time_formatTimestamp(logBuffer[i].timestamp) + "</td><td>";
  s += String(logBuffer[i].uptime) + "</td><td>";
  s += String(logBuffer[i].statusCode) + "</td><td>";
  s += Log_StatusCodeToString(logBuffer[i].statusCode);
  s += "</td></tr>";
  return s;
}

const char LOG_TABLE_HEADER_HTML[] =
  "<table><tr><th>Index</th><th>Timestamp</th><th>Timestamp</th><th>Uptime</th><th>Statuscode</th><th>Status</th></tr>";

// Returns the HTML table row of the n-th newest entry (0 = newest), or "" if
// that slot is unused. Walking n = 0..LOG_BUFFER_SIZE-1 visits the ring buffer
// newest-first, including the wrap-around.
String Log_EntryRowByAge(int n)
{
  if (logIndex < 0 || n < 0 || n >= LOG_BUFFER_SIZE) return "";
  return Log_EntryToString((logIndex - n + LOG_BUFFER_SIZE) % LOG_BUFFER_SIZE);
}

// Short excerpt for /sysinfo. The full log page is streamed row by row
// instead (Webserver_ShowLogBuffer) — building all 200 rows as one String
// needs several ~30 KB blocks at once and fails on a fragmented heap.
String Log_BufferToString(int showNumber)
{
  String logString = LOG_TABLE_HEADER_HTML;
  for (int n = 0; n < showNumber; n++) logString += Log_EntryRowByAge(n);
  logString += "</table>";
  return logString;
}

#if defined(ESP32)
String Log_get_reset_reason()
{
  switch (esp_reset_reason())
  {
  case ESP_RST_UNKNOWN:   return "Unknown";
  case ESP_RST_POWERON:   return "Power on";
  case ESP_RST_EXT:       return "External reset";
  case ESP_RST_SW:        return "Software reset";
  case ESP_RST_PANIC:     return "Exception/panic";
  case ESP_RST_INT_WDT:   return "Interrupt watchdog";
  case ESP_RST_TASK_WDT:  return "Task watchdog";
  case ESP_RST_WDT:       return "Other watchdogs";
  case ESP_RST_DEEPSLEEP: return "Deep sleep";
  case ESP_RST_BROWNOUT:  return "Brownout";
  case ESP_RST_SDIO:      return "SDIO";
  default:                return "Unknown";
  }
}
#endif
