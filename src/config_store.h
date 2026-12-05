#pragma once
// Settings store (1.6.0, replaces IotWebConf): one NVS key per setting in the
// Preferences namespaces "cfg" and "wifi". A missing key means "use the
// default", unknown keys are ignored — adding or removing a setting is a new or
// deleted row in the schema table (config_store.cpp), never a layout/version
// change that could reset the WiFi credentials of field devices.
#include <Arduino.h>

// A boolean setting. Keeps the isChecked() interface of the former IotWebConf
// checkbox objects, so their readers did not have to change.
struct CfgFlag
{
  volatile bool on;
  bool isChecked() const { return on; }
};

enum class CfgType : uint8_t { Bool, Int, Str };

enum : uint8_t
{
  CFG_SECRET           = 1, // never sent to the browser; empty form value = unchanged
  CFG_EMPTY_IS_DEFAULT = 2, // a stored empty string falls back to the default (zero-touch values)
};

struct CfgField
{
  const char *key;   // NVS key (max 15 chars). It is the stored identity: never rename.
  const char *ns;    // "cfg" or "wifi"
  CfgType     type;
  uint8_t     group; // index into the /config group titles, see Cfg_groupTitle()
  const char *label;
  void       *value; // CfgFlag* (Bool) or char buffer (Int as decimal text, Str)
  uint8_t     size;  // buffer size incl. terminator (Int, Str)
  int16_t     min;   // Int: range; Str: minimum length of a non-empty value
  int16_t     max;
  const char *def;   // default as text ("1"/"0" for Bool)
  uint8_t     flags;
};

// WiFi / device identity, owned by the store (the other settings keep their
// historical globals, see main.cpp).
extern char thingName[33];   // AP SSID, hostname, mDNS name
extern char cfg_ap_pass[33]; // AP password; also the /config password (user "admin")
extern char cfg_ssid[33];
extern char cfg_pass[33];
static const size_t CFG_WIFI_LEN = 32; // max SSID/password length (same as IotWebConf)

const CfgField *Cfg_fields(size_t &count);
const CfgField *Cfg_find(const char *key);
const char     *Cfg_groupTitle(uint8_t group); // nullptr past the last group

// Boot: imports the legacy IotWebConf blob if needed (legacy_import.cpp), then
// loads every setting into RAM. defaultThingName is used while none is stored.
void Cfg_begin(const char *defaultThingName);
void Cfg_load(); // NVS -> RAM, defaults for missing keys

// Current value as text, in the format Cfg_check()/Cfg_put() take.
String Cfg_text(const CfgField &f);
// "" if text is a valid value for f, otherwise an error message.
String Cfg_check(const CfgField &f, const String &text);
// Writes a value already accepted by Cfg_check() to NVS. Call Cfg_load() after
// the last put to make it live.
bool Cfg_put(const CfgField &f, const String &text);

// Persists confirmed-working WiFi credentials (/wifiSetup) and makes them live.
void Cfg_setWifi(const String &ssid, const String &pass);
