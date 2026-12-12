#include "config_store.h"
#include "legacy_import.h"
#include "log_buffer.h"
#include "wifi_credentials.h"
#include <Preferences.h>

// ---------------------------------------------------------------------------
// RAM copies of the settings. The names are the historical IotWebConf ones, so
// the readers all over the code base stayed unchanged.
// ---------------------------------------------------------------------------
static const uint8_t STR_LEN = 128; // former STRING_LEN
static const uint8_t NUM_LEN = 5;   // former NUMBER_LEN (4 digits)
static const uint8_t ID_SIZE = 4;   // former ID_LEN (3 chars)

char thingName[33];
char cfg_ap_pass[33];
char cfg_ssid[33];
char cfg_pass[33];
static char autoThingName[33]; // "SMGWLite-<staticDelay>", used while none is stored

char backend_endpoint[STR_LEN];
char backend_ID[ID_SIZE];
char backend_token[STR_LEN];
char backend_call_minute[NUM_LEN];
char taf7_param[NUM_LEN];
char taf14_param[NUM_LEN];
char Meter_Value_Buffer_Size_Char[NUM_LEN]; // 0 = auto (16 KB reference budget), >0 = manual KB
char mystrom_PV_IP[STR_LEN];
char DebugMeterValueFromOtherClientIP[STR_LEN];

CfgFlag led_blink_object;
CfgFlag UseSslCert_object;
CfgFlag taf7_b_object;
CfgFlag taf14_b_object;
CfgFlag mystrom_PV_object;
CfgFlag temperature_object;
CfgFlag config_temperature_object; // the three buffer field flags: changing one
CfgFlag config_solar_object;       // re-initialises (clears) the meter buffer,
CfgFlag config_280_object;         // see Param_configSaved()
CfgFlag DebugSetOffline_object;
CfgFlag thermo_only_object;
CfgFlag log_verbose_object;
CfgFlag DebugFromOtherClient_object;

static const char *const GROUPS[] = {
  "WLAN &amp; Ger&auml;t", "Advanced Sys Config", "Telegram Param", "Backend Config",
  "Taf config", "Messwerte &amp; Sensoren", "Debug Helpers",
};

// ---------------------------------------------------------------------------
// Schema. A new setting is a new row here (with a new key) — nothing else. The
// defaults match what IotWebConf used; the zero-touch values come from
// wifi_credentials.h. Order within a group = order on the /config page.
// ---------------------------------------------------------------------------
#define B CfgType::Bool
#define I CfgType::Int
#define S CfgType::Str
static const CfgField FIELDS[] = {
  // key            ns      type grp label                                         value                              size     min  max  default                   flags
  { "thing_name",   "cfg",  S, 0, "Ger&auml;tename (AP-SSID, Hostname)",          thingName,                         33,      3,   0,  autoThingName,            CFG_EMPTY_IS_DEFAULT },
  { "ap_pass",      "wifi", S, 0, "AP-Passwort (auch Passwort f&uuml;r diese Seite, Benutzer admin)", cfg_ap_pass, 33,    8,   0,  WIFI_DEFAULT_AP_PASSWORD, CFG_SECRET | CFG_EMPTY_IS_DEFAULT },
  { "ssid",         "wifi", S, 0, "WLAN-SSID",                                    cfg_ssid,                          33,      0,   0,  WIFI_DEFAULT_SSID,        CFG_EMPTY_IS_DEFAULT },
  { "pass",         "wifi", S, 0, "WLAN-Passwort",                                cfg_pass,                          33,      8,   0,  WIFI_DEFAULT_PASSWORD,    CFG_SECRET },
  { "led_blink",    "cfg",  B, 1, "LED Blink",                                    &led_blink_object,                 0,       0,   0,  "1",                      0 },
  { "buf_kb",       "cfg",  I, 2, "Buffer budget (KB, 0=auto: 16 KB)",            Meter_Value_Buffer_Size_Char,      NUM_LEN, 0,   64, "0",                      0 },
  { "be_endpoint",  "cfg",  S, 3, "backend endpoint",                             backend_endpoint,                  STR_LEN, 0,   0,  DEFAULT_BACKEND_ENDPOINT, CFG_EMPTY_IS_DEFAULT },
  { "be_id",        "cfg",  S, 3, "backend ID",                                   backend_ID,                        ID_SIZE, 0,   0,  DEFAULT_BACKEND_ID,       CFG_EMPTY_IS_DEFAULT },
  { "be_token",     "cfg",  S, 3, "backend token",                                backend_token,                     STR_LEN, 0,   0,  DEFAULT_BACKEND_TOKEN,    CFG_SECRET | CFG_EMPTY_IS_DEFAULT },
  { "be_call_min",  "cfg",  I, 3, "backend Call Minute",                          backend_call_minute,               NUM_LEN, 1,   60, "2",                      0 },
  { "use_ssl_cert", "cfg",  B, 3, "Wirk-PKI (Use SSL Cert)",                      &UseSslCert_object,                0,       0,   0,  "1",                      0 },
  { "taf7_on",      "cfg",  B, 4, "Taf 7 activated",                              &taf7_b_object,                    0,       0,   0,  "1",                      0 },
  { "taf7_min",     "cfg",  I, 4, "Taf 7 minute",                                 taf7_param,                        NUM_LEN, 1,   60, "15",                     0 },
  { "taf14_on",     "cfg",  B, 4, "Taf 14 activated",                             &taf14_b_object,                   0,       0,   0,  "1",                      0 },
  { "taf14_s",      "cfg",  I, 4, "Taf 14 Meter Interval (s)",                    taf14_param,                       NUM_LEN, 1,  100, "60",                     0 },
  // Group 5 ("Messwerte & Sensoren") (webserver_config.cpp): thermo_only
  // appears inverted as "Netzbezug (1.8.0)" (off = no meter, only a DS18B20,
  // e.g. tks); buf_solar and buf_temp are not shown: buf_solar follows
  // mystrom_on, buf_temp follows temp_on OR mystrom_on (myStrom also delivers
  // a temperature). led_blink is not shown on the page any more.
  { "thermo_only",  "cfg",  B, 5, "Netzbezug (1.8.0)",                            &thermo_only_object,               0,       0,   0,  "0",                      0 },
  { "buf_280",      "cfg",  B, 5, "Netzeinspeisung (2.8.0)",                      &config_280_object,                0,       0,   0,  "1",                      0 },
  { "mystrom_on",   "cfg",  B, 5, "myStrom (PV-Erzeugung + Temperatur)",          &mystrom_PV_object,                0,       0,   0,  "0",                      0 },
  { "mystrom_ip",   "cfg",  S, 5, "myStrom-IP",                                   mystrom_PV_IP,                     STR_LEN, 0,   0,  "",                       0 },
  { "temp_on",      "cfg",  B, 5, "Temperatursensor (DS18B20)",                   &temperature_object,               0,       0,   0,  "0",                      0 },
  { "buf_temp",     "cfg",  B, 5, "Store Temperature in buffer",                  &config_temperature_object,        0,       0,   0,  "0",                      0 },
  { "buf_solar",    "cfg",  B, 5, "Store myStrom in buffer",                      &config_solar_object,              0,       0,   0,  "0",                      0 },
  { "dbg_offline",  "cfg",  B, 6, "Set Device offline (Pretend no Wifi)",         &DebugSetOffline_object,           0,       0,   0,  "0",                      0 },
  { "dbg_other",    "cfg",  B, 6, "Get Meter Value from other SMGWLite Client",   &DebugFromOtherClient_object,      0,       0,   0,  "0",                      0 },
  { "dbg_other_ip", "cfg",  S, 6, "IP to get Meter Values From",                  DebugMeterValueFromOtherClientIP,  STR_LEN, 0,   0,  "",                       0 },
  // Off: the high-volume routine entries 1010/1011/1017 and the value count
  // (100000+n) are not logged, see log_buffer.cpp.
  { "log_verbose",  "cfg",  B, 6, "Verbose log (TAF triggers, stores, value counts)", &log_verbose_object,      0,       0,   0,  "0",                      0 },
};
#undef B
#undef I
#undef S

const CfgField *Cfg_fields(size_t &count)
{
  count = sizeof(FIELDS) / sizeof(FIELDS[0]);
  return FIELDS;
}

const CfgField *Cfg_find(const char *key)
{
  for (const CfgField &f : FIELDS) if (strcmp(f.key, key) == 0) return &f;
  return nullptr;
}

const char *Cfg_groupTitle(uint8_t group)
{
  return group < sizeof(GROUPS) / sizeof(GROUPS[0]) ? GROUPS[group] : nullptr;
}

void Cfg_begin(const char *defaultThingName)
{
  strlcpy(autoThingName, defaultThingName, sizeof(autoThingName));
  Legacy_import(); // no-op unless the legacy blob is new or changed since the last import
  Cfg_load();
}

void Cfg_load()
{
  Preferences cfg, wifi;
  // Read-only: a namespace that does not exist yet just yields the defaults.
  cfg.begin("cfg", true);
  wifi.begin("wifi", true);
  for (const CfgField &f : FIELDS)
  {
    Preferences &p = strcmp(f.ns, "wifi") == 0 ? wifi : cfg;
    switch (f.type)
    {
      case CfgType::Bool:
        ((CfgFlag *)f.value)->on = p.getBool(f.key, f.def[0] == '1');
        break;
      case CfgType::Int:
      {
        int v = constrain((int)p.getInt(f.key, atoi(f.def)), f.min, f.max);
        snprintf((char *)f.value, f.size, "%d", v);
        break;
      }
      case CfgType::Str:
      {
        String s = p.getString(f.key, f.def);
        if ((f.flags & CFG_EMPTY_IS_DEFAULT) && s.isEmpty()) s = f.def;
        strlcpy((char *)f.value, s.c_str(), f.size);
        break;
      }
    }
  }
  // Zero-touch: without a stored SSID the default SSID is used (see above),
  // and then its password belongs to it too.
  if (wifi.getString("ssid", "").isEmpty()) strlcpy(cfg_pass, WIFI_DEFAULT_PASSWORD, sizeof(cfg_pass));
  wifi.end();
  cfg.end();
}

String Cfg_text(const CfgField &f)
{
  if (f.type == CfgType::Bool) return ((CfgFlag *)f.value)->on ? "1" : "0";
  return String((const char *)f.value);
}

String Cfg_check(const CfgField &f, const String &text)
{
  switch (f.type)
  {
    case CfgType::Bool:
      return (text == "0" || text == "1") ? "" : "must be 0 or 1";
    case CfgType::Int:
    {
      bool digits = text.length() > 0 && text.length() < f.size;
      for (size_t i = 0; digits && i < text.length(); i++) digits = isdigit((unsigned char)text[i]);
      if (!digits || text.toInt() < f.min || text.toInt() > f.max)
        return "Zahl von " + String(f.min) + " bis " + String(f.max);
      return "";
    }
    case CfgType::Str:
      if (text.length() > (size_t)(f.size - 1)) return "h&ouml;chstens " + String(f.size - 1) + " Zeichen";
      // Control characters would end up in HTTP headers (token) or break the page.
      for (size_t i = 0; i < text.length(); i++)
        if ((unsigned char)text[i] < 0x20) return "enth&auml;lt Steuerzeichen";
      if (f.min > 0 && text.length() > 0 && text.length() < (size_t)f.min)
        return "mindestens " + String(f.min) + " Zeichen";
      if (f.min > 0 && text.length() == 0 && !(f.flags & CFG_SECRET))
        return "mindestens " + String(f.min) + " Zeichen";
      return "";
  }
  return "invalid";
}

bool Cfg_put(const CfgField &f, const String &text)
{
  Preferences p;
  if (!p.begin(f.ns, false)) return false;
  size_t n = 0;
  switch (f.type)
  {
    case CfgType::Bool: n = p.putBool(f.key, text == "1");          break;
    case CfgType::Int:  n = p.putInt(f.key, text.toInt());          break;
    case CfgType::Str:  n = p.putString(f.key, text);
                        if (text.isEmpty()) n = 1; /* putString returns 0 for "" */ break;
  }
  p.end();
  return n > 0;
}

void Cfg_setWifi(const String &ssid, const String &pass)
{
  Preferences p;
  bool ok = p.begin("wifi", false);
  // putString returns 0 for "" (open network), so check by reading back.
  if (ok) { p.putString("ssid", ssid); p.putString("pass", pass); }
  ok = ok && p.getString("ssid", "") == ssid && p.getString("pass", "") == pass;
  p.end();
  // Still used until the next restart (the connection works); the log shows
  // that the device would come up with the old credentials after it.
  if (!ok) Log_Add(2015);
  strlcpy(cfg_ssid, ssid.c_str(), sizeof(cfg_ssid));
  strlcpy(cfg_pass, pass.c_str(), sizeof(cfg_pass));
}
