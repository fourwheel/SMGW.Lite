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
// Since 1.6.0-t4 the AP then stays up until the device is online again
// (IotWebConf: 30 s AP, then 90 s STA only - the AP was hard to catch on site).
// Meanwhile the STA is retried in the background (AP+STA). The ESP32 has one
// radio: during an attempt the AP follows the STA across channels and joined
// clients drop out. So an attempt runs at most STA_ATTEMPT_MS and is then
// stopped with WiFi.disconnect() - otherwise the core's auto-reconnect keeps
// retrying (and hopping) for good. Attempts pause while a client is joined,
// but never longer than STA_RETRY_MAX_MS: phones and laptops that know the AP
// join it by themselves whenever it appears (t4 test: Z19 stayed offline
// ~9 min after the router was back), so the pause must stay short.
// Log codes (state changes only, so a long outage does not fill the log):
// 7010 AP opened, 7011 AP closed (online), 7012 first client joined,
// 7013 last client left, 7014 STA attempt despite a joined client.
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

static bool mustUseDefaultPw() { return forceDefaultPw || cfg_ap_pass[0] == '\0'; }
static bool mustStayInAp()     { return mustUseDefaultPw() || cfg_ssid[0] == '\0' || forceAp; }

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
      Log_Add(7010);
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
      DLOGLN("WiFi: connecting");
      break;

    case WmState::OnLine:
      if (prev == WmState::Ap)
      {
        // A background attempt (or /wifiSetup) connected: drop the AP, keep the STA.
        WiFi.softAPdisconnect(true);
        Log_Add(7011);
      }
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

      // Background STA attempts (see STA_RETRY_MS). Not while the AP must stay
      // (no SSID, config pin / no AP password, /wifiSetup in progress).
      if (mustStayInAp()) staAttempting = false;
      else
      {
        unsigned long since = millis() - staAttemptAt;
        if (staAttempting && (since > STA_ATTEMPT_MS || (stations > 0 && !staForced)))
        {
          WiFi.disconnect(); // ends the attempt; the core does not retry this
          staAttempting = false;
        }
        else if (!staAttempting && ((stations == 0 && since > STA_RETRY_MS) || since > STA_RETRY_MAX_MS))
        {
          WiFi.begin(cfg_ssid, cfg_pass);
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
      else if (millis() - stateSince > CONNECT_TIMEOUT_MS)
      {
        WiFi.disconnect(true);
        changeState(WmState::Ap);
      }
      break;

    case WmState::OnLine:
      server.handleClient();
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

void WifiMgr_setBlinkEnabled(bool enabled) { blinkEnabled = enabled; }

void WifiMgr_handleNotFound()
{
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(404, "text/plain", "Requested a non-existing page\n\nURI: " + server.uri() + "\n");
}
