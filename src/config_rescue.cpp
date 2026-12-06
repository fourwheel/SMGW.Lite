#include "config_rescue.h"
#include "app_globals.h"
#include "log_buffer.h"
#include "debug_log.h"
#include <Preferences.h>
#include <nvs.h>

// Namespace and keys are part of the persistent layout from 1.5.4 on (1.6.0's
// import reads them as a fallback) — do not rename.
#define RESCUE_NS      "rescue"
#define RESCUE_MAX_LEN 128 // largest IotWebConf buffer of the fields below

struct RescueField
{
  const char *key;
  iotwebconf::Parameter *param;
  bool        required; // must be non-empty for the settings to count as usable
  bool        ascii;    // printable ASCII only (values we set ourselves);
                        // the others (WiFi, AP) may contain UTF-8
};

static int s_state = 0;

// Built on demand: the IotWebConf system parameters are only reachable through
// getters, and iotWebConf is a global of main.cpp.
static size_t rescueFields(RescueField *f)
{
  size_t n = 0;
  f[n++] = { "ssid",        iotWebConf.getWifiSsidParameter(),     true,  false };
  f[n++] = { "pass",        iotWebConf.getWifiPasswordParameter(), false, false };
  f[n++] = { "be_endpoint", &backend_endpoint_object,              true,  true  };
  f[n++] = { "be_id",       &backend_ID_object,                    true,  true  };
  f[n++] = { "be_token",    &backend_token_object,                 true,  true  };
  f[n++] = { "thing_name",  iotWebConf.getThingNameParameter(),    false, false };
  // ap_pass is required: IotWebConf stays in AP mode (never joins WiFi) while
  // the AP password is empty — see the zero-touch comment in main.cpp.
  f[n++] = { "ap_pass",     iotWebConf.getApPasswordParameter(),   true,  false };
  return n;
}
#define RESCUE_FIELDS 7

// Garbage from a damaged blob is caught by: no terminator inside the buffer,
// control characters, or (for our own ASCII fields) bytes outside 0x20..0x7E.
static bool plausible(const char *s, size_t bufLen, bool required, bool ascii)
{
  size_t len = strnlen(s, bufLen);
  if (len >= bufLen) return false;
  if (required && len == 0) return false;
  for (size_t i = 0; i < len; i++)
  {
    uint8_t c = (uint8_t)s[i];
    if (c < 0x20 || c == 0x7F) return false;
    if (ascii && c > 0x7E) return false;
  }
  return true;
}

static bool currentPlausible()
{
  RescueField f[RESCUE_FIELDS];
  size_t n = rescueFields(f);
  for (size_t i = 0; i < n; i++)
    if (!plausible(f[i].param->valueBuffer, f[i].param->getLength(), f[i].required, f[i].ascii)) return false;
  return true;
}

// Read-only check of the IotWebConf blob (namespace and key "eeprom", Arduino's
// EEPROM emulation). EEPROM.begin() ignores read errors, so a damaged blob
// would otherwise go unnoticed. Raw NVS API on purpose: EEPROM.begin() may
// rewrite the blob.
static bool blobReadable()
{
  nvs_handle_t h;
  if (nvs_open("eeprom", NVS_READONLY, &h) != ESP_OK) return false;
  size_t size = 0;
  bool ok = nvs_get_blob(h, "eeprom", nullptr, &size) == ESP_OK && size > 0;
  if (ok)
  {
    uint8_t *buf = (uint8_t *)malloc(size);
    ok = buf && nvs_get_blob(h, "eeprom", buf, &size) == ESP_OK;
    free(buf);
  }
  nvs_close(h);
  return ok;
}

void Rescue_restoreIfNeeded()
{
  RescueField f[RESCUE_FIELDS];
  size_t n = rescueFields(f);
  char copy[RESCUE_FIELDS][RESCUE_MAX_LEN];

  // The marker "ok" is written last by Rescue_update(), so an interrupted
  // update never counts as a valid copy.
  bool valid = false;
  {
    Preferences p;
    if (p.begin(RESCUE_NS, true))
    {
      valid = p.getUChar("ok", 0) == 1;
      for (size_t i = 0; valid && i < n; i++)
      {
        valid = p.isKey(f[i].key);
        String v = valid ? p.getString(f[i].key, "") : String();
        valid = valid && v.length() < (size_t)f[i].param->getLength();
        if (valid)
        {
          strncpy(copy[i], v.c_str(), RESCUE_MAX_LEN - 1);
          copy[i][RESCUE_MAX_LEN - 1] = '\0';
          valid = plausible(copy[i], f[i].param->getLength(), f[i].required, f[i].ascii);
        }
      }
      p.end();
    }
  }
  if (!valid) return;
  s_state = 1;

  bool blobOk = blobReadable();
#ifdef TEST_RESCUE
  // Test only: simulate a damaged blob.
  //   PowerShell: $env:PLATFORMIO_BUILD_FLAGS="-DTEST_RESCUE=1"; pio run -e esp32-nodemcu -t upload
  //               Remove-Item Env:PLATFORMIO_BUILD_FLAGS
  //   1 = blob unreadable + garbled backend ID (all fields restored)
  //   2 = blob readable, garbled backend ID only (only the ID restored)
  // Expected: log 2010, rescue=2, meter call accepted under the real ID.
  if (TEST_RESCUE == 1) blobOk = false;
  backend_ID[0] = 1; // non-printable -> implausible
#endif

  // Unreadable blob: every field comes from the copy. Readable blob: only the
  // implausible fields, so a deliberate change saved later (e.g. a new WiFi)
  // is never turned back by an older copy.
  // RAM only: the next normal config save writes the values into the blob.
  // Writing the 2.2 KB blob here, on an NVS that may be the reason it got
  // damaged, could make things worse.
  int restored = 0;
  for (size_t i = 0; i < n; i++)
  {
    int len = f[i].param->getLength();
    if (blobOk && plausible(f[i].param->valueBuffer, len, f[i].required, f[i].ascii)) continue;
    strncpy(f[i].param->valueBuffer, copy[i], len - 1);
    f[i].param->valueBuffer[len - 1] = '\0';
    restored++;
  }
  if (restored == 0) return;
  s_state = 2;
  Log_Add(2010);
  DLOGLN("Config rescue: settings blob unreadable or incomplete, using the rescue copy.");
}

// A rewrite of the 2241-byte IotWebConf blob needs about 75 free entries on
// top of the page NVS keeps empty for garbage collection (126 entries). The
// copy (about 16 entries) is only created or changed while that much stays
// free, so the safety net never takes the room the blob itself needs.
#define RESCUE_MIN_FREE_ENTRIES (126 + 75 + 16)

void Rescue_update()
{
  // Never copy defaults or garbage over a good copy: a blob that was just reset
  // by IotWebConf (empty fields) or that does not read back fails one of these.
  if (!currentPlausible() || !blobReadable()) return;
#ifdef TEST_RESCUE
  return; // keep the copy untouched while simulating a damaged blob
#endif

  RescueField f[RESCUE_FIELDS];
  size_t n = rescueFields(f);

  Preferences p;
  if (!p.begin(RESCUE_NS, false)) { Log_Add(2011); return; }

  bool marker = p.getUChar("ok", 0) == 1;
  bool changed[RESCUE_FIELDS];
  int  nChanged = 0;
  for (size_t i = 0; i < n; i++)
  {
    changed[i] = !p.isKey(f[i].key) || p.getString(f[i].key, "") != f[i].param->valueBuffer;
    if (changed[i]) nChanged++;
  }
  if (marker && nChanged == 0) { p.end(); if (s_state == 0) s_state = 1; return; }

  nvs_stats_t st;
  if (nvs_get_stats(NULL, &st) == ESP_OK && st.free_entries < RESCUE_MIN_FREE_ENTRIES)
  {
    p.end(); // an existing copy stays as it is
    Log_Add(2013);
    return;
  }

  // Invalidate first, then write the changed keys, then validate: a power loss
  // in between leaves no copy rather than a half-old, half-new one.
  bool ok = p.putUChar("ok", 0) == 1;
  for (size_t i = 0; ok && i < n; i++)
  {
    if (!changed[i]) continue;
    p.putString(f[i].key, f[i].param->valueBuffer);
    ok = p.getString(f[i].key, "\x01") == f[i].param->valueBuffer; // empty values are valid
  }
  if (ok) ok = p.putUChar("ok", 1) == 1;
  p.end();

  if (ok) { if (s_state == 0) s_state = 1; Log_Add(2012); }
  else    { s_state = 0; Log_Add(2011); }
}

int Rescue_state() { return s_state; }

// ---------------------------------------------------------------------------
// Config backup on the backend
// ---------------------------------------------------------------------------
#include <ArduinoJson.h>

#define BACKUP_INTERVAL_MS (24UL * 3600UL * 1000UL)

// Set from loop() (config save) and the upload task; plain flags — a race only
// means one backup more, or one later.
static volatile bool          s_backup_due      = true;  // send with the next call
static volatile bool          s_backup_inflight = false; // last call carried it, no ack yet
static volatile unsigned long s_backup_at       = 0;

void Rescue_backupDue() { s_backup_due = true; }

String Rescue_backupHeader()
{
  // The previous call carried the backup and was not acknowledged: send this
  // one without it, so the backup can never be the reason uploads (and with
  // them OTA offers) keep failing. It is retried on the call after.
  if (s_backup_inflight) { s_backup_inflight = false; s_backup_due = true; return ""; }
  if (!s_backup_due && millis() - s_backup_at < BACKUP_INTERVAL_MS) return "";
  // Never overwrite the backend's copy with defaults or garbage: not after a
  // rescue (the other settings may be IotWebConf defaults), not from a blob
  // that does not read back, not with implausible connection settings.
  if (s_state == 2 || !currentPlausible() || !blobReadable()) return "";
  s_backup_due      = false;
  s_backup_inflight = true;

  JsonDocument doc;
  doc["thing_name"]   = iotWebConf.getThingNameParameter()->valueBuffer;
  doc["ssid"]         = iotWebConf.getWifiSsidParameter()->valueBuffer;
  doc["led_blink"]    = led_blink_object.isChecked();
  doc["buf_kb"]       = atoi(Meter_Value_Buffer_Size_Char);
  doc["be_endpoint"]  = backend_endpoint;
  doc["be_id"]        = backend_ID;
  doc["be_call_min"]  = atoi(backend_call_minute);
  doc["use_ssl_cert"] = UseSslCert_object.isChecked();
  doc["taf7_on"]      = taf7_b_object.isChecked();
  doc["taf7_min"]     = atoi(taf7_param);
  doc["taf14_on"]     = taf14_b_object.isChecked();
  doc["taf14_s"]      = atoi(taf14_param);
  doc["mystrom_on"]   = mystrom_PV_object.isChecked();
  doc["mystrom_ip"]   = mystrom_PV_IP;
  doc["temp_on"]      = temperature_object.isChecked();
  doc["buf_temp"]     = config_temperature_object.isChecked();
  doc["buf_solar"]    = config_solar_object.isChecked();
  doc["buf_280"]      = config_280_object.isChecked();
  doc["dbg_offline"]  = DebugSetOffline_object.isChecked();
  doc["dbg_other"]    = DebugFromOtherClient_object.isChecked();
  doc["dbg_other_ip"] = DebugMeterValueFromOtherClientIP;

  String json;
  serializeJson(doc, json);

  // Percent-encoded, so the header value is plain ASCII whatever the settings
  // contain: ArduinoJson leaves most control bytes and all UTF-8 unescaped, and
  // a raw control byte would make the server reject the whole request.
  static const char hex[] = "0123456789ABCDEF";
  String line;
  line.reserve(16 + json.length() * 2);
  line = "X-Cfg-Backup: ";
  for (size_t i = 0; i < json.length(); i++)
  {
    uint8_t c = (uint8_t)json[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') line += (char)c;
    else { line += '%'; line += hex[c >> 4]; line += hex[c & 0x0F]; }
  }
  line += "\r\n";
  return line;
}

void Rescue_backupSent()
{
  s_backup_inflight = false;
  s_backup_at       = millis();
}
