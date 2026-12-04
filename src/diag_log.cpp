#include "diag_log.h"
#if SMGW_DIAG
#include "app_globals.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#define DIAG_LOG_URL "https://api.smartmeterlite.de/v4/log.php"

volatile size_t  g_diag_tg_len      = 0;
uint8_t          g_diag_tg_snip[48] = {0};
volatile uint8_t g_diag_tg_snip_len = 0;

void Diag_LogPhp(const String& kv)
{
  if (!wifi_connected) return;
  String url = DIAG_LOG_URL;
  url += "?id="; url += backend_ID;
  url += "&";    url += kv;

  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(4000);
  WiFiClientSecure client;
  client.setInsecure();              // a log endpoint, not the backend
  if (http.begin(client, url)) { http.GET(); http.end(); }
}

void Diag_Tick()
{
  static unsigned long last = 0;
  if (g_diag_tg_len == 0) return;                          // nothing parsed yet
  if (last != 0 && millis() - last < 300000UL) return;     // at most every 5 min
  last = millis();

  // Hex of the snippet captured at parse time.
  String hex;
  uint8_t n = g_diag_tg_snip_len;
  hex.reserve((size_t)n * 2);
  for (uint8_t i = 0; i < n; i++) {
    char b[3];
    snprintf(b, sizeof(b), "%02x", g_diag_tg_snip[i]);
    hex += b;
  }
  String kv = "ev=tg&len=";
  kv += String((unsigned long)g_diag_tg_len);
  kv += "&hex=";
  kv += hex;
  Diag_LogPhp(kv);

  // Flush the pending device_logs so the timing/length codes reach the backend
  // even when nothing else forces an upload (the storm fix removed those forces).
  b_send_log_to_backend = true;
}
#endif
