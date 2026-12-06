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
  f[n++] = { "ap_pass",     iotWebConf.getApPasswordParameter(),   false, false };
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
  // Test only: simulate a damaged blob — unreadable and a garbled backend ID.
  //   PowerShell: $env:PLATFORMIO_BUILD_FLAGS="-DTEST_RESCUE"; pio run -e esp32-nodemcu -t upload
  //               Remove-Item Env:PLATFORMIO_BUILD_FLAGS
  // Expected: log 2010, rescue=2, meter call accepted under the real ID.
  blobOk = false;
  backend_ID[0] = 1; // non-printable -> implausible
#endif
  if (blobOk && currentPlausible()) return;

  // RAM only: the device gets online with these values, and the next normal
  // config save writes them into the blob. Writing the 2.2 KB blob here, on
  // an NVS that may be the reason it got damaged, could make things worse.
  for (size_t i = 0; i < n; i++)
  {
    strncpy(f[i].param->valueBuffer, copy[i], f[i].param->getLength() - 1);
    f[i].param->valueBuffer[f[i].param->getLength() - 1] = '\0';
  }
  s_state = 2;
  Log_Add(2010);
  DLOGLN("Config rescue: settings blob unreadable or incomplete, using the rescue copy.");
}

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

  bool same = p.getUChar("ok", 0) == 1;
  for (size_t i = 0; same && i < n; i++)
    same = p.isKey(f[i].key) && p.getString(f[i].key, "") == f[i].param->valueBuffer;
  if (same) { p.end(); if (s_state == 0) s_state = 1; return; }

  // Invalidate first, then write, then validate: a power loss in between
  // leaves no copy rather than a half-old, half-new one.
  bool ok = p.putUChar("ok", 0) == 1;
  for (size_t i = 0; ok && i < n; i++)
  {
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

// Generation counter instead of a flag: a config save (loop()) that happens
// while an upload carrying the old settings is in flight bumps s_cfg_gen, so
// that upload's ack (upload task) cannot mark the new settings as backed up.
static volatile uint32_t      s_cfg_gen     = 1; // bumped on every config save
static volatile uint32_t      s_sent_gen    = 0; // generation the backend has
static volatile uint32_t      s_pending_gen = 0; // generation in the current upload
static volatile unsigned long s_backup_at   = 0;

void Rescue_backupDue() { s_cfg_gen++; }

String Rescue_backupHeader()
{
  if (s_sent_gen == s_cfg_gen && millis() - s_backup_at < BACKUP_INTERVAL_MS) return "";
  s_pending_gen = s_cfg_gen; // read before the values, so a save during the build re-sends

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

  // serializeJson escapes control characters, so the value cannot break the
  // header (no raw CR/LF); non-ASCII is sent as UTF-8.
  String line = "X-Cfg-Backup: ";
  serializeJson(doc, line);
  line += "\r\n";
  return line;
}

void Rescue_backupSent()
{
  s_sent_gen  = s_pending_gen;
  s_backup_at = millis();
}
