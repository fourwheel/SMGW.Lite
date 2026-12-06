#pragma once
#include <Arduino.h>

// Rescue copy of the settings a device needs to reach the backend (1.5.4).
//
// IotWebConf keeps all settings in one 2241-byte NVS blob. When that blob is
// rewritten on a nearly full NVS it can become partly unreadable (seen on a
// test device during the 1.6.0 work), and a field device with garbage WiFi or
// backend credentials can only be recovered by a site visit. The few fields
// needed to get back online — WiFi, AP access, backend endpoint/ID/token — are
// therefore also kept as separate small keys in their own namespace "rescue".
// The blob itself is never touched by this module.

// Call right after iotWebConf.init() and before the zero-touch defaults: if the
// blob is unreadable, all values from the copy are put into the IotWebConf
// parameter buffers; if it is readable, only the missing/garbled required
// fields are (RAM only; the blob is rewritten only by a normal config save).
void Rescue_restoreIfNeeded();

// Refresh the copy from the current settings, but only if the blob reads back
// cleanly and the required fields are plausible. Writes only the changed keys,
// and only while enough NVS stays free for a blob rewrite (else log 2013).
// Called from Param_configSaved() and once at boot.
void Rescue_update();

// For the meter call (&rescue=): 0 = no valid copy, 1 = copy present,
// 2 = copy was used at this boot.
int Rescue_state();

// Config backup on the backend (1.5.4, upload only). The non-secret settings
// are sent as percent-encoded JSON in the X-Cfg-Backup header of a meter call — once after
// boot, after every config save and then once a day — so a device that lost
// its settings can later get them back from the server (restore comes with the
// remote config push in 1.6.0). Keys use the 1.6.0 config store names.
// Passwords and the backend token are never included.
String Rescue_backupHeader(); // "" if not due, else the complete header line
void   Rescue_backupSent();   // after an acknowledged meter call that carried it
void   Rescue_backupDue();    // after a config save
