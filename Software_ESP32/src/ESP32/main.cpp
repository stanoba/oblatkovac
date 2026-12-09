// Oblatkovac controller on the ESP32-C3: web interface, statistics and the bake logic. The Nano does the
// thermostat, display and buttons and talks to this firmware over UART (see nano_link.cpp).
//
//   bake        run state, countdown, safety limits      net        Wi-Fi, setup network, NTP, ArduinoOTA
//   nano_link   UART protocol with the Nano              web_api    HTTP routes and handlers
//   stats       history, activity log, statistics        web_json   status, history, events, metrics bodies
//   settings    values stored in NVS                     auth       login sessions
//   diag        CPU load and loop timing                 json_out   chunked response writer
//   status_led  board LED: blue Wi-Fi LED or, on the SuperMini Plus, an RGB LED for the machine state
#include <Arduino.h>
#include "bake.h"
#include "build_info.h"
#include "diag.h"
#include "firmware_version.h"
#include <esp_system.h>
#include "nano_link.h"
#include "net.h"
#include "persist.h"
#include "settings.h"
#include "stats.h"
#include "status_led.h"
#include "web_api.h"

void setup() {
  statsBegin(millis());
  Serial.begin(115200);
  statusLedBegin();
  netBegin();
  Serial.println(F("[ESP] Oblatkovac controller boot; USB log at 115200 baud"));
  Serial.printf("[ESP] Firmware v%s %s %s\n", FIRMWARE_VERSION, kBuildDate, kBuildTime);
  diagBegin();
  nanoLinkBegin();
  loadSettings();
  lifetimeLoad();
  persistBegin();
  addActivity("device_boot", (int32_t)esp_reset_reason());  // value: esp_reset_reason_t, e.g. 1 power-on, 3 software
  configureTime();
  startNetwork();
  startSettingsImportWait();
  webBegin();
  statsStartSampling(millis());
  nanoLinkStartControl(millis());
  Serial.println(F("[ESP] Web server ready; waiting for Nano UART and Wi-Fi"));
}

void loop() {
  const uint32_t loopStart = millis();
  diagCpuTick(loopStart);
  netStationTick(loopStart);
  // The Nano link is read between the slower jobs, so its UART buffer never waits long.
  netDnsTick();
  pollNano();
  server.handleClient();
  pollNano();
  netOtaTick();
  restartTick(millis());
  pollNano();
  const uint32_t now = millis();
  nanoStatusTick(now);
  statusLedTick(now);
  settingsTick(now);
  updateBake();
  updateGuards();
  statsSampleTick(now);
  persistTick(now);
  nanoControlTick(now);
  diagLoopDone(loopStart);
}
