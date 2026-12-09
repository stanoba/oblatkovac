#include "net.h"

#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <time.h>
#include "bake.h"
#include "nano_link.h"
#include "persist.h"
#include "settings.h"

bool apMode = false;
String setupApSsid;
volatile uint32_t lastSyncEpoch = 0;

static DNSServer dns;
static bool mdnsStarted = false, arduinoOtaStarted = false, stationConnecting = false, stationWasConnected = false;
static uint32_t stationStartedMs = 0, apRetryMs = 0;

static void onTimeSync(struct timeval *tv) { lastSyncEpoch = (uint32_t)tv->tv_sec; }

void netBegin() { sntp_set_time_sync_notification_cb(onTimeSync); }

void configureTime() {
  const char *rule = timezoneRule(timezoneName);
  setenv("TZ", rule, 1);
  tzset();
  if (ntpEnabled && WiFi.status() == WL_CONNECTED) configTzTime(rule, ntpServerName.c_str());
}

// The setup network is open, so it skips the login only while there is nothing to protect: login off, or no saved
// Wi-Fi yet (first setup). With login on and a saved network (e.g. the router was down for a while) it needs the login.
bool apOpenAccess() { return apMode && (!authEnabled || !prefString("ssid", "").length()); }

void startPortal() {
  apRetryMs = millis();
  stationConnecting = false;
  stationWasConnected = false;
  apMode = true;
  WiFi.mode(WIFI_AP_STA);
  String suffix = macSuffix();
  suffix.toUpperCase();
  setupApSsid = "Oblatkovac-Setup-" + suffix;
  WiFi.softAP(setupApSsid.c_str());
  dns.start(53, "*", WiFi.softAPIP());
  Serial.printf("[ESP] Setup AP '%s', address %s\n", setupApSsid.c_str(), WiFi.softAPIP().toString().c_str());
}

void startNetwork() {
  // No Wi-Fi modem sleep: the appliance runs from the mains, and without sleep the web UI answers at once
  // instead of after the next beacon interval. Applied when the station interface starts.
  WiFi.setSleep(false);
  const String s = prefString("ssid", "");
  const String p = prefString("wifiPass", "");
  WiFi.setHostname(deviceHostname.c_str());
  if (!s.length()) {
    Serial.println(F("[ESP] No saved Wi-Fi; starting setup AP"));
    startPortal();
    return;
  }
  Serial.printf("[ESP] Connecting to Wi-Fi '%s'\n", s.c_str());
  apMode = false;
  stationConnecting = true;
  stationStartedMs = millis();
  WiFi.mode(WIFI_STA);
  if (staticIpEnabled) {
    IPAddress ip, mask, gateway, dnsServer;
    if (ip.fromString(staticIpText) && mask.fromString(subnetText) && gateway.fromString(gatewayText) && dnsServer.fromString(dnsText))
      WiFi.config(ip, gateway, mask, dnsServer);
  }
  WiFi.begin(s.c_str(), p.c_str());
}

void netStationTick(uint32_t now) {
  if (stationConnecting) {
    if (WiFi.status() == WL_CONNECTED) {
      stationConnecting = false;
      stationWasConnected = true;
      if (apMode) {  // back on the home network: close the setup network
        apMode = false;
        dns.stop();
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        Serial.println(F("[ESP] Home Wi-Fi is back; setup AP closed"));
      }
      // The name http://<hostname>.local plus the "http" service, so network browsers list the appliance too.
      if (!mdnsStarted && MDNS.begin(deviceHostname.c_str())) {
        MDNS.addService("http", "tcp", 80);
        mdnsStarted = true;
      }
      configureTime();
      Serial.printf("[ESP] Wi-Fi connected, IP %s, RSSI %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else if (now - stationStartedMs >= 15000) {
      if (apMode) {  // a retry from the setup network failed: stay there and try again later
        stationConnecting = false;
        apRetryMs = now;
      } else {
        Serial.println(F("[ESP] Wi-Fi connection timed out; starting setup AP"));
        startPortal();
      }
    }
  } else if (apMode && now - apRetryMs >= 60000 && WiFi.softAPgetStationNum() == 0) {
    // The router may simply have been slow to come back (a power cut): with a saved network and nobody using the
    // setup network, try it again every minute.
    const String s = prefString("ssid", "");
    if (s.length()) {
      Serial.printf("[ESP] Setup AP idle; retrying Wi-Fi '%s'\n", s.c_str());
      stationConnecting = true;
      stationStartedMs = now;
      WiFi.begin(s.c_str(), prefString("wifiPass", "").c_str());
    } else {
      apRetryMs = now;
    }
  } else if (!apMode && WiFi.status() != WL_CONNECTED) {
    if (stationWasConnected) Serial.println(F("[ESP] Wi-Fi lost; retrying for 15 seconds"));
    stationWasConnected = false;
    stationConnecting = true;
    stationStartedMs = now;
    WiFi.reconnect();
  }
}

void netDnsTick() {
  if (apMode) dns.processNextRequest();
}

// ArduinoOTA starts once the station has an address; it uses the login password when login is on.
void netOtaTick() {
  if (!apMode && !arduinoOtaStarted && WiFi.status() == WL_CONNECTED) {
    if (authEnabled) ArduinoOTA.setPassword(uiPassword.c_str());
    ArduinoOTA.setHostname(deviceHostname.c_str());
    ArduinoOTA.onStart([] {
      if (runEnabled && stopRun("run_stopped")) {
      nanoSendNow();
      nanoControlTick(millis());  // send it now: the transfer blocks loop(), and the Nano must not see a run just vanish
    }  // stop the heater first: the Nano would raise its link-lost alarm
      persistSaveNow();
    });
    ArduinoOTA.begin();
    arduinoOtaStarted = true;
    Serial.println(F("[ESP] ArduinoOTA ready"));
  }
  if (arduinoOtaStarted) ArduinoOTA.handle();
}
