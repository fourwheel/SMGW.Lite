#include "webserver_config.h"
#include "log_buffer.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "app_globals.h"

void Param_configSaved(); // main.cpp

static const char CONFIG_STYLE[] =
  "*,*::before,*::after{box-sizing:border-box;margin:0;padding:0;}"
  "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;"
    "background:#f0f2f7;min-height:100vh;display:flex;flex-direction:column;"
    "align-items:center;padding:1.5rem 1rem 3rem;gap:.8rem;color:#1a1a1a;}"
  ".logo{font-size:1.4rem;font-weight:800;color:#1a3799;letter-spacing:-.02em;}"
  ".back{color:#1a3799;font-size:.85rem;text-decoration:none;width:100%;max-width:500px;}"
  ".card{background:#fff;border-radius:14px;border:1px solid #d0d8f0;"
    "padding:1.1rem 1.3rem;width:100%;max-width:500px;}"
  "input{padding:.55rem .7rem;border:1px solid #d0d8f0;border-radius:8px;"
    "font-size:.88rem;width:100%;background:#fff;margin-top:.3rem;}"
  "input:focus{outline:2px solid #1a3799;border-color:#1a3799;}"
  "input[type=checkbox]{width:auto;margin:8px 6px;transform:scale(1.4);}"
  "label{font-size:.84rem;font-weight:500;color:#444;display:block;margin-top:.8rem;}"
  "fieldset{border:1px solid #d0d8f0;border-radius:10px;padding:.8rem 1rem 1rem;margin-bottom:.8rem;}"
  "legend{font-size:.9rem;font-weight:700;color:#1a3799;padding:0 .4rem;}"
  "button{padding:.68rem;border-radius:8px;background:#1a3799;color:#fff;font-size:.88rem;"
    "font-weight:700;border:none;cursor:pointer;width:100%;margin-top:1rem;min-height:44px;}"
  ".em{font-size:.78rem;color:#c62828;}"
  ".hint{font-size:.78rem;color:#777;margin-top:.3rem;}"
  ".ok{font-size:.9rem;color:#2e7d32;font-weight:600;padding:.5rem 0;}"
  ".err{font-size:.9rem;color:#c62828;font-weight:600;padding:.5rem 0;}"
  "a{color:#1a3799;text-decoration:none;}";

static String esc(const String &s)
{
  String o;
  o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++)
  {
    char c = s[i];
    if      (c == '&')  o += "&amp;";
    else if (c == '<')  o += "&lt;";
    else if (c == '>')  o += "&gt;";
    else if (c == '"')  o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else                o += c;
  }
  return o;
}

// Page-only rules for the group "Messwerte & Sensoren". The store keeps its keys
// unchanged (they are the persistent layout); only this page combines them.
// A sensor is read and sent together: the hidden key is on if its primary or
// its second checkbox is checked. myStrom also delivers a temperature, so
// buf_temp (send the temperature, whatever its source) follows both the
// DS18B20 and myStrom (e.g. N41: myStrom on, DS18B20 off, temperature sent).
static const struct { const char *key, *primary, *also; } FOLLOWS[] = {
  { "buf_solar", "mystrom_on", nullptr      },
  { "buf_temp",  "temp_on",    "mystrom_on" },
};
// Not shown and never written by this page; the stored value (or default)
// stays in effect.
static const char *const HIDDEN_KEYS[] = { "led_blink" };
// Shown as "Netzbezug (1.8.0)": checked = a meter is attached = thermo_only off.
static const char INVERTED_KEY[] = "thermo_only";
// Row shown only while the checkbox is checked (it stays in the form, so the
// value is kept when the sensor is switched off).
static const struct { const char *key, *showIf; } SHOW_IF[] = {
  { "mystrom_ip",   "mystrom_on" },
  { "dbg_other_ip", "dbg_other"  },
};
// A change of one of these runs the backend connection test after saving.
static const char *const BACKEND_KEYS[] = { "be_endpoint", "be_id", "be_token" };

static bool isFollower(const char *key)
{
  for (const auto &l : FOLLOWS) if (strcmp(l.key, key) == 0) return true;
  return false;
}

static bool isHidden(const char *key)
{
  for (const char *k : HIDDEN_KEYS) if (strcmp(k, key) == 0) return true;
  return false;
}

// Checkbox state for the stored settings. A checkbox is only shown checked if
// the keys it is the primary for are on too, so a mixed state (e.g. DS18B20
// on, temperature not sent) becomes consistent with the next save.
static bool shownChecked(const CfgField &f)
{
  bool on = ((CfgFlag *)f.value)->on;
  if (strcmp(f.key, INVERTED_KEY) == 0) on = !on;
  for (const auto &l : FOLLOWS)
  {
    if (strcmp(l.primary, f.key) != 0) continue;
    const CfgField *h = Cfg_find(l.key);
    if (h && !((CfgFlag *)h->value)->on) on = false;
  }
  return on;
}

// Value as submitted by the form, in Cfg_check() format. An unchecked checkbox
// is simply absent from the form, hence "0".
static String formValue(const CfgField &f)
{
  if (f.type != CfgType::Bool) return server.arg(f.key);
  for (const auto &l : FOLLOWS)
    if (strcmp(l.key, f.key) == 0)
      return (server.hasArg(l.primary) || (l.also && server.hasArg(l.also))) ? "1" : "0";
  bool checked = server.hasArg(f.key);
  if (strcmp(f.key, INVERTED_KEY) == 0) checked = !checked;
  return checked ? "1" : "0";
}

// Runs the existing test (/testBackendConnectionRun) from the browser after a
// save that changed the backend settings. It blocks loop() for a few seconds
// like the test page in /sysinfo; telegrams queue up meanwhile and are drained
// frame by frame afterwards.
static String backendTestBanner()
{
  if (!WifiMgr_isOnline())
    return "<div class='hint'>Verbindungstest zum Backend nicht m&ouml;glich: Ger&auml;t ist nicht online. "
           "Sp&auml;ter unter Sysinfo &rarr; Backend Test pr&uuml;fen.</div>";
  return "<div id='bt' class='hint'>&#9203; Verbindung zum Backend wird gepr&uuml;ft&hellip;</div>"
         "<script>(function(){var e=document.getElementById('bt');"
         "function l(n,ok){return n+': '+(ok?'&#9989;':'&#10060;');}"
         "fetch('/testBackendConnectionRun').then(function(r){return r.json();}).then(function(d){"
         "e.innerHTML=d.host_ok?l('Backend erreichbar',1)+' &middot; '+l('Zertifikat',d.cert_ok)+' &middot; '+l('ID &amp; Token',d.auth_ok)"
         ":l('Backend erreichbar',0)+' (Endpoint oder Internet pr&uuml;fen)';"
         "e.className=(d.host_ok&&d.cert_ok&&d.auth_ok)?'ok':'err';"
         "}).catch(function(){e.innerHTML='Verbindungstest: keine Antwort vom Ger&auml;t';e.className='err';});"
         "})();</script>";
}

static void sendPage(bool fromForm, const String *errors, const String &banner)
{
  size_t n;
  const CfgField *fields = Cfg_fields(n);

  String s;
  s.reserve(9000);
  s += "<!DOCTYPE html><html lang='de'><head><meta charset='UTF-8'>"
       "<meta name='viewport' content='width=device-width,initial-scale=1,user-scalable=no'>"
       "<title>SmartMeterLite &ndash; Konfiguration</title>"
       "<link rel='icon' type='image/svg+xml' href='/favicon.ico'><style>";
  s += CONFIG_STYLE;
  s += "</style></head><body><div class='logo'>&#9889; SmartMeterLite</div>"
       "<a class='back' href='/sysinfo'>&#8592; Zur&uuml;ck</a><div class='card'>";
  s += banner;
  s += "<form method='post' action='/config'><input type='hidden' name='save' value='1'>";

  for (uint8_t g = 0; Cfg_groupTitle(g); g++)
  {
    // A group whose settings are all hidden (Advanced Sys Config: only
    // led_blink) is not shown at all.
    bool visible = false;
    for (size_t i = 0; i < n; i++)
      if (fields[i].group == g && !isFollower(fields[i].key) && !isHidden(fields[i].key)) visible = true;
    if (!visible) continue;
    s += "<fieldset><legend>";
    s += Cfg_groupTitle(g);
    s += "</legend>";
    if (g == 0) s += "<div class='hint'>WLAN-&Auml;nderungen wirken nach dem n&auml;chsten Neustart.</div>";
    for (size_t i = 0; i < n; i++)
    {
      const CfgField &f = fields[i];
      if (f.group != g) continue;
      if (isFollower(f.key) || isHidden(f.key)) continue; // set with its checkbox / not shown
      String id = f.key;
      bool wrapped = false;
      for (const auto &d : SHOW_IF) if (strcmp(d.key, f.key) == 0) wrapped = true;
      if (wrapped) s += "<div id='row_" + id + "'>";
      if (f.type == CfgType::Bool)
      {
        bool on = fromForm ? server.hasArg(f.key) : shownChecked(f);
        s += "<label><input type='checkbox' name='" + id + "' value='1'";
        if (on) s += " checked";
        s += "> ";
        s += f.label;
        s += "</label>";
      }
      else
      {
        s += "<label for='" + id + "'>";
        s += f.label;
        s += "</label><input id='" + id + "' name='" + id + "'";
        if (f.type == CfgType::Int)
          s += " type='number' min='" + String(f.min) + "' max='" + String(f.max) + "'";
        else
          s += String(" type='") + ((f.flags & CFG_SECRET) ? "password" : "text") +
               "' maxlength='" + String(f.size - 1) + "'";
        if (f.flags & CFG_SECRET)
          s += " placeholder='unver&auml;ndert (leer lassen)' autocomplete='new-password'";
        else
          s += " value='" + esc(fromForm ? server.arg(f.key) : Cfg_text(f)) + "'";
        s += ">";
      }
      if (errors && errors[i].length())
        s += "<div class='em'>" + errors[i] + "</div>";
      if (wrapped) s += "</div>";
    }
    s += "</fieldset>";
  }
  s += "<button type='submit'>Speichern</button></form></div><script>";
  for (const auto &d : SHOW_IF)
  {
    s += "(function(){var c=document.getElementsByName('";
    s += d.showIf;
    s += "')[0],r=document.getElementById('row_";
    s += d.key;
    s += "');if(!c||!r)return;function u(){r.style.display=c.checked?'':'none';}c.addEventListener('change',u);u();})();";
  }
  s += "</script></body></html>";

  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(200, "text/html; charset=UTF-8", s);
}

void Webserver_HandleConfig()
{
  // Same protection as IotWebConf: on the home network the page needs the AP
  // password (user "admin"); in AP mode joining the AP already required it.
  if (WifiMgr_isOnline() && !server.authenticate("admin", cfg_ap_pass))
  {
    server.requestAuthentication();
    return;
  }

  if (!server.hasArg("save")) { sendPage(false, nullptr, ""); return; }

  size_t n;
  const CfgField *fields = Cfg_fields(n);
  static const size_t MAX_FIELDS = 40;
  if (n > MAX_FIELDS) { server.send(500, "text/plain", "schema too large"); return; }
  String errors[MAX_FIELDS];

  // All or nothing: validate every field first, write only if all are valid.
  bool valid = true;
  for (size_t i = 0; i < n; i++)
  {
    if (isHidden(fields[i].key)) continue;
    String v = formValue(fields[i]);
    if ((fields[i].flags & CFG_SECRET) && v.isEmpty()) continue; // unchanged
    errors[i] = Cfg_check(fields[i], v);
    if (errors[i].length()) valid = false;
  }
  if (!valid)
  {
    sendPage(true, errors, "<div class='err'>Nicht gespeichert &ndash; bitte die markierten Felder korrigieren.</div>");
    return;
  }

  // Only changed values are written, so a setting never touched keeps
  // following its default.
  int written = 0, failed = 0;
  bool backendChanged = false;
  for (size_t i = 0; i < n; i++)
  {
    const CfgField &f = fields[i];
    if (isHidden(f.key)) continue;
    String v = formValue(f);
    if ((f.flags & CFG_SECRET) && v.isEmpty()) continue;
    if (v == Cfg_text(f)) continue;
    if (Cfg_put(f, v)) written++;
    else               failed++;
    for (const char *k : BACKEND_KEYS) if (strcmp(k, f.key) == 0) backendChanged = true;
  }
  Cfg_load(); // the page then shows what is really stored
  if (written > 0) Param_configSaved();
  // A rejected NVS write (e.g. no room on a nearly full NVS) used to be
  // reported as saved; the old value then silently stayed (t10 test on tes).
  if (failed > 0)
  {
    Log_Add(2015);
    sendPage(false, nullptr, "<div class='err'>Nicht (vollst&auml;ndig) gespeichert &ndash; Speicherfehler. Bitte erneut speichern.</div>");
    return;
  }
  sendPage(false, nullptr, String("<div class='ok'>&#9989; Konfiguration gespeichert &ndash; <a href='/'>Zur Startseite</a></div>") +
                           (backendChanged ? backendTestBanner() : String()));
}
