#pragma once
// WiFi state machine (1.6.0, replaces the one in IotWebConf and keeps its
// behaviour, which the field devices have relied on for years):
//  - boot: connect as STA if an SSID and an AP password are set and the config
//    pin is not pulled low, otherwise open the AP right away
//  - STA connect timeout 90 s -> AP (SSID = thingName, password = AP password)
//    (no captive portal since 1.6.0-t4; open http://192.168.4.1/)
//  - network not found (router off): AP for 30 s, then 90 s STA only, as with
//    IotWebConf (phones that know the AP would join a permanent one)
//  - network there but connection fails, or no SSID: AP (AP+STA) stays up
//    until the device is online; the STA is retried in the background every
//    60 s for at most 20 s, paused while a client is joined (at most 3 min)
//  - logs 7010-7016
//  - online: WiFi lost -> connecting again
//  - config pin low at boot, or no AP password: AP with the default password
//    "password" until the first client has left again
#include <Arduino.h>

void WifiMgr_begin(); // after Cfg_begin(): reads the config pin, starts the machine
void WifiMgr_loop();  // every loop(): state machine, LED, DNS, web server

bool WifiMgr_isAp();
bool WifiMgr_isOnline();
// /wifiSetup keeps the AP up (forced) while it tries new credentials; false
// lets the machine leave the AP again (unless it must stay there).
void WifiMgr_forceAp(bool force);
// Ends a forced AP and connects with the saved credentials right away
// (instead of the next background attempt) - after a failed /wifiSetup that
// came from the home network, so the browser there gets its answer soon.
void WifiMgr_reconnectNow();
void WifiMgr_setBlinkEnabled(bool enabled);

void WifiMgr_handleNotFound();
