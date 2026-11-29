#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include "shared_config.h"

// Everything stored in NVS (namespace "waffle") and the values loaded from it.
extern Preferences prefs;

extern int targetC, durationS;  // bake settings, also shown and edited on the Nano
extern int coilW, autoOffMin;   // heater power for the energy estimate; auto-off without lid movement (0 = off)
// Not adjustable: heating stops this far above the highest settable temperature.
constexpr int safeTempC = WAFFLE_MAX_TEMPERATURE_C + 10;

extern String activeLanguage, deviceHostname;
extern bool staticIpEnabled;
extern String staticIpText, subnetText, gatewayText, dnsText;
extern bool ntpEnabled;
extern String ntpServerName, timezoneName, timeFormat;
// One switch protects the web UI, the API and OTA. The user name is "admin" unless changed in Settings.
extern bool authEnabled, updatePasswordSet;
extern String adminUser, uiPassword;

// Set until the first Nano telemetry (or 1.5 s) when NVS has no bake settings yet: they are then
// imported from the Nano's EEPROM.
extern bool importTargetPending, importDurationPending;
// Bake settings changed on the Nano; saved to NVS 2 s after the last change.
extern bool settingsDirty;
extern uint32_t settingsChangedMs;

void loadSettings();
void startSettingsImportWait();  // starts the 1.5 s window for the EEPROM import
void settingsTick(uint32_t now);  // finishes the import and saves Nano-side changes

// getString() logs an error for a key that was never saved, so ask first.
String prefString(const char *key, const String &def);
bool validHostname(String host);
bool validUsername(const String &name);
bool validTimezone(const String &zone);
const char *timezoneRule(const String &zone);  // POSIX TZ rule; UTC for an unknown zone
String macSuffix();                            // last two MAC octets as four lower-case hex digits
