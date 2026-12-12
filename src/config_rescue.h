#pragma once
#include <Arduino.h>

// Rescue copy of the settings a device needs to reach the backend (since 1.5.4).
//
// 1.5.4 keeps WiFi, AP access, thing name and backend endpoint/ID/token as
// separate small keys in the NVS namespace "rescue", next to the IotWebConf
// blob, because a blob rewrite on a nearly full NVS can leave it unreadable.
// In 1.6.0 the copy has two jobs:
//  - Rescue_import(): if the blob cannot be read on the first boot of 1.6.0,
//    the connection settings come from the copy instead of the defaults.
//  - Rescue_update(): it follows changes made under 1.6.0, so that after a
//    rollback to 1.5.4 with a damaged blob, 1.5.4 restores current values.
// Namespace and key names are part of the persistent layout - do not rename.

// Writes the valid copy into the settings store (Cfg_put; Cfg_load() follows
// in Cfg_begin). True if a copy was imported (log 2010).
bool Rescue_import();

// For the import of a readable blob: if blobValue is not plausible for the
// rescue key (garbage, or empty while required - e.g. a lost backend ID) and
// the copy is valid, out = the copy's value and true. False for other keys.
bool Rescue_fallback(const char *key, const char *blobValue, size_t size, String &out);

// True for the connection settings that must not be empty (SSID, backend
// endpoint / ID / token, AP password).
bool Rescue_isRequired(const char *key);

// Refresh the copy from the live settings if they are plausible. Writes only
// the changed keys, and only while enough NVS stays free (else log 2013).
// Called at boot and after every settings change.
void Rescue_update();

// For the meter call (&rescue=): 0 = no valid copy, 1 = copy present,
// 2 = copy was imported at this boot.
int Rescue_state();

// Config backup on the backend (upload only, restore comes with the remote
// config push). The non-secret settings - every schema field without
// CFG_SECRET - are sent as percent-encoded JSON in the X-Cfg-Backup header of
// a meter call: after boot, after every settings change and once a day.
String Rescue_backupHeader(); // "" if not due, else the complete header line
void   Rescue_backupSent();   // after an acknowledged meter call that carried it
void   Rescue_backupDue();    // after a settings change
