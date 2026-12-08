#pragma once
#include <sdkconfig.h>

// "-t<n>": test builds for the local long-term tests (0.3/tes, Z19, tks),
// delivered through the backend; the release will be plain "1.6.0".
#define FIRMWARE_VERSION "1.6.0-t11"
// Format of the settings store (config_store.cpp), reported to the backend as
// "cfg" (clients.cfg_version). "s1" = one NVS key per setting (1.6.0); before,
// this was IotWebConf's blob version "2906". Adding or removing settings does
// NOT change it — only a semantic migration of stored values would.
#define CONFIG_SCHEMA    "s1"

// Build target, sent to the backend as "hw" so it picks the matching binary
// from fw_releases/v<version>/<target>/. Must match the PlatformIO env names
// (and thereby the manifests/<version>/<env>/ folders).
#if defined(CONFIG_IDF_TARGET_ESP32C3)
#define FIRMWARE_TARGET "esp32c3"
#else
#define FIRMWARE_TARGET "esp32-nodemcu"
#endif
