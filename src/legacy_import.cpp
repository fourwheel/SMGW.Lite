#include "legacy_import.h"
#include "config_store.h"
#include "log_buffer.h"
#include "config_rescue.h"
#include <Preferences.h>
#include <nvs.h>

// Layout of the IotWebConf blob for CONFIG_VERSION "2906": the 4 version bytes,
// then every parameter at its fixed storage length, in registration order —
// IotWebConf's system parameters first (IotWebConf.cpp constructor), then the
// custom groups in the order Param_setup() added them. Checkboxes store
// "selected" when checked. Frozen: it describes data already in the field.
static const LegacyField LEGACY_FIELDS[] = {
  // id                                 offset len  kind                  secret ns      key
  { "iwcThingName",                       4,  33, LegacyKind::Text,     false, "cfg",  "thing_name"   },
  { "iwcApPassword",                     37,  33, LegacyKind::Text,     true,  "wifi", "ap_pass"      },
  { "iwcWifiSsid",                       70,  33, LegacyKind::Text,     false, "wifi", "ssid"         },
  { "iwcWifiPassword",                  103,  33, LegacyKind::Text,     true,  "wifi", "pass"         },
  { "iwcApTimeout",                     136,  33, LegacyKind::Number,   false, nullptr, nullptr       },
  { "led_blink",                        169, 128, LegacyKind::Checkbox, false, "cfg",  "led_blink"    },
  { "activate_IEC_Parser",              297, 128, LegacyKind::Checkbox, false, nullptr, nullptr       },
  { "Meter_Value_Buffer_Size",          425,   5, LegacyKind::Number,   false, "cfg",  "buf_kb"       },
  { "backend_endpoint",                 430, 128, LegacyKind::Text,     false, "cfg",  "be_endpoint"  },
  { "backend_ID",                       558,   4, LegacyKind::Text,     false, "cfg",  "be_id"        },
  { "backend_token",                    562, 128, LegacyKind::Text,     true,  "cfg",  "be_token"     },
  { "backend_call_minute",              690,   5, LegacyKind::Number,   false, "cfg",  "be_call_min"  },
  { "UseSslCertValue",                  695, 128, LegacyKind::Checkbox, false, "cfg",  "use_ssl_cert" },
  { "b_taf7",                           823, 128, LegacyKind::Checkbox, false, "cfg",  "taf7_on"      },
  { "taf7_param",                       951,   5, LegacyKind::Number,   false, "cfg",  "taf7_min"     },
  { "b_taf14",                          956, 128, LegacyKind::Checkbox, false, "cfg",  "taf14_on"     },
  { "taf14_param",                     1084,   5, LegacyKind::Number,   false, "cfg",  "taf14_s"      },
  { "mystrom_PV",                      1089, 128, LegacyKind::Checkbox, false, "cfg",  "mystrom_on"   },
  { "mystrom_PV_IP",                   1217, 128, LegacyKind::Text,     false, "cfg",  "mystrom_ip"   },
  { "temperature_checkbock",           1345, 128, LegacyKind::Checkbox, false, "cfg",  "temp_on"      },
  { "config_temperature",              1473, 128, LegacyKind::Checkbox, false, "cfg",  "buf_temp"     },
  { "config_solar",                    1601, 128, LegacyKind::Checkbox, false, "cfg",  "buf_solar"    },
  { "config_280",                      1729, 128, LegacyKind::Checkbox, false, "cfg",  "buf_280"      },
  { "DebugWifi",                       1857, 128, LegacyKind::Checkbox, false, "cfg",  "dbg_offline"  },
  { "DebugFromOtherClient",            1985, 128, LegacyKind::Checkbox, false, "cfg",  "dbg_other"    },
  { "DebugMeterValueFromOtherClientIP",2113, 128, LegacyKind::Text,     false, "cfg",  "dbg_other_ip" },
};

static const char LEGACY_VERSION[4] = { '2', '9', '0', '6' };

const LegacyField* Legacy_fields(size_t &count)
{
  count = sizeof(LEGACY_FIELDS) / sizeof(LEGACY_FIELDS[0]);
  return LEGACY_FIELDS;
}

bool Legacy_readBlob(uint8_t *buf)
{
  // Raw read-only NVS access on purpose: EEPROM.begin() rewrites the blob when
  // the requested size differs from the stored one.
  nvs_handle_t h;
  if (nvs_open("eeprom", NVS_READONLY, &h) != ESP_OK) return false;

  size_t size = 0;
  bool ok = nvs_get_blob(h, "eeprom", nullptr, &size) == ESP_OK && size >= LEGACY_BLOB_SIZE;
  if (ok)
  {
    uint8_t *tmp = (uint8_t *)malloc(size);
    ok = tmp && nvs_get_blob(h, "eeprom", tmp, &size) == ESP_OK;
    if (ok) memcpy(buf, tmp, LEGACY_BLOB_SIZE);
    free(tmp);
  }
  nvs_close(h);
  return ok && memcmp(buf, LEGACY_VERSION, sizeof(LEGACY_VERSION)) == 0;
}

void Legacy_fieldText(const uint8_t *blob, const LegacyField &f, char *out)
{
  memcpy(out, blob + f.offset, f.len);
  out[f.len] = '\0';
}

static uint32_t crc32(const uint8_t *data, size_t len)
{
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < len; i++)
  {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return ~crc;
}

// No control bytes (UTF-8 is fine: WiFi names and passwords may contain it).
static bool textPlausible(const char *s)
{
  for (; *s; s++)
    if ((uint8_t)*s < 0x20 || (uint8_t)*s == 0x7F) return false;
  return true;
}

void Legacy_import()
{
  bool     marker;
  uint32_t importedCrc;
  {
    Preferences p;
    marker      = p.begin("cfg", true) && p.isKey("imp_crc");
    importedCrc = marker ? p.getUInt("imp_crc", 0) : 0;
    p.end();
  }

  uint8_t *blob = (uint8_t *)malloc(LEGACY_BLOB_SIZE);
  if (!blob || !Legacy_readBlob(blob))
  {
    free(blob);
    // No readable blob. If 1.5.4+ left a rescue copy, the blob exists but got
    // damaged: take the connection settings from the copy (log 2010), the
    // rest keeps its defaults. Otherwise it is a new device or erased flash:
    // the schema defaults and zero-touch values apply (log 2002). The marker
    // (0) keeps this from running on every boot; should an older firmware
    // write a readable blob later, its CRC differs and it is imported.
    if (!marker && blob)
    {
      if (!Rescue_import()) Log_Add(2002);
      Preferences p;
      p.begin("cfg", false);
      p.putUInt("imp_crc", 0);
      p.end();
    }
    return;
  }

  uint32_t crc = crc32(blob, LEGACY_BLOB_SIZE);
  if (marker && importedCrc == crc) { free(blob); return; }

  size_t n;
  const LegacyField *fields = Legacy_fields(n);
  char val[129];
  bool garbage = false, rescued = false, keptEmpty = false;
  for (size_t i = 0; i < n; i++)
  {
    const LegacyField &lf = fields[i];
    const CfgField *f = lf.key ? Cfg_find(lf.key) : nullptr;
    if (!f) continue; // dropped setting (AP timeout, IEC parser flag)
    Legacy_fieldText(blob, lf, val);
    String text;
    switch (f->type)
    {
      case CfgType::Bool: text = strcmp(val, "selected") == 0 ? "1" : "0"; break;
      // Out-of-range numbers are clamped; the readers did max(1, atoi()) before.
      case CfgType::Int:  text = String(constrain(atoi(val), (int)f->min, (int)f->max)); break;
      case CfgType::Str:
      {
        // A partly overwritten blob (seen on a nearly full NVS) shows as
        // control bytes or a missing terminator. For the connection settings
        // the rescue copy steps in, also for an empty required value (lost
        // backend ID). Other garbage is not imported: the field keeps its
        // previous / default value.
        String copy;
        if (Rescue_fallback(lf.key, val, min((size_t)lf.len, (size_t)f->size), copy)) { text = copy; rescued = true; break; }
        // Empty required connection value and no rescue copy (NVS too full
        // for one, log 2013): keep our own value. Seen on tes: a stale blob
        // with an empty backend ID, re-imported after a rollback to 1.5.4,
        // would otherwise wipe the working ID and leave the device at 403.
        if (val[0] == '\0' && Rescue_isRequired(lf.key)) { keptEmpty = true; continue; }
        if (strnlen(val, lf.len) >= lf.len || !textPlausible(val)) { garbage = true; continue; }
        text = String(val).substring(0, f->size - 1);
        break;
      }
    }
    Cfg_put(*f, text);
  }
  if (garbage) Log_Add(2003);
  if (rescued) Log_Add(2014);
  if (keptEmpty) Log_Add(2016);

  Preferences p;
  p.begin("cfg", false);
  p.putUInt("imp_crc", crc); // last: only a complete import counts
  p.end();
  free(blob);
  Log_Add(marker ? 2001 : 2000);
}
