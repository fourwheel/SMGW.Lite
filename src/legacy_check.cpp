// Temporary (1.6.0 development only): verifies the hand-written legacy blob
// reader against what IotWebConf itself loaded, field by field.
#include "legacy_check.h"
#include "legacy_import.h"
#include "app_globals.h"
#include "log_buffer.h"
#include "html_style.h"

static const char *liveValue(const char *id)
{
  struct { const char *id; const char *buf; } live[] = {
    { "iwcThingName",                     iotWebConf.getThingNameParameter()->valueBuffer },
    { "iwcApPassword",                    iotWebConf.getApPasswordParameter()->valueBuffer },
    { "iwcWifiSsid",                      iotWebConf.getWifiSsidParameter()->valueBuffer },
    { "iwcWifiPassword",                  iotWebConf.getWifiPasswordParameter()->valueBuffer },
    { "iwcApTimeout",                     iotWebConf.getApTimeoutParameter()->valueBuffer },
    { "led_blink",                        led_blink_object.valueBuffer },
    { "activate_IEC_Parser",              activate_IEC_Parser_object.valueBuffer },
    { "Meter_Value_Buffer_Size",          Meter_Value_Buffer_Size_object.valueBuffer },
    { "backend_endpoint",                 backend_endpoint_object.valueBuffer },
    { "backend_ID",                       backend_ID_object.valueBuffer },
    { "backend_token",                    backend_token_object.valueBuffer },
    { "backend_call_minute",              backend_call_minute_object.valueBuffer },
    { "UseSslCertValue",                  UseSslCert_object.valueBuffer },
    { "b_taf7",                           taf7_b_object.valueBuffer },
    { "taf7_param",                       taf7_param_object.valueBuffer },
    { "b_taf14",                          taf14_b_object.valueBuffer },
    { "taf14_param",                      taf14_param_object.valueBuffer },
    { "mystrom_PV",                       mystrom_PV_object.valueBuffer },
    { "mystrom_PV_IP",                    mystrom_PV_IP_object.valueBuffer },
    { "temperature_checkbock",            temperature_object.valueBuffer },
    { "config_temperature",               config_temperature_object.valueBuffer },
    { "config_solar",                     config_solar_object.valueBuffer },
    { "config_280",                       config_280_object.valueBuffer },
    { "DebugWifi",                        DebugSetOffline_object.valueBuffer },
    { "DebugFromOtherClient",             DebugFromOtherClient_object.valueBuffer },
    { "DebugMeterValueFromOtherClientIP", DebugMeterValueFromOtherClientIP_object.valueBuffer },
  };
  for (auto &l : live) if (strcmp(l.id, id) == 0) return l.buf;
  return nullptr;
}

static String esc(const char *s)
{
  String o;
  for (; *s; s++) {
    if (*s == '<') o += "&lt;"; else if (*s == '>') o += "&gt;";
    else if (*s == '&') o += "&amp;"; else if (*s == '"') o += "&quot;";
    else o += *s;
  }
  return o;
}

int LegacyCheck_run(String *html)
{
  static uint8_t blob[LEGACY_BLOB_SIZE];
  if (!Legacy_readBlob(blob)) {
    if (html) *html += "<tr><td colspan='5'>No IotWebConf blob with version 2906 found</td></tr>";
    return -1;
  }

  size_t n;
  const LegacyField *fields = Legacy_fields(n);
  int mismatches = 0;
  char val[129];
  for (size_t i = 0; i < n; i++)
  {
    const LegacyField &f = fields[i];
    Legacy_fieldText(blob, f, val);
    const char *live = liveValue(f.id);
    bool match = live && strncmp(val, live, f.len) == 0;
    if (!match) { mismatches++; if (!html) Log_Add(2100 + i); }
    if (html) {
      *html += "<tr><td>" + String(f.id) + "</td><td>" + String(f.offset) + "</td><td>" +
               (f.secret ? String(strlen(val)) + " chars" : esc(val)) + "</td><td>" +
               (f.secret ? String(live ? strlen(live) : 0) + " chars" : esc(live ? live : "-")) +
               "</td><td>" + (match ? "OK" : "<b>MISMATCH</b>") + "</td></tr>";
    }
  }
  return mismatches;
}

void LegacyCheck_boot()
{
  int m = LegacyCheck_run(nullptr);
  Log_Add(m == 0 ? 2010 : (m < 0 ? 2002 : 2011));
}

void Webserver_LegacyCheck()
{
  String rows;
  int m = LegacyCheck_run(&rows);
  String s = "<!DOCTYPE html><html><head><meta charset='UTF-8'><title>Legacy check</title>";
  s += HTML_STYLE_MODERN;
  s += "</head><body><div class='card' style='max-width:900px'><div class='card-title'>Legacy blob vs IotWebConf: ";
  s += m == 0 ? "all fields match" : (m < 0 ? "no blob" : String(m) + " mismatches");
  s += "</div><div class='tbl'><table><tr><th>Field</th><th>Offset</th><th>Blob</th><th>IotWebConf</th><th></th></tr>";
  s += rows;
  s += "</table></div></div></body></html>";
  server.send(200, "text/html", s);
}
