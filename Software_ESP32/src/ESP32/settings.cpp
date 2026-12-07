#include "settings.h"

Preferences prefs;

int targetC = WAFFLE_DEFAULT_TEMPERATURE_C, durationS = WAFFLE_DEFAULT_BAKE_TIME_S;
int coilW = 800, autoOffMin = 30;
int predictS = WAFFLE_DEFAULT_PREDICT_S;
int minTempC = WAFFLE_MIN_TEMPERATURE_C, maxTempC = WAFFLE_MAX_TEMPERATURE_C;
int preset1C = WAFFLE_PRESET1_TEMPERATURE_C, preset2C = WAFFLE_PRESET2_TEMPERATURE_C;
bool lidSensorInverted = false;
String activeLanguage = "en";
String deviceHostname = "oblatkovac";
bool staticIpEnabled = false;
String staticIpText = "", subnetText = "255.255.255.0", gatewayText = "", dnsText = "";
bool ntpEnabled = true;
String ntpServerName = "pool.ntp.org", timezoneName = "Europe/Bratislava", timeFormat = "24";
bool authEnabled = false, updatePasswordSet = false;
String adminUser = "admin";
String uiPassword;
bool importTargetPending = false, importDurationPending = false;
bool settingsDirty = false;
uint32_t settingsChangedMs = 0;

static uint32_t configWaitStartedMs = 0;

String prefString(const char *key, const String &def) { return prefs.isKey(key) ? prefs.getString(key, def) : def; }

// getEfuseMac() holds the first MAC octet in the lowest byte, so the last two octets are bits 32-47.
String macSuffix() {
  const uint64_t mac = ESP.getEfuseMac();
  char hex[5];
  snprintf(hex, sizeof(hex), "%02x%02x", (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
  return String(hex);
}

static String defaultHostname() { return String("oblatkovac-") + macSuffix(); }

// Suffix used by earlier firmware; a saved copy of it is replaced by the current default.
static String legacyHostname() {
  char host[24];
  snprintf(host, sizeof(host), "oblatkovac-%06x", (uint32_t)(ESP.getEfuseMac() & 0xFFFFFF));
  return String(host);
}

bool validHostname(String host) {
  host.trim();
  if (!host.length() || host.length() > 32 || host[0] == '-' || host[host.length() - 1] == '-') return false;
  for (size_t i = 0; i < host.length(); i++) {
    const char c = host[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) return false;
  }
  return true;
}

bool validUsername(const String &name) {
  if (name.length() < 3 || name.length() > 32) return false;
  for (size_t i = 0; i < name.length(); i++) {
    const char c = name[i];
    if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') return false;
  }
  return true;
}

struct TimeZoneRule {
  const char *name, *rule;
};
// The zones offered on the Settings page.
static const TimeZoneRule kTimeZones[] = {
  {"Europe/Bratislava", "CET-1CEST,M3.5.0,M10.5.0/3"},
  {"Europe/Prague", "CET-1CEST,M3.5.0,M10.5.0/3"},
  {"Europe/Berlin", "CET-1CEST,M3.5.0,M10.5.0/3"},
  {"Europe/London", "GMT0BST,M3.5.0/1,M10.5.0"},
  {"America/New_York", "EST5EDT,M3.2.0,M11.1.0"},
  {"America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0"},
  {"Asia/Tokyo", "JST-9"},
  {"UTC", "UTC0"},
};

bool validTimezone(const String &zone) {
  for (const TimeZoneRule &z : kTimeZones)
    if (zone == z.name) return true;
  return false;
}

bool validTemperatureRange(int lo, int hi) { return lo >= WAFFLE_MIN_TEMPERATURE_FLOOR_C && hi <= WAFFLE_MAX_TEMPERATURE_C && lo < hi; }

const char *timezoneRule(const String &zone) {
  for (const TimeZoneRule &z : kTimeZones)
    if (zone == z.name) return z.rule;
  return "UTC0";
}

void loadSettings() {
  prefs.begin("waffle", false);
  activeLanguage = prefString("language", "en");
  if (activeLanguage != "sk") activeLanguage = "en";
  deviceHostname = prefString("hostname", "");
  if (!deviceHostname.length() || deviceHostname == "oblatkovac" || deviceHostname == legacyHostname())
    deviceHostname = defaultHostname();
  staticIpEnabled = prefs.getBool("staticIpEnabled", false);
  staticIpText = prefString("staticIp", "");
  subnetText = prefString("subnet", "255.255.255.0");
  gatewayText = prefString("gateway", "");
  dnsText = prefString("dns", "");
  ntpEnabled = prefs.getBool("ntpEnabled", true);
  ntpServerName = prefString("ntpServer", "pool.ntp.org");
  timezoneName = prefString("timezone", "Europe/Bratislava");
  timeFormat = prefString("timeFormat", "24");
  if (timeFormat != "12") timeFormat = "24";
  minTempC = prefs.getInt("minTemp", WAFFLE_MIN_TEMPERATURE_C);
  maxTempC = prefs.getInt("maxTemp", WAFFLE_MAX_TEMPERATURE_C);
  if (!validTemperatureRange(minTempC, maxTempC)) {
    minTempC = WAFFLE_MIN_TEMPERATURE_C;
    maxTempC = WAFFLE_MAX_TEMPERATURE_C;
  }
  preset1C = constrain(prefs.getInt("preset1", WAFFLE_PRESET1_TEMPERATURE_C), minTempC, maxTempC);
  preset2C = constrain(prefs.getInt("preset2", WAFFLE_PRESET2_TEMPERATURE_C), minTempC, maxTempC);
  lidSensorInverted = prefs.getBool("lidInverted", false);
  importTargetPending = !prefs.isKey("target");
  importDurationPending = !prefs.isKey("duration");
  targetC = prefs.getInt("target", WAFFLE_DEFAULT_TEMPERATURE_C);
  if (targetC < minTempC || targetC > maxTempC) targetC = constrain(WAFFLE_DEFAULT_TEMPERATURE_C, minTempC, maxTempC);
  durationS = prefs.getInt("duration", WAFFLE_DEFAULT_BAKE_TIME_S);
  if (durationS < WAFFLE_MIN_BAKE_TIME_S || durationS > WAFFLE_MAX_BAKE_TIME_S) durationS = WAFFLE_DEFAULT_BAKE_TIME_S;
  coilW = constrain(prefs.getInt("coilW", 800), 50, 5000);
  adminUser = prefString("uiUser", "admin");
  if (!validUsername(adminUser)) adminUser = "admin";
  autoOffMin = constrain(prefs.getInt("autoOffMin", 30), 0, 240);
  predictS = constrain(prefs.getInt("predictS", WAFFLE_DEFAULT_PREDICT_S), 0, WAFFLE_MAX_PREDICT_S);
  uiPassword = prefString("uiPass", "");
  updatePasswordSet = uiPassword.length() > 0;
  // Migration from the separate "uiAuth"/"otaAuth" switches: either one turns the common switch on.
  authEnabled = prefs.isKey("auth") ? prefs.getBool("auth", false) : (prefs.getBool("uiAuth", false) || prefs.getBool("otaAuth", true));
  authEnabled = authEnabled && updatePasswordSet;
}

void startSettingsImportWait() { configWaitStartedMs = millis(); }

void settingsTick(uint32_t now) {
  if ((importTargetPending || importDurationPending) && now - configWaitStartedMs >= 1500) {
    if (importTargetPending) prefs.putInt("target", targetC);
    if (importDurationPending) prefs.putInt("duration", durationS);
    importTargetPending = false;
    importDurationPending = false;
  }
  if (settingsDirty && now - settingsChangedMs >= 2000) {
    prefs.putInt("target", targetC);
    prefs.putInt("duration", durationS);
    settingsDirty = false;
  }
}
