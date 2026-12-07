#include "wifi_manager.h"
#include "config_store.h"
#include "app_globals.h"
#include "debug_log.h"
#include "log_buffer.h"
#include <WiFi.h>
#include <ESPmDNS.h>

// Connect timeout as configured for IotWebConf before 1.6.0
// (setWifiConnectionTimeoutMs): long enough that a short router restart never
// opens the AP, short enough that a device with a broken connection soon
// offers it.
static const unsigned long CONNECT_TIMEOUT_MS = 90000;
// What follows depends on why the connection failed (1.6.0-t7):
//  - The network is not found (router off, out of range): nobody needs the AP.
//    It is shown briefly as with IotWebConf (30 s, then 90 s STA only), because
//    phones that know the AP join it by themselves when it is up all the time
//    (t6 test: every night the WiFi is off) - and a renamed SSID must still be
//    fixable on site.
//  - The network is there, but the connection fails (wrong password, router
//    replaced), or the device has no SSID: someone has to fix the settings, so
//    the AP stays up until the device is online again (t4: the 30 s AP was
//    hard to catch on site).
// The disconnect reasons of each attempt are collected (event callback, see
// onStaDisconnected): only "not found" (NO_AP_FOUND) and nothing else counts
// as not found; a wrong password gives AUTH_FAIL / handshake timeouts, and
// anything unclear keeps the AP up. Reasons are used instead of WiFi.status(),
// because the status is not reset by WiFi.begin(): after the router went off
// it still reads WL_CONNECTION_LOST (beacon timeout of the old connection)
// until the next event, and t7 counted that as "network there" (7016).
//
// While the AP stays up the STA is retried in the background (AP+STA). The ESP32 has one
// radio: during an attempt the AP follows the STA across channels and joined
// clients drop out. So an attempt runs at most STA_ATTEMPT_MS and is then
// stopped with WiFi.disconnect() - otherwise the core's auto-reconnect keeps
// retrying (and hopping) for good. Attempts pause while a client is joined,
// but never longer than STA_RETRY_MAX_MS: phones and laptops that know the AP
// join it by themselves whenever it appears (t4 test: Z19 stayed offline
// ~9 min after the router was back), so the pause must stay short.
// Log codes (state changes only, so a long outage does not fill the log):
// 7010 AP opened (once per outage), 7011 online again after the AP,
// 7012 first client joined, 7013 last client left, 7014 STA attempt despite a
// joined client, 7015 network not found -> short AP, 7016 network there but
// connection fails -> AP stays up (7015/7016 when the mode changes).
static const unsigned long AP_SHORT_MS      = 30000;
static const unsigned long STA_RETRY_MS     = 60000;
static const unsigned long STA_ATTEMPT_MS   = 20000;
static const unsigned long STA_RETRY_MAX_MS = 180000;
static const char DEFAULT_AP_PASSWORD[]       = "password"; // config pin / no AP password set

enum class WmState : uint8_t { Boot, Connecting, Ap, OnLine };
enum class ApClients : uint8_t { None, Has, Left };

static WmState       state             = WmState::Boot;
static ApClients     apClients         = ApClients::None;
static bool          forceDefaultPw    = false; // config pin was low at boot
static bool          forceAp           = false;
static bool          blinkEnabled      = true;
static bool          blinkOn           = false;
static unsigned long blinkOnMs         = 0, blinkOffMs = 0, lastBlink = 0;
static unsigned long stateSince        = 0;
static unsigned long staAttemptAt      = 0;     // last background STA attempt (AP state)
static bool          staAttempting     = false;
static bool          staForced         = false; // started despite a client (STA_RETRY_MAX_MS)
static volatile bool seenNoSsid        = false; // disconnect reasons of the current attempt
static volatile bool seenOtherFail     = false; // (set from the WiFi event task)
enum class ApMode : uint8_t { Unknown, Short, Stay };
static ApMode        apMode            = ApMode::Unknown; // since the last time online
static bool          apOpened          = false;           // 7010 logged since the last time online

static void sampleReset() { seenNoSsid = false; seenOtherFail = false; }
static void onStaDisconnected(arduino_event_id_t, arduino_event_info_t info)
{
  switch (info.wifi_sta_disconnected.reason)
  {
    case WIFI_REASON_NO_AP_FOUND:
      seenNoSsid = true;
      break;
    // An existing connection ended (router switched off, our own
    // WiFi.disconnect()): says nothing about why a new attempt fails. Such an
    // event can arrive just after sampleReset(), so it must not count.
    case WIFI_REASON_BEACON_TIMEOUT:
    case WIFI_REASON_ASSOC_LEAVE:
    case WIFI_REASON_AUTH_LEAVE:
    case WIFI_REASON_ASSOC_EXPIRE:
    case WIFI_REASON_AUTH_EXPIRE:
      break;
    default: // wrong password, handshake timeout, association refused, ...
      seenOtherFail = true;
      break;
  }
}
// Called when an attempt has run its full time without success.
static void decideApMode()
{
  ApMode m = (seenNoSsid && !seenOtherFail) ? ApMode::Short : ApMode::Stay;
  if (m != apMode) Log_Add(m == ApMode::Short ? 7015 : 7016);
  apMode = m;
}

static bool mustUseDefaultPw() { return forceDefaultPw || cfg_ap_pass[0] == '\0'; }
static bool mustStayInAp()     { return mustUseDefaultPw() || cfg_ssid[0] == '\0' || forceAp; }
static bool apStaysUp()        { return mustStayInAp() || apMode != ApMode::Short; }

static void setBlink(unsigned long repeatMs, unsigned dutyPercent)
{
  blinkOnMs  = repeatMs * dutyPercent / 100;
  blinkOffMs = repeatMs * (100 - dutyPercent) / 100;
}

static void doBlink()
{
  if (!blinkEnabled) return;
  unsigned long now = millis();
  if ((blinkOn ? blinkOnMs : blinkOffMs) < now - lastBlink)
  {
    blinkOn   = !blinkOn;
    lastBlink = now;
    digitalWrite(STATUS_PIN, blinkOn ? LOW : HIGH); // LED is active low
  }
}

static void changeState(WmState next)
{
  WmState prev = state;
  state      = next;
  stateSince = millis();

  switch (next)
  {
    case WmState::Ap:
      setBlink(300, mustUseDefaultPw() ? 50 : 90);
      if (prev == WmState::OnLine) MDNS.end();
      if (prev == WmState::Connecting || prev == WmState::OnLine) WiFi.disconnect(true);
      WiFi.mode(WIFI_AP_STA); // STA for the background attempts, see STA_RETRY_MS
      WiFi.softAP(thingName, mustUseDefaultPw() ? DEFAULT_AP_PASSWORD : cfg_ap_pass);
      // No captive portal (DNS catch-all) since 1.6.0-t4: iOS handled it
      // badly. The config pages are reached at http://192.168.4.1/.
      server.begin();
      apClients     = ApClients::None;
      staAttemptAt  = millis(); // the connect timeout just failed: wait a full interval
      staAttempting = false;
      if (!apOpened) { apOpened = true; Log_Add(7010); }
      DLOGLN("WiFi: AP mode");
      break;

    case WmState::Connecting:
      if (prev == WmState::Ap)
      {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_OFF);
      }
      if (prev == WmState::OnLine) MDNS.end();
      setBlink(1000, 50);
      // Order matters on the ESP32: the hostname must be set before the STA starts.
      WiFi.setHostname(thingName);
      WiFi.mode(WIFI_STA);
      WiFi.begin(cfg_ssid, cfg_pass);
      sampleReset();
      DLOGLN("WiFi: connecting");
      break;

    case WmState::OnLine:
      if (prev == WmState::Ap)
      {
        // A background attempt (or /wifiSetup) connected: drop the AP, keep the STA.
        WiFi.softAPdisconnect(true);
      }
      if (apOpened) Log_Add(7011);
      apOpened = false;
      apMode   = ApMode::Unknown;
      MDNS.begin(thingName);
      MDNS.addService("http", "tcp", 80);
      setBlink(8000, 2);
      server.begin();
      DLOGLN("WiFi: online");
      break;

    case WmState::Boot:
      break;
  }
}

void WifiMgr_begin()
{
  pinMode(CONFIG_PIN, INPUT_PULLUP);
  forceDefaultPw = digitalRead(CONFIG_PIN) == LOW;
  pinMode(STATUS_PIN, OUTPUT);
  digitalWrite(STATUS_PIN, HIGH); // off
  // The credentials live in the "wifi" namespace; the WiFi driver must not
  // keep a second, diverging copy of its own in NVS.
  WiFi.persistent(false);
  WiFi.onEvent(onStaDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  state = WmState::Boot;
}

void WifiMgr_loop()
{
  doBlink();
  switch (state)
  {
    case WmState::Boot:
      changeState(mustStayInAp() ? WmState::Ap : WmState::Connecting);
      break;

    case WmState::Ap:
    {
      int stations = WiFi.softAPgetStationNum();
      if (apClients != ApClients::Has && stations > 0) { apClients = ApClients::Has; Log_Add(7012); }
      else if (apClients == ApClients::Has && stations == 0)
      {
        apClients      = ApClients::Left;
        forceDefaultPw = false; // the config pin opens the AP once, not forever
        Log_Add(7013);
      }

      // Online again: the AP goes off - but not while it must stay: /wifiSetup
      // holds it (forceAp) until the new credentials are confirmed, and as
      // before with IotWebConf, a config-pin AP stays until its client has
      // left and a device without AP password stays in the AP.
      if (!mustStayInAp() && WiFi.status() == WL_CONNECTED)
      {
        staAttempting = false;
        changeState(WmState::OnLine);
        return;
      }

      // Short AP (network not found): back to a 90 s STA-only attempt after
      // 30 s without a client, or as soon as the last client left - the
      // IotWebConf cycle. Unlike IotWebConf not later than STA_RETRY_MAX_MS
      // with a client either: a phone that joined by itself may stay for good.
      if (!apStaysUp())
      {
        if (staAttempting) { WiFi.disconnect(); staAttempting = false; }
        unsigned long open = millis() - stateSince;
        if (apClients == ApClients::Left || open > STA_RETRY_MAX_MS ||
            (open > AP_SHORT_MS && apClients != ApClients::Has))
        {
          changeState(WmState::Connecting);
          return;
        }
      }
      // AP stays up: background STA attempts (see STA_RETRY_MS). Not while it
      // must stay (no SSID, config pin / no AP password, /wifiSetup running).
      else if (mustStayInAp()) staAttempting = false;
      else
      {
        unsigned long since = millis() - staAttemptAt;
        if (staAttempting && since > STA_ATTEMPT_MS)
        {
          WiFi.disconnect(); // ends the attempt; the core does not retry this
          staAttempting = false;
          decideApMode();    // e.g. the router was switched off meanwhile -> short AP
        }
        else if (staAttempting && stations > 0 && !staForced)
        {
          WiFi.disconnect(); // a client joined: leave the radio to the AP
          staAttempting = false;
        }
        else if (!staAttempting && ((stations == 0 && since > STA_RETRY_MS) || since > STA_RETRY_MAX_MS))
        {
          WiFi.begin(cfg_ssid, cfg_pass);
          sampleReset();
          staForced     = stations > 0;
          if (staForced) Log_Add(7014);
          staAttempting = true;
          staAttemptAt  = millis();
        }
      }
      server.handleClient();
      break;
    }

    case WmState::Connecting:
      if (WiFi.status() == WL_CONNECTED) changeState(WmState::OnLine);
      else
      {
        if (millis() - stateSince > CONNECT_TIMEOUT_MS)
        {
          decideApMode();
          WiFi.disconnect(true);
          changeState(WmState::Ap);
        }
      }
      break;

    case WmState::OnLine:
      server.handleClient();
      // A handler may have left this state: /wifiSetup switches to the forced
      // AP and starts its own attempt. Falling through to the check below then
      // saw the STA down and went to Connecting with the OLD credentials - the
      // device reconnected with them, and /wifiStatus took that for success
      // when the SSID was the same, saving a wrong new password (t8 test).
      if (state != WmState::OnLine) break;
      if (WiFi.status() != WL_CONNECTED) changeState(WmState::Connecting);
      break;
  }
}

bool WifiMgr_isAp()     { return state == WmState::Ap; }
bool WifiMgr_isOnline() { return state == WmState::OnLine; }

void WifiMgr_forceAp(bool force)
{
  if (forceAp == force) return;
  forceAp = force;
  // Releasing it changes nothing at once: the AP state goes online if the STA
  // is connected (new credentials confirmed), else resumes its attempts.
  if (force && state != WmState::Ap) changeState(WmState::Ap);
}

void WifiMgr_reconnectNow()
{
  forceAp = false;
  // Not while the AP must stay for other reasons (no SSID, config pin / no AP
  // password). Connecting falls back to the AP after CONNECT_TIMEOUT_MS as
  // usual if the saved credentials do not work either.
  if (state == WmState::Ap && !mustStayInAp()) changeState(WmState::Connecting);
}

void WifiMgr_setBlinkEnabled(bool enabled) { blinkEnabled = enabled; }

void WifiMgr_handleNotFound()
{
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(404, "text/plain", "Requested a non-existing page\n\nURI: " + server.uri() + "\n");
}
