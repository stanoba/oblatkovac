#pragma once

#include <Arduino.h>

// Wi-Fi station and setup network, captive-portal DNS, time zone and NTP, ArduinoOTA and the blue Wi-Fi LED.
extern bool apMode;                     // the setup network is active
extern String setupApSsid;
extern volatile uint32_t lastSyncEpoch; // last successful NTP synchronisation (0 = none since boot)

void netBegin();       // LED pin and the SNTP callback
void startNetwork();   // joins the saved network, or opens the setup network when there is none
void startPortal();    // opens the setup network
void configureTime();  // applies the time zone and, when connected and enabled, starts NTP
void netStationTick(uint32_t now);  // reconnects, falls back to the setup network after 15 s
void netDnsTick();
void netOtaTick();
void netLedTick(uint32_t now);
