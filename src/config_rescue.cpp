#include "config_rescue.h"
#include "config_store.h"
#include "log_buffer.h"
#include "debug_log.h"
#include <Preferences.h>
#include <ArduinoJson.h>
#include <nvs.h>

// Namespace and keys: persistent layout from 1.5.4 on - do not rename. The key
// names are the config store keys of the same settings.
#define RESCUE_NS      "rescue"
#define RESCUE_MAX_LEN 128 // largest buffer of the fields below

struct RescueKey
{
  const char *key;
  bool        required; // must be non-empty for the settings to count as usable
  bool        ascii;    // printable ASCII only (values we set ourselves);
                        // the others (WiFi, AP) may contain UTF-8
};

// ap_pass is required: 1.5.4 (IotWebConf) stays in AP mode while it is empty.
static const RescueKey RESCUE_KEYS[] = {
  { "ssid",        true,  false },
  { "pass",        false, false },
  { "be_endpoint", true,  true  },
  { "be_id",       true,  true  },
  { "be_token",    true,  true  },
  { "thing_name",  false, false },
  { "ap_pass",     true,  false },
};
#define RESCUE_FIELDS (sizeof(RESCUE_KEYS) / sizeof(RESCUE_KEYS[0]))

static int s_state = 0;

// Garbage is caught by: no terminator inside the buffer, control characters,
// or (for our own ASCII fields) bytes outside 0x20..0x7E.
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

// Reads the copy; false unless it is complete (marker "ok", written last by
// every update) and every value is plausible for its store field.
static bool readCopy(char copy[][RESCUE_MAX_LEN])
{
  Preferences p;
  if (!p.begin(RESCUE_NS, true)) return false;
  bool valid = p.getUChar("ok", 0) == 1;
  for (size_t i = 0; valid && i < RESCUE_FIELDS; i++)
  {
    const CfgField *f = Cfg_find(RESCUE_KEYS[i].key);
    valid = f && p.isKey(RESCUE_KEYS[i].key);
    String v = valid ? p.getString(RESCUE_KEYS[i].key, "") : String();
    valid = valid && v.length() < f->size && v.length() < RESCUE_MAX_LEN;
    if (valid)
    {
      strlcpy(copy[i], v.c_str(), RESCUE_MAX_LEN);
      valid = plausible(copy[i], f->size, RESCUE_KEYS[i].required, RESCUE_KEYS[i].ascii);
    }
  }
  p.end();
  return valid;
}

bool Rescue_import()
{
  char copy[RESCUE_FIELDS][RESCUE_MAX_LEN];
  if (!readCopy(copy)) return false;
  for (size_t i = 0; i < RESCUE_FIELDS; i++)
    Cfg_put(*Cfg_find(RESCUE_KEYS[i].key), String(copy[i]));
  s_state = 2;
  Log_Add(2010);
  DLOGLN("Config rescue: settings blob unreadable, connection settings taken from the rescue copy.");
  return true;
}

// A rewrite of the 2241-byte IotWebConf blob (by 1.5.4 after a rollback) needs
// about 75 free entries on top of the page NVS keeps empty for garbage
// collection (126 entries). The copy is only created or changed while that
// much stays free, so it never takes the room the blob needs.
#define RESCUE_MIN_FREE_ENTRIES (126 + 75 + 16)

void Rescue_update()
{
  const CfgField *f[RESCUE_FIELDS];
  for (size_t i = 0; i < RESCUE_FIELDS; i++)
  {
    f[i] = Cfg_find(RESCUE_KEYS[i].key);
    // Never copy defaults or garbage over a good copy.
    if (!f[i] || !plausible((const char *)f[i]->value, f[i]->size, RESCUE_KEYS[i].required, RESCUE_KEYS[i].ascii))
      return;
  }

  Preferences p;
  if (!p.begin(RESCUE_NS, false)) { Log_Add(2011); return; }

  bool marker = p.getUChar("ok", 0) == 1;
  bool changed[RESCUE_FIELDS];
  int  nChanged = 0;
  for (size_t i = 0; i < RESCUE_FIELDS; i++)
  {
    const char *v = (const char *)f[i]->value;
    changed[i] = !p.isKey(RESCUE_KEYS[i].key) || p.getString(RESCUE_KEYS[i].key, "") != v;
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
  for (size_t i = 0; ok && i < RESCUE_FIELDS; i++)
  {
    if (!changed[i]) continue;
    const char *v = (const char *)f[i]->value;
    p.putString(RESCUE_KEYS[i].key, v);
    ok = p.getString(RESCUE_KEYS[i].key, "\x01") == v; // empty values are valid
  }
  if (ok) ok = p.putUChar("ok", 1) == 1;
  p.end();

  if (ok) { if (s_state == 0) s_state = 1; Log_Add(2012); }
  else    { s_state = 0; Log_Add(2011); }
}

bool Rescue_fallback(const char *key, const char *blobValue, size_t size, String &out)
{
  size_t i = 0;
  while (i < RESCUE_FIELDS && strcmp(RESCUE_KEYS[i].key, key) != 0) i++;
  if (i == RESCUE_FIELDS) return false;
  if (plausible(blobValue, size, RESCUE_KEYS[i].required, RESCUE_KEYS[i].ascii)) return false;
  char copy[RESCUE_FIELDS][RESCUE_MAX_LEN];
  if (!readCopy(copy)) return false;
  out = copy[i];
  s_state = 2;
  return true;
}

bool Rescue_isRequired(const char *key)
{
  for (size_t i = 0; i < RESCUE_FIELDS; i++)
    if (strcmp(RESCUE_KEYS[i].key, key) == 0) return RESCUE_KEYS[i].required;
  return false;
}

int Rescue_state() { return s_state; }

// ---------------------------------------------------------------------------
// Config backup on the backend
// ---------------------------------------------------------------------------
#define BACKUP_INTERVAL_MS (24UL * 3600UL * 1000UL)

// Set from loop() (settings change) and the upload task; plain flags - a race
// only means one backup more, or one later.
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
  // Never overwrite the backend's copy with defaults: not with implausible
  // connection settings (e.g. a device that lost its ID).
  for (const RescueKey &k : RESCUE_KEYS)
  {
    const CfgField *f = Cfg_find(k.key);
    if (k.required && !(f->flags & CFG_SECRET) &&
        !plausible((const char *)f->value, f->size, true, k.ascii)) return "";
  }
  s_backup_due      = false;
  s_backup_inflight = true;

  // Every non-secret schema field, typed - the keys are the store keys, so the
  // remote config push can write a backup back unchanged.
  JsonDocument doc;
  size_t n;
  const CfgField *fields = Cfg_fields(n);
  for (size_t i = 0; i < n; i++)
  {
    const CfgField &f = fields[i];
    if (f.flags & CFG_SECRET) continue;
    switch (f.type)
    {
      case CfgType::Bool: doc[f.key] = ((CfgFlag *)f.value)->on;     break;
      case CfgType::Int:  doc[f.key] = atoi((const char *)f.value);  break;
      case CfgType::Str:  doc[f.key] = (const char *)f.value;        break;
    }
  }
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
