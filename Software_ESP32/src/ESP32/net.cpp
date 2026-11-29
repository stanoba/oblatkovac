#include "net.h"

#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <time.h>
#include "settings.h"

bool apMode = false;
String setupApSsid;
volatile uint32_t lastSyncEpoch = 0;

static DNSServer dns;
static bool arduinoOtaStarted = false, stationConnecting = false, stationWasConnected = false, wifiLedState = false;
static uint32_t stationStartedMs = 0, lastWifiLedMs = 0;

static void onTimeSync(struct timeval *tv) { lastSyncEpoch = (uint32_t)tv->tv_sec; }

// Super Mini blue LED on GPIO8, active-low by default; see WAFFLE_WIFI_LED_ACTIVE_HIGH.
static void setWifiLed(bool on) { digitalWrite(8, (on == (WAFFLE_WIFI_LED_ACTIVE_HIGH != 0)) ? HIGH : LOW); }

void netBegin() {
  pinMode(8, OUTPUT);
  setWifiLed(false);
  lastWifiLedMs = millis();
  sntp_set_time_sync_notification_cb(onTimeSync);
}

void configureTime() {
  const char *rule = timezoneRule(timezoneName);
  setenv("TZ", rule, 1);
  tzset();
  if (ntpEnabled && WiFi.status() == WL_CONNECTED) configTzTime(rule, ntpServerName.c_str());
}

void startPortal() {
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
      configureTime();
      Serial.printf("[ESP] Wi-Fi connected, IP %s, RSSI %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else if (now - stationStartedMs >= 15000) {
      Serial.println(F("[ESP] Wi-Fi connection timed out; starting setup AP"));
      startPortal();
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
    ArduinoOTA.begin();
    arduinoOtaStarted = true;
    Serial.println(F("[ESP] ArduinoOTA ready"));
  }
  if (arduinoOtaStarted) ArduinoOTA.handle();
}

// Steady on while connected; blinks every 250 ms while connecting and every 500 ms on the setup network.
void netLedTick(uint32_t now) {
  if (!apMode && WiFi.status() == WL_CONNECTED) {
    if (!wifiLedState) {
      wifiLedState = true;
      setWifiLed(true);
    }
  } else {
    const uint32_t blinkMs = apMode ? 500 : 250;
    if (now - lastWifiLedMs >= blinkMs) {
      lastWifiLedMs = now;
      wifiLedState = !wifiLedState;
      setWifiLed(wifiLedState);
    }
  }
}
