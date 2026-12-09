#include "web_api.h"

#include <Update.h>
#include <WiFi.h>
#include "auth.h"
#include "bake.h"
#include "build_info.h"
#include "firmware_version.h"
#include "json_out.h"
#include "nano_link.h"
#include "net.h"
#include "persist.h"
#include "settings.h"
#include "stats.h"
#include "web_bundle.h"
#include "web_json.h"

WebServer server(80);

void redirectTo(const String &location) {
  server.sendHeader("Location", location);
  server.send(302, "text/plain", "");
}

static String jsonEscape(const String &value) {
  String out;
  out.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); i++) {
    const char c = value[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if ((uint8_t)c >= 0x20) out += c;
  }
  return out;
}

// Large and frequent answers are streamed: a 200 header without a length, then the body in pieces.
// The server ends the chunked body itself once the handler returns.
static void sendToClient(const char *data, size_t len) { server.sendContent(data, len); }
static void beginStream(const char *type) {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, type, "");
}

// The page, the translations and the icon only change with the firmware. The browser keeps a copy and asks
// each time with If-None-Match; while WEB_ETAG still matches, a short 304 answer replaces the download.
static bool notModified() {
  server.sendHeader("Cache-Control", "no-cache");
  server.sendHeader("ETag", WEB_ETAG);
  if (server.header("If-None-Match") != WEB_ETAG) return false;
  server.send(304);
  return true;
}

// Dashboard, settings, Wi-Fi setup and sign-in are views of one gzipped page; the script picks the view from the URL.
static void sendApp() {
  if (notModified()) return;
  server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, "text/html; charset=utf-8", (PGM_P)WEB_APP_GZ, WEB_APP_GZ_LEN);
}

// A restart is scheduled and done from loop() a little later, so the HTTP answer has left the device first.
static uint32_t restartAtMs = 0;
static bool restartSave = true;
void scheduleRestart(uint32_t delayMs, bool save) {
  restartAtMs = millis() + delayMs;
  if (!restartAtMs) restartAtMs = 1;
  restartSave = save;
}
void restartTick(uint32_t now) {
  if (!restartAtMs || (int32_t)(now - restartAtMs) < 0) return;
  if (restartSave) persistSaveNow();
  ESP.restart();
}

static void sendFavicon() {
  if (notModified()) return;
  server.send_P(200, "image/svg+xml", (PGM_P)WEB_FAVICON_SVG, WEB_FAVICON_SVG_LEN);
}

static void handleRoot() {
  const bool settings = server.uri() == "/settings";
  // On the setup network a visitor who is not signed in goes straight to Wi-Fi setup.
  if (apOpenAccess() && !settings && !isAuthenticated()) {
    redirectTo("/wifi");
    return;
  }
  if (!pageAuthorized(settings ? "/settings" : "/")) return;
  sendApp();
}

static void handleWifi() {
  if (!apOpenAccess() && !pageAuthorized("/wifi")) return;
  sendApp();
}

static void handleLoginPage() {
  if (isAuthenticated()) {
    redirectTo("/");
    return;
  }
  sendApp();
}

static void handleSaveWifi() {
  if (!apOpenAccess() && !authorized()) return;
  prefs.putString("ssid", server.arg("ssid"));
  prefs.putString("wifiPass", server.arg("pass"));
  Serial.printf("[ESP] Saved Wi-Fi network '%s'; rebooting\n", server.arg("ssid").c_str());
  server.send(200, "text/plain", "Saved. Restarting…");
  scheduleRestart(500);
}

// Reading the language is open (the sign-in page needs it); saving it needs a login, except on the setup network.
static void handleLanguage() {
  if (server.method() == HTTP_POST) {
    if (!apOpenAccess() && !authorized()) return;
    const String requested = server.arg("language");
    if (requested != "sk" && requested != "en") {
      server.send(400, "application/json", "{\"error\":\"Unsupported language\"}");
      return;
    }
    activeLanguage = requested;
    prefs.putString("language", activeLanguage);
    Serial.printf("[ESP] UI language set to %s\n", activeLanguage.c_str());
  }
  server.send(200, "application/json", String("{\"language\":\"") + activeLanguage + "\"}");
}

static void handleTranslations() {
  if (notModified()) return;
  const bool sk = server.arg("lang") == "sk";
  server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, "application/json; charset=utf-8", (PGM_P)(sk ? WEB_LANG_SK_GZ : WEB_LANG_EN_GZ), sk ? WEB_LANG_SK_GZ_LEN : WEB_LANG_EN_GZ_LEN);
}

static bool wifiScanRunning = false;
static void handleWifiScan() {
  if (!apOpenAccess() && !authorized()) return;
  if (server.hasArg("start") && !wifiScanRunning) {
    Serial.println(F("[ESP] Scanning nearby Wi-Fi networks"));
    const int result = WiFi.scanNetworks(true);
    wifiScanRunning = (result == WIFI_SCAN_RUNNING);
    if (result >= 0) wifiScanRunning = false;
  }
  const int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) {
    server.send(200, "application/json", "{\"state\":\"scanning\",\"networks\":[]}");
    return;
  }
  if (count < 0) {
    Serial.printf("[ESP] Wi-Fi scan failed (%d)\n", count);
    wifiScanRunning = false;
    WiFi.scanDelete();
    server.send(200, "application/json", "{\"state\":\"failed\",\"networks\":[]}");
    return;
  }
  String json = "{\"state\":\"done\",\"networks\":[";
  bool first = true;
  for (int i = 0; i < count; i++) {
    const String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    if (!first) json += ',';
    first = false;
    json += "{\"ssid\":\"" + jsonEscape(ssid) + "\",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"secure\":" +
            String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? "true" : "false") + "}";
  }
  json += "]}";
  Serial.printf("[ESP] Wi-Fi scan complete: %d networks\n", count);
  WiFi.scanDelete();
  wifiScanRunning = false;
  server.send(200, "application/json", json);
}

static void sendStatus() {
  if (!authorized()) return;
  beginStream("application/json");
  ChunkedOut out(sendToClient);
  writeStatus(out, server.arg("live") == "1");
}

static void sendHistory() {
  if (!authorized()) return;
  const uint32_t from = server.hasArg("from") ? (uint32_t)server.arg("from").toInt() : 0;
  beginStream("application/json");
  ChunkedOut out(sendToClient);
  writeHistory(out, from);
}

static void sendEvents() {
  if (!authorized()) return;
  beginStream("application/json");
  ChunkedOut out(sendToClient);
  writeEvents(out);
}

static void sendExport() {
  if (!authorized()) return;
  struct tm tmNow;
  char name[48] = "oblatkovac-export.json";
  if (getLocalTime(&tmNow, 0)) strftime(name, sizeof name, "oblatkovac-%Y-%m-%d_%H-%M.json", &tmNow);
  server.sendHeader("Content-Disposition", String("attachment; filename=\"") + name + "\"");
  server.sendHeader("Cache-Control", "no-store");
  beginStream("application/json");
  ChunkedOut out(sendToClient);
  writeExport(out);
}

static void handleMetrics() {
  beginStream("text/plain; version=0.0.4; charset=utf-8");
  ChunkedOut out(sendToClient);
  writeMetrics(out);
}

static void handleSet() {
  if (!authorized()) return;
  const int t = server.arg("target").toInt(), d = server.arg("duration").toInt();
  if (t < minTempC || t > maxTempC || d < WAFFLE_MIN_BAKE_TIME_S || d > WAFFLE_MAX_BAKE_TIME_S) {
    const String error = "Temperature " + String(minTempC) + "-" + String(maxTempC) + " C, time " +
                         String(WAFFLE_MIN_BAKE_TIME_S) + "-" + String(WAFFLE_MAX_BAKE_TIME_S) + " s";
    server.send(400, "text/plain", error);
    return;
  }
  if (targetC != t) {
    addActivity("target_changed", t);
  }
  if (durationS != d) addActivity("time_changed", d);
  targetC = t;
  durationS = d;
  prefs.putInt("target", t);
  prefs.putInt("duration", d);
  settingsDirty = false;
  nanoQueueSettings();
  Serial.printf("[ESP] Settings saved: target=%d C, duration=%d s\n", targetC, durationS);
  nanoSendNow();
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleControl() {
  if (!authorized()) return;
  const String c = server.arg("cmd");
  if (c == "STOP") {
    stopRun("run_stopped");
    Serial.println(F("[ESP] Web STOP accepted"));
    if (nanoUp) nanoSendNow();
    server.send(200, "application/json", "{\"ok\":true}");
  } else if (c == "RUN") {
    if (!startRun()) {
      Serial.println(F("[ESP] Web START rejected: Nano offline or sensor fault"));
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"Nano offline or sensor fault\"}");
      return;
    }
    Serial.println(F("[ESP] Web START accepted"));
    nanoSendNow();
    server.send(200, "application/json", "{\"ok\":true}");
  } else {
    server.send(400, "text/plain", "Unknown command");
  }
}

static void sendSettingsError(const char *code) { server.send(400, "application/json", String("{\"error\":\"") + code + "\"}"); }

// Saves every panel of the Settings page. Everything is validated before anything is stored.
static void handleSaveSettings() {
  if (!authorized()) return;
  if (!server.hasArg("authEnabled") || !server.hasArg("ntpEnabled") || !server.hasArg("staticIpEnabled")) {
    sendSettingsError("invalid_request");
    return;
  }
  String host = server.arg("hostname"), ntp = server.arg("ntpServer");
  host.trim();
  ntp.trim();
  const String zone = server.arg("timezone"), format = server.arg("timeFormat"), password = server.arg("password");
  const String ipText = server.arg("staticIp"), maskText = server.arg("subnet"), gwText = server.arg("gateway"), dnsServerText = server.arg("dns");
  const bool useStatic = server.arg("staticIpEnabled") == "1", nextNtp = server.arg("ntpEnabled") == "1", nextAuth = server.arg("authEnabled") == "1";
  IPAddress ip, mask, gateway, dnsServer;
  if (!validHostname(host)) {
    sendSettingsError("invalid_hostname");
    return;
  }
  if (useStatic && (!ip.fromString(ipText) || !mask.fromString(maskText) || !gateway.fromString(gwText) || !dnsServer.fromString(dnsServerText))) {
    sendSettingsError("invalid_ip_configuration");
    return;
  }
  if (!ntp.length() || ntp.length() > 128 || (format != "12" && format != "24") || !validTimezone(zone)) {
    sendSettingsError("invalid_time_settings");
    return;
  }
  const bool passwordChanged = password.length() && password != uiPassword;
  if (passwordChanged && password.length() < 8) {
    sendSettingsError("password_too_short");
    return;
  }
  if (nextAuth && !updatePasswordSet && !password.length()) {
    sendSettingsError("set_password_first");
    return;
  }
  const int nextCoil = server.hasArg("coilW") ? server.arg("coilW").toInt() : coilW;
  String nextUser = server.hasArg("adminUser") ? server.arg("adminUser") : adminUser;
  nextUser.trim();
  if (!validUsername(nextUser)) {
    sendSettingsError("invalid_username");
    return;
  }
  const int nextAutoOff = server.hasArg("autoOffMin") ? server.arg("autoOffMin").toInt() : autoOffMin;
  const int nextPredict = server.hasArg("predictS") ? server.arg("predictS").toInt() : predictS;
  if (nextCoil < 50 || nextCoil > 5000 || nextAutoOff < 0 || nextAutoOff > 240 || nextPredict < 0 || nextPredict > WAFFLE_MAX_PREDICT_S) {
    sendSettingsError("invalid_heater_settings");
    return;
  }
  // A field missing from the request keeps its current value (scripts posting only some fields).
  const int nextMinTemp = server.hasArg("minTemp") ? server.arg("minTemp").toInt() : minTempC;
  const int nextMaxTemp = server.hasArg("maxTemp") ? server.arg("maxTemp").toInt() : maxTempC;
  const bool nextLidInverted = server.hasArg("lidInverted") ? server.arg("lidInverted") == "1" : lidSensorInverted;
  if (!validTemperatureRange(nextMinTemp, nextMaxTemp)) {
    sendSettingsError("invalid_temperature_range");
    return;
  }
  // Presets must lie inside the new range; when a request leaves them out, they move into it.
  const int nextPreset1 = server.hasArg("preset1") ? server.arg("preset1").toInt() : constrain(preset1C, nextMinTemp, nextMaxTemp);
  const int nextPreset2 = server.hasArg("preset2") ? server.arg("preset2").toInt() : constrain(preset2C, nextMinTemp, nextMaxTemp);
  if (nextPreset1 < nextMinTemp || nextPreset1 > nextMaxTemp || nextPreset2 < nextMinTemp || nextPreset2 > nextMaxTemp) {
    sendSettingsError("invalid_preset");
    return;
  }
  const bool netChanged = host != deviceHostname || useStatic != staticIpEnabled ||
                          (useStatic && (ipText != staticIpText || maskText != subnetText || gwText != gatewayText || dnsServerText != dnsText));
  const bool timeChanged = nextNtp != ntpEnabled || ntp != ntpServerName || zone != timezoneName || format != timeFormat;
  const bool userChanged = nextUser != adminUser;
  const bool authChanged = nextAuth != authEnabled || passwordChanged || userChanged;
  if (nextCoil != coilW) {
    coilW = nextCoil;
    prefs.putInt("coilW", coilW);
  }
  if (nextAutoOff != autoOffMin) {
    autoOffMin = nextAutoOff;
    prefs.putInt("autoOffMin", autoOffMin);
    lastLidActivityMs = millis();
  }
  if (nextPredict != predictS) {
    predictS = nextPredict;
    prefs.putInt("predictS", predictS);  // reaches the Nano with the next STATE
  }
  if (nextMinTemp != minTempC || nextMaxTemp != maxTempC) {
    minTempC = nextMinTemp;
    maxTempC = nextMaxTemp;
    prefs.putInt("minTemp", minTempC);
    prefs.putInt("maxTemp", maxTempC);
    // The set temperature moves into the new range; the Nano gets range and setting with the next SET.
    const int clamped = constrain(targetC, minTempC, maxTempC);
    if (clamped != targetC) {
      targetC = clamped;
      prefs.putInt("target", targetC);
      addActivity("target_changed", targetC);
    }
    Serial.printf("[ESP] Temperature range set to %d-%d C\n", minTempC, maxTempC);
    nanoQueueSettings();
    nanoSendNow();
  }
  if (nextPreset1 != preset1C) {
    preset1C = nextPreset1;
    prefs.putInt("preset1", preset1C);
  }
  if (nextPreset2 != preset2C) {
    preset2C = nextPreset2;
    prefs.putInt("preset2", preset2C);
  }
  if (nextLidInverted != lidSensorInverted) {
    lidSensorInverted = nextLidInverted;
    prefs.putBool("lidInverted", lidSensorInverted);
    // Turn the known state round at once, so the next telemetry does not look like the lid moved.
    lidClosed = !lidClosed;
    lidOpenStartMs = lidClosed ? 0 : millis();
    // A bake in progress was timed from the old reading: drop it uncounted. With the lid now open on a preheated
    // plate the next pass arms a new one.
    cancelBake();
  }
  if (netChanged) {
    deviceHostname = host;
    staticIpEnabled = useStatic;
    staticIpText = ipText;
    subnetText = maskText;
    gatewayText = gwText;
    dnsText = dnsServerText;
    prefs.putString("hostname", deviceHostname);
    prefs.putBool("staticIpEnabled", staticIpEnabled);
    prefs.putString("staticIp", staticIpText);
    prefs.putString("subnet", subnetText);
    prefs.putString("gateway", gatewayText);
    prefs.putString("dns", dnsText);
    addActivity("network_changed");
  }
  if (timeChanged) {
    ntpEnabled = nextNtp;
    ntpServerName = ntp;
    timezoneName = zone;
    timeFormat = format;
    prefs.putBool("ntpEnabled", ntpEnabled);
    prefs.putString("ntpServer", ntpServerName);
    prefs.putString("timezone", timezoneName);
    prefs.putString("timeFormat", timeFormat);
    configureTime();
    addActivity("time_configured");
  }
  if (authChanged) {
    if (userChanged) {
      adminUser = nextUser;
      prefs.putString("uiUser", adminUser);
    }
    if (passwordChanged) {
      uiPassword = password;
      prefs.putString("uiPass", password);
      updatePasswordSet = true;
    }
    authEnabled = nextAuth;
    prefs.putBool("auth", authEnabled);
    addActivity("security_changed");
  }
  // Network and login changes (including the ArduinoOTA password) take effect after a restart.
  const bool restart = netChanged || authChanged;
  server.send(200, "application/json", restart ? "{\"ok\":true,\"restarting\":true}" : "{\"ok\":true,\"restarting\":false}");
  if (restart) scheduleRestart(500);
}

static void handleVersion() {
  String j = "{\"version\":\"" FIRMWARE_VERSION "\",\"buildDate\":\"";
  j += kBuildDate;
  j += "\",\"buildTime\":\"";
  j += kBuildTime;
  j += "\",\"auth\":";
  j += authEnabled ? "true" : "false";
  j += ",\"apMode\":";
  j += apMode ? "true" : "false";
  String ssid;
  if (WiFi.status() == WL_CONNECTED) {
    if (apOpenAccess() || isAuthenticated()) ssid = WiFi.SSID();
  } else if (apMode) {
    ssid = setupApSsid;
  }
  j += ",\"ssid\":\"" + jsonEscape(ssid) + "\"}";
  server.send(200, "application/json", j);
}

static bool otaUploadAllowed = false, otaUploadOk = false;
// Never sends a response: that is the job of handleUpdateDone() after the upload.
static void handleUpdateUpload() {
  HTTPUpload &u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    otaUploadOk = false;
    otaUploadAllowed = isAuthenticated();
    if (!otaUploadAllowed) return;
    if (runEnabled && stopRun("run_stopped")) {
      nanoSendNow();
      nanoControlTick(millis());  // send it now: the upload blocks loop(), and the Nano must not see a run just vanish
    }  // stop the heater first: the Nano would raise its link-lost alarm
    if (Update.isRunning()) Update.abort();
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
    return;
  }
  if (!otaUploadAllowed) return;
  if (u.status == UPLOAD_FILE_WRITE) {
    if (Update.isRunning() && Update.write(u.buf, u.currentSize) != u.currentSize) Update.printError(Serial);
  } else if (u.status == UPLOAD_FILE_END) {
    if (Update.isRunning() && Update.end(true)) {
      otaUploadOk = true;
      Serial.println("OTA web update complete");
    } else {
      Update.printError(Serial);
    }
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
  }
}

static void handleUpdateDone() {
  if (!authorized()) return;
  const bool ok = otaUploadOk;
  otaUploadOk = false;
  if (!ok) {
    server.send(500, "text/plain", Update.errorString());
    return;
  }
  server.send(200, "text/plain", "Update complete; rebooting");
  scheduleRestart(500);
}

static void handleReconfigureWifi() {
  if (!authorized()) return;
  startPortal();
  const String j = "{\"ssid\":\"" + jsonEscape(setupApSsid) + "\",\"ip\":\"" + WiFi.softAPIP().toString() + "\"}";
  server.send(200, "application/json", j);
}

static void handleTimeSync() {
  if (!authorized()) return;
  if (!ntpEnabled) {
    server.send(409, "application/json", "{\"error\":\"ntp_disabled\"}");
    return;
  }
  configureTime();
  addActivity("time_synced");
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleRestart() {
  if (!authorized()) return;
  addActivity("device_restart");
  server.send(200, "application/json", "{\"ok\":true,\"restarting\":true}");
  scheduleRestart(500);
}

static void handleForgetWifi() {
  if (!authorized()) return;
  prefs.remove("ssid");
  prefs.remove("wifiPass");
  server.send(200, "application/json", "{\"ok\":true,\"restarting\":true}");
  scheduleRestart(500);
}

// Test bake done: zeroes the statistics and counters, the graph stays.
static void handleResetStats() {
  if (!authorized()) return;
  statsReset();
  persistCountersNow();
  persistRequest();
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleFactoryReset() {
  if (!authorized()) return;
  prefs.clear();
  prefs.putUInt("lifeBakes", lifetimeBakes);  // the lifetime wafer count outlives a factory reset
  persistErase();
  server.send(200, "application/json", "{\"ok\":true,\"restarting\":true}");
  scheduleRestart(500, false);  // the data was just erased: nothing to save
}

void webBegin() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/settings", HTTP_GET, handleRoot);
  server.on("/wifi", HTTP_GET, handleWifi);
  server.on("/savewifi", HTTP_POST, handleSaveWifi);
  server.on("/favicon.ico", HTTP_ANY, sendFavicon);
  server.on("/favicon.svg", HTTP_GET, sendFavicon);
  server.on("/api/wifi-scan", HTTP_GET, handleWifiScan);
  server.on("/api/version", HTTP_GET, handleVersion);
  server.on("/api/status", HTTP_GET, sendStatus);
  server.on("/api/history", HTTP_GET, sendHistory);
  server.on("/api/events", HTTP_GET, sendEvents);
  server.on("/api/export", HTTP_GET, sendExport);
  server.on("/api/language", HTTP_ANY, handleLanguage);
  server.on("/api/translations", HTTP_GET, handleTranslations);
  server.on("/api/settings", HTTP_POST, handleSet);
  server.on("/api/save-settings", HTTP_POST, handleSaveSettings);
  server.on("/api/time-sync", HTTP_POST, handleTimeSync);
  server.on("/api/control", HTTP_GET, [] { server.send(405, "application/json", "{\"error\":\"method_not_allowed\",\"expected\":\"POST\"}"); });
  server.on("/api/control", HTTP_POST, handleControl);
  server.on("/login", HTTP_GET, handleLoginPage);
  server.on("/login", HTTP_POST, handleLoginSubmit);
  server.on("/logout", HTTP_GET, handleLogout);
  server.on("/api/reconfigure-wifi", HTTP_POST, handleReconfigureWifi);
  server.on("/api/restart", HTTP_POST, handleRestart);
  server.on("/api/wifi/forget", HTTP_POST, handleForgetWifi);
  server.on("/api/factory-reset", HTTP_POST, handleFactoryReset);
  server.on("/api/reset-stats", HTTP_POST, handleResetStats);
  server.on("/metrics", HTTP_GET, handleMetrics);
  server.on("/update", HTTP_GET, [] { redirectTo("/settings"); });
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.onNotFound([] {
    if (server.uri().startsWith("/api/")) {
      server.send(404, "application/json", "{\"error\":\"not_found\"}");
      return;
    }
    handleWifi();
  });
  static const char *kRequestHeaders[] = {"Cookie", "If-None-Match", "Authorization"};
  server.collectHeaders(kRequestHeaders, 3);
  server.begin();
}
