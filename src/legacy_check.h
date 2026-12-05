#pragma once
#include <Arduino.h>

// Temporary (1.6.0 development only), see legacy_check.cpp.
int  LegacyCheck_run(String *html);
void LegacyCheck_boot();
void Webserver_LegacyCheck();
