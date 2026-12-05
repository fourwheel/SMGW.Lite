#include "legacy_import.h"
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
