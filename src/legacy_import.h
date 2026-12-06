#pragma once
#include <Arduino.h>

// Read-only access to the config blob that IotWebConf (CONFIG_VERSION "2906",
// used by every firmware before 1.6.0) left in NVS. This blob must never be
// written again: after an OTA rollback the previous firmware boots from it.

enum class LegacyKind : uint8_t { Text, Checkbox, Number };

struct LegacyField {
  const char* id;      // old IotWebConf parameter id
  uint16_t    offset;  // byte offset inside the blob
  uint8_t     len;     // fixed storage length of the parameter
  LegacyKind  kind;
  bool        secret;  // never shown in clear text
  const char* ns;      // target Preferences namespace, nullptr = not imported
  const char* key;     // target Preferences key
};

static const size_t LEGACY_BLOB_SIZE = 2241;

const LegacyField* Legacy_fields(size_t &count);
// Reads the first LEGACY_BLOB_SIZE bytes of the blob into buf. False if the blob
// is missing, too short, or doesn't start with the expected CONFIG_VERSION.
bool Legacy_readBlob(uint8_t *buf);
// NUL-terminated copy of one field (out must hold f.len + 1 bytes).
void Legacy_fieldText(const uint8_t *blob, const LegacyField &f, char *out);

// Copies the blob into the settings store (config_store) when it was never
// imported or has changed since (CRC marker "imp_crc" in "cfg", written last,
// so an interrupted import simply runs again). A changed blob means an older
// firmware ran in between (OTA rollback / downgrade) and its settings win.
// Logs 2000 (first import), 2001 (re-import) or once 2002 (no blob: defaults);
// additionally 2003 (garbage text value skipped) and 2014 (connection setting
// taken from the rescue copy).
void Legacy_import();
