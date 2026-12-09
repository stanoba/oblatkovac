#include "web_json.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_system.h>
#include <time.h>
#include "bake.h"
#include <math.h>
#include "diag.h"
#include "firmware_version.h"
#include "json_out.h"
#include "nano_link.h"
#include "net.h"
#include "settings.h"
#include "stats.h"

static const char *resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "Power-on";
    case ESP_RST_EXT: return "External";
    case ESP_RST_SW: return "Software";
    case ESP_RST_PANIC: return "Panic";
    case ESP_RST_INT_WDT: return "Interrupt watchdog";
    case ESP_RST_TASK_WDT: return "Task watchdog";
    case ESP_RST_WDT: return "Watchdog";
    case ESP_RST_DEEPSLEEP: return "Deep sleep";
    case ESP_RST_BROWNOUT: return "Brownout";
    case ESP_RST_SDIO: return "SDIO";
    default: return "Unknown";
  }
}

void writeStatus(ChunkedOut &o, bool live) {
  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  const String ip = (apMode ? WiFi.softAPIP() : WiFi.localIP()).toString();
  struct tm tmNow;
  const bool timeSynced = getLocalTime(&tmNow, 0);
  const time_t epoch = timeSynced ? mktime(&tmNow) : 0;

  o.raw("{\"temp\":").f1OrNull(tempC);
  o.raw(",\"target\":").i32(targetC).raw(",\"duration\":").i32(durationS);
  // minTemp/maxTemp: the range from Settings; minTempFloor/maxTempLimit: the compiled bounds of that range.
  o.raw(",\"minTemp\":").i32(minTempC).raw(",\"maxTemp\":").i32(maxTempC);
  o.raw(",\"minTempFloor\":").i32(WAFFLE_MIN_TEMPERATURE_FLOOR_C).raw(",\"maxTempLimit\":").i32(WAFFLE_MAX_TEMPERATURE_C);
  o.raw(",\"preset1\":").i32(preset1C).raw(",\"preset2\":").i32(preset2C);
  o.raw(",\"minTime\":").i32(WAFFLE_MIN_BAKE_TIME_S).raw(",\"maxTime\":").i32(WAFFLE_MAX_BAKE_TIME_S);
  if (!live) {
    o.raw(",\"auth\":").boolean(authEnabled).raw(",\"ntpEnabled\":").boolean(ntpEnabled);
    o.raw(",\"ntpServer\":").str(ntpServerName);
  }
  o.raw(",\"timezone\":").str(timezoneName).raw(",\"timeFormat\":\"").raw(timeFormat.c_str()).ch('"');
  o.raw(",\"timeSynced\":").boolean(timeSynced).raw(",\"epoch\":").u32((uint32_t)epoch);
  if (!live) {
    // With a static address the saved values are reported; otherwise the ones the network handed out.
    const String subnet = staticIpEnabled ? subnetText : WiFi.subnetMask().toString();
    const String gateway = staticIpEnabled ? gatewayText : WiFi.gatewayIP().toString();
    const String dnsServer = staticIpEnabled ? dnsText : WiFi.dnsIP(0).toString();
    o.raw(",\"staticIpEnabled\":").boolean(staticIpEnabled);
    o.raw(",\"staticIp\":").str(staticIpText.length() ? staticIpText : ip);
    o.raw(",\"subnet\":").str(staticIpEnabled ? subnetText : subnet);
    o.raw(",\"gateway\":").str(staticIpEnabled ? gatewayText : gateway);
    o.raw(",\"dns\":").str(staticIpEnabled ? dnsText : dnsServer);
    o.raw(",\"currentSubnet\":\"").raw(subnet.c_str());
    o.raw("\",\"currentGateway\":\"").raw(gateway.c_str());
    o.raw("\",\"currentDns\":\"").raw(dnsServer.c_str()).ch('"');
  }
  o.raw(",\"encoderMode\":").raw(encoderEditState == 2 ? "\"time\"" : (encoderEditState == 1 ? "\"temperature\"" : "\"none\""));
  if (!live) o.raw(",\"nanoAckSeq\":").u32(lastAckSeq).raw(",\"nanoAckOk\":").boolean(lastAckOk);
  o.raw(",\"heater\":").boolean(heaterOn).raw(",\"lidClosed\":").boolean(lidClosed).raw(",\"nanoOnline\":").boolean(nanoUp);
  o.raw(",\"fault\":").boolean(sensorFault).raw(",\"run\":").boolean(runEnabled).raw(",\"count\":").u32(completed).raw(",\"lifetimeBakes\":").u32(lifetimeBakes);
  o.raw(",\"remaining\":").u32(remainingS()).raw(",\"overtime\":").u32(overtimeS);
  o.raw(",\"bakeAvg\":").f1OrNull(avgBake()).raw(",\"openAvg\":").f1OrNull(avgOpen()).raw(",\"rate\":").f1OrNull(ratePerHour());
  o.raw(",\"uptime\":").u32(uptimeS()).raw(",\"realUptime\":").u32(bootUptimeS()).raw(",\"wifiConnected\":").boolean(wifiUp);
  o.raw(",\"wifiSsid\":").str(wifiUp ? WiFi.SSID() : String(""));
  o.raw(",\"wifiRssi\":").i32(wifiUp ? WiFi.RSSI() : 0);
  o.raw(",\"ip\":\"").raw(ip.c_str()).raw("\",\"hostname\":").str(deviceHostname);
  const float chipT = temperatureRead();
  o.raw(",\"bakeState\":").u32(bakeState).raw(",\"preheated\":").boolean(initialPreheatDone);
  o.raw(",\"lidOpenS\":").u32(!lidClosed && lidOpenStartMs ? (millis() - lidOpenStartMs) / 1000 : 0);
  o.raw(",\"safetyTrip\":").boolean(safetyTrip);
  if (!live) o.raw(",\"coilW\":").i32(coilW).raw(",\"adminUser\":").str(adminUser);
  o.raw(",\"lastSync\":").u32(lastSyncEpoch).raw(",\"safeTemp\":").i32(safeTempC());
  if (!live) o.raw(",\"autoOffMin\":").i32(autoOffMin).raw(",\"lidInverted\":").boolean(lidSensorInverted);
  if (!live) o.raw(",\"predictS\":").i32(predictS);
  o.raw(",\"heaterOnS\":").u32((uint32_t)(heaterOnMs / 1000)).raw(",\"energyWh\":").f1(energyWh());
  o.raw(",\"cycleAvg\":");
  if (cycleN) o.f1((float)cycleSum / cycleN); else o.raw("null");
  o.raw(",\"cycleMin\":");
  if (cycleN) o.u32(cycleMin); else o.raw("null");
  o.raw(",\"cycleMax\":");
  if (cycleN) o.u32(cycleMax); else o.raw("null");
  o.raw(",\"readyS\":").u32((uint32_t)(readyMs / 1000));
  o.raw(",\"stability\":");
  if (readyMs) o.f1((float)((double)stableMs * 100.0 / readyMs)); else o.raw("null");
  uint16_t counts[6];
  per10(counts);
  o.raw(",\"per10\":[");
  for (uint8_t i = 0; i < 6; i++) {
    if (i) o.ch(',');
    o.u32(counts[i]);
  }
  o.ch(']');
  o.raw(",\"freeHeap\":").u32(ESP.getFreeHeap());
  if (!live) o.raw(",\"minFreeHeap\":").u32(ESP.getMinFreeHeap());
  o.raw(",\"maxAllocHeap\":").u32(ESP.getMaxAllocHeap()).raw(",\"cpuMhz\":").u32(ESP.getCpuFreqMHz());
  o.raw(",\"cpuLoad\":").f1(cpuLoad);
  if (!live) o.raw(",\"flashSize\":").u32(ESP.getFlashChipSize()).raw(",\"sketchFree\":").u32(ESP.getFreeSketchSpace());
  o.raw(",\"chip\":\"").raw(ESP.getChipModel()).ch('"');
  if (!live) o.raw(",\"chipRevision\":").u32(ESP.getChipRevision());
  o.raw(",\"chipTemp\":").f1OrNull(chipT).raw(",\"resetReason\":\"").raw(resetReasonName()).ch('"');
  o.raw(",\"evRev\":").u32(eventRevision).raw(",\"maxLoopMs\":").u32(maxLoopMs).raw(",\"slowLoops\":").u32(slowLoops);
  o.ch('}');
}

void writeHistory(ChunkedOut &o, uint32_t from) {
  o.raw("{\"samples\":[");
  bool first = true;
  for (uint16_t i = 0; i < history.size(); i++) {
    const Sample &s = history[i];
    if (from && s.sec <= from) continue;
    if (!first) o.ch(',');
    first = false;
    o.ch('[').u32(s.sec).ch(',');
    if (s.temp10 == -32768) o.raw("null"); else o.f1(s.temp10 / 10.0f);
    o.ch(',').f1(s.set10 / 10.0f).ch(',').u32(s.heater).ch(',').u32(s.lid).ch(']');
  }
  o.raw("]}");
}

void writeEvents(ChunkedOut &o) {
  o.raw("{\"activities\":[");
  for (uint16_t i = 0; i < activities.size(); i++) {
    const Activity &a = activities[i];
    if (i) o.ch(',');
    o.raw("{\"sec\":").u32(a.sec).raw(",\"epoch\":").u32(a.epoch).raw(",\"type\":\"").raw(a.type);
    o.raw("\",\"value\":").i32(a.value).ch('}');
  }
  o.raw("],\"heater\":[");
  for (uint16_t i = 0; i < heaterEvents.size(); i++) {
    const HeaterEvent &e = heaterEvents[i];
    if (i) o.ch(',');
    o.ch('[').u32(e.sec).ch(',').u32(e.state).ch(',').u32(e.baseline).ch(']');
  }
  o.raw("]}");
}

// ---- /api/export: statistics, settings, events and the 10 s temperature history in one JSON document ----

struct DevAcc {
  uint32_t n = 0;
  double sum = 0, sq = 0;
  int maxOver10 = 0, maxUnder10 = 0;  // largest positive / negative error in tenths, never below 0
  void add(int err10) {
    n++;
    sum += err10;
    sq += (double)err10 * err10;
    if (err10 > maxOver10) maxOver10 = err10;
    if (-err10 > maxUnder10) maxUnder10 = -err10;
  }
};

// Pretty-printed: one key per line, two spaces per level; the small tables (log entries, sample rows) one per line.
static void writeDev(ChunkedOut &o, const char *name, const DevAcc &a) {
  o.raw("    \"").raw(name).raw("\": {\"count\": ").u32(a.n);
  if (!a.n) {
    o.raw(", \"meanErrorC\": null, \"sdErrorC\": null, \"maxOverC\": null, \"maxUnderC\": null}");
    return;
  }
  const double mean = a.sum / a.n;
  const double var = a.sq / a.n - mean * mean;
  o.raw(", \"meanErrorC\": ").f1((float)(mean / 10.0));
  o.raw(", \"sdErrorC\": ").f1(var > 0 ? (float)(sqrt(var) / 10.0) : 0.0f);
  o.raw(", \"maxOverC\": ").f1(a.maxOver10 / 10.0f).raw(", \"maxUnderC\": ").f1(a.maxUnder10 / 10.0f).ch('}');
}

void writeExport(ChunkedOut &o) {
  struct tm tmNow;
  const bool synced = getLocalTime(&tmNow, 0);
  const uint32_t clockNow = uptimeS();
  const uint32_t epochNow = synced ? (uint32_t)mktime(&tmNow) : 0;
  const uint32_t epoch0 = synced ? epochNow - clockNow : 0;  // epoch = epoch0 + sec

  o.raw("{\n  \"meta\": {\n    \"format\": \"oblatkovac-export\",\n    \"version\": 2,\n    \"firmware\": ").str(FIRMWARE_VERSION);
  o.raw(",\n    \"exportedAtEpoch\": ");
  if (synced) o.u32(epochNow); else o.raw("null");
  o.raw(",\n    \"exportedAtIso\": ");
  if (synced) {
    char t[40], z[8];
    strftime(t, sizeof t, "%Y-%m-%dT%H:%M:%S", &tmNow);
    strftime(z, sizeof z, "%z", &tmNow);  // +0100 -> +01:00
    String iso = String(t);
    if (strlen(z) == 5) iso += String(z).substring(0, 3) + ":" + String(z).substring(3);
    o.str(iso);
  } else {
    o.raw("null");
  }
  o.raw(",\n    \"timezone\": ").str(timezoneName).raw(",\n    \"device\": ").str(deviceHostname);
  o.raw(",\n    \"clockNowS\": ").u32(clockNow).raw(",\n    \"realUptimeS\": ").u32(bootUptimeS());
  o.raw(",\n    \"epochAtClock0\": ");
  if (synced) o.u32(epoch0); else o.raw("null");
  o.raw(",\n    \"sampleIntervalS\": 10,\n    \"limits\": {\"samples\": ").u32(history.capacity()).raw(", \"activities\": ").u32(activities.capacity());
  o.raw(", \"heaterEvents\": ").u32(heaterEvents.capacity()).raw("},\n    \"notes\": [\n");
  static const char *const kNotes[] = {
      "Times: 'sec' is seconds on the device's statistics clock, which continues across restarts. Unix time = epochAtClock0 + sec when epochAtClock0 is not null.",
      "samples.rows has one row per 10 s while the device ran, newest last, at most 3 hours (1080 rows). Columns are described in meta.columns.",
      "A row with temp = null is a gap (sensor fault, or the device was off between two snapshots); heater, lid, run and ready are 0 there.",
      "temp is the median of the 1 s readings of the 10 s window; min, max and sd (population standard deviation) describe the spread of those n readings.",
      "err = temp - set in degrees C. meanErrorC in 'deviation' is the average of err over the rows of that group (see ready); positive means hotter than the setpoint.",
      "heater codes (the indicator colour): 0 idle (not running), 1 heating (preheat, or the relay is on), 2 holding (preheated and the relay is off). During a run the relay switching moves heater between 1 and 2, so do not use heater to tell preheat from baking: use ready.",
      "ready = 1 while a run is on and its preheat is over (setpoint reached), for the whole baking period whatever the relay does; ready = 0 in the preheat. deviation.preheat covers run = 1 and ready = 0, deviation.running and deviation.ready run = 1 and ready = 1.",
      "lid = 1 means the lid was open at the sample or opened at some point within its 10 s.",
      "events.activities are log entries (type, value) in time order; events.heater are heater state changes (baseline = true is the first state reported after the device started, not a real switch). meta.limits are the buffer sizes: when a list is that long, its oldest entries were dropped.",
      "Statistics count since the last statistics reset; history and events survive restarts. null means not available. How to analyse this file: docs/ANALYZE_EXPORT.md in the Oblatkovac repository."};
  for (uint8_t i = 0; i < sizeof(kNotes) / sizeof(kNotes[0]); i++) {
    if (i) o.raw(",\n");
    o.raw("      ").str(kNotes[i]);
  }
  o.raw("\n    ],\n    \"units\": {\"temp\": \"\xC2\xB0" "C\", \"time\": \"s\", \"energy\": \"Wh\"},\n    \"columns\": {\n");
  static const char *const kCols[][2] = {
      {"sec", "device clock seconds at the end of the 10 s window"},
      {"epoch", "Unix time of the sample, or null when the clock was not synced"},
      {"temp", "median temperature of the window, degrees C, null = no reading"},
      {"min", "lowest 1 s reading in the window, degrees C"},
      {"max", "highest 1 s reading in the window, degrees C"},
      {"sd", "standard deviation of the 1 s readings in the window, degrees C"},
      {"n", "number of 1 s readings in the window (normally 10)"},
      {"set", "setpoint at the sample, degrees C"},
      {"err", "temp - set, degrees C, null when temp is null"},
      {"heater", "indicator: 0 idle, 1 heating (preheat or relay on), 2 holding (preheated, relay off)"},
      {"lid", "0 closed, 1 open (or opened during the window)"},
      {"run", "0 stopped, 1 running"},
      {"ready", "0 not preheated yet or stopped, 1 preheated (setpoint reached in this run); the baking period"}};
  for (uint8_t i = 0; i < 13; i++) {
    if (i) o.raw(",\n");
    o.raw("      ").str(kCols[i][0]).raw(": ").str(kCols[i][1]);
  }
  o.raw("\n    }\n  },\n  \"settings\": {\n    \"target\": ").i32(targetC).raw(",\n    \"duration\": ").i32(durationS);
  o.raw(",\n    \"minTemp\": ").i32(minTempC).raw(",\n    \"maxTemp\": ").i32(maxTempC);
  o.raw(",\n    \"preset1\": ").i32(preset1C).raw(",\n    \"preset2\": ").i32(preset2C).raw(",\n    \"coilW\": ").i32(coilW);
  o.raw(",\n    \"autoOffMin\": ").i32(autoOffMin).raw(",\n    \"lidInverted\": ").boolean(lidSensorInverted);
  o.raw(",\n    \"safeTemp\": ").i32(safeTempC()).raw(",\n    \"predictS\": ").i32(predictS);

  o.raw("\n  },\n  \"stats\": {\n    \"completed\": ").u32(completed).raw(",\n    \"lifetimeBakes\": ").u32(lifetimeBakes).raw(",\n    \"openingEvents\": ").u32(openingEvents);
  o.raw(",\n    \"bakeAvgS\": ").f1OrNull(avgBake()).raw(",\n    \"lidOpenAvgS\": ").f1OrNull(avgOpen());
  o.raw(",\n    \"ratePerHour\": ").f1OrNull(ratePerHour());
  o.raw(",\n    \"cycleAvgS\": ");
  if (cycleN) o.f1((float)cycleSum / cycleN); else o.raw("null");
  o.raw(",\n    \"cycleMinS\": ");
  if (cycleN) o.u32(cycleMin); else o.raw("null");
  o.raw(",\n    \"cycleMaxS\": ");
  if (cycleN) o.u32(cycleMax); else o.raw("null");
  o.raw(",\n    \"heaterOnS\": ").u32((uint32_t)(heaterOnMs / 1000)).raw(",\n    \"readyS\": ").u32((uint32_t)(readyMs / 1000));
  o.raw(",\n    \"energyWh\": ").f1(energyWh()).raw(",\n    \"stabilityPct\": ");
  if (readyMs) o.f1((float)((double)stableMs * 100.0 / readyMs)); else o.raw("null");
  uint16_t counts[6];
  per10(counts);
  o.raw(",\n    \"per10\": [");
  for (uint8_t i = 0; i < 6; i++) {
    if (i) o.raw(", ");
    o.u32(counts[i]);
  }

  DevAcc all, ready, preheat;
  for (uint16_t i = 0; i < history.size(); i++) {
    const Sample &s = history[i];
    if (!s.run || s.temp10 == -32768) continue;
    (s.ready ? ready : preheat).add(s.temp10 - s.set10);
  }
  all = ready;  // running = the baking period, the preheat is reported on its own
  o.raw("]\n  },\n  \"deviation\": {\n    \"basis\": \"samples with run=1 and a temperature; error = median temp - setpoint; running and ready = ready 1 (preheat excluded), preheat = ready 0\",\n");
  writeDev(o, "running", all);
  o.raw(",\n");
  writeDev(o, "ready", ready);
  o.raw(",\n");
  writeDev(o, "preheat", preheat);

  o.raw("\n  },\n  \"events\": {\n    \"activities\": [");
  for (uint16_t i = 0; i < activities.size(); i++) {
    const Activity &a = activities[i];
    o.raw(i ? ",\n      " : "\n      ");
    o.raw("{\"sec\": ").u32(a.sec).raw(", \"epoch\": ");
    if (a.epoch) o.u32(a.epoch); else o.raw("null");
    o.raw(", \"type\": ").str(a.type).raw(", \"value\": ").i32(a.value).ch('}');
  }
  o.raw(activities.size() ? "\n    ],\n    \"heater\": [" : "],\n    \"heater\": [");
  for (uint16_t i = 0; i < heaterEvents.size(); i++) {
    const HeaterEvent &e = heaterEvents[i];
    o.raw(i ? ",\n      " : "\n      ");
    o.raw("{\"sec\": ").u32(e.sec).raw(", \"state\": ").u32(e.state).raw(", \"baseline\": ").boolean(e.baseline).ch('}');
  }
  o.raw(heaterEvents.size() ? "\n    ]\n  },\n" : "]\n  },\n");
  o.raw("  \"samples\": {\n    \"columns\": [\"sec\", \"epoch\", \"temp\", \"min\", \"max\", \"sd\", \"n\", \"set\", \"err\", \"heater\", \"lid\", \"run\", \"ready\"],\n    \"rows\": [");
  for (uint16_t i = 0; i < history.size(); i++) {
    const Sample &s = history[i];
    const bool gap = s.temp10 == -32768;
    o.raw(i ? ",\n      [" : "\n      [");
    o.u32(s.sec).raw(", ");
    if (synced) o.u32(epoch0 + s.sec); else o.raw("null");
    o.raw(", ");
    if (gap) o.raw("null, null, null, null"); else o.f1(s.temp10 / 10.0f).raw(", ").f1(s.tmin10 / 10.0f).raw(", ").f1(s.tmax10 / 10.0f).raw(", ").f1(s.tsd10 / 10.0f);
    o.raw(", ").u32(s.tn).raw(", ").f1(s.set10 / 10.0f).raw(", ");
    if (gap) o.raw("null"); else o.f1((s.temp10 - s.set10) / 10.0f);
    o.raw(", ").u32(s.heater).raw(", ").u32(s.lid).raw(", ").u32(s.run).raw(", ").u32(s.ready).ch(']');
  }
  o.raw(history.size() ? "\n    ]\n  }\n}\n" : "]\n  }\n}\n");
}

// One metric: "# HELP", "# TYPE" and the sample line up to the value, which the caller writes.
static ChunkedOut &metric(ChunkedOut &o, const char *name, const char *type, const char *help) {
  return o.raw("# HELP ").raw(name).ch(' ').raw(help).raw("\n# TYPE ").raw(name).ch(' ').raw(type).ch('\n').raw(name).ch(' ');
}

void writeMetrics(ChunkedOut &o) {
  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  metric(o, "esp32_uptime_seconds", "counter", "Uptime since boot").u32(bootUptimeS()).ch('\n');
  metric(o, "esp32_heap_free_bytes", "gauge", "Free heap bytes").u32(ESP.getFreeHeap()).ch('\n');
  metric(o, "esp32_heap_total_bytes", "gauge", "Total heap bytes").u32(ESP.getHeapSize()).ch('\n');
  metric(o, "esp32_heap_min_free_bytes", "gauge", "Minimum free heap since boot").u32(ESP.getMinFreeHeap()).ch('\n');
  metric(o, "esp32_heap_max_alloc_bytes", "gauge", "Largest heap block").u32(ESP.getMaxAllocHeap()).ch('\n');
  metric(o, "esp32_cpu_frequency_mhz", "gauge", "CPU frequency").u32(ESP.getCpuFreqMHz()).ch('\n');
  metric(o, "esp32_reset_reason", "gauge", "Reset reason enum value").u32((uint8_t)esp_reset_reason()).ch('\n');
  metric(o, "esp32_flash_size_bytes", "gauge", "Flash size").u32(ESP.getFlashChipSize()).ch('\n');
  metric(o, "esp32_sketch_size_bytes", "gauge", "Firmware image size").u32(ESP.getSketchSize()).ch('\n');
  metric(o, "esp32_sketch_free_bytes", "gauge", "OTA partition free size").u32(ESP.getFreeSketchSpace()).ch('\n');
  metric(o, "esp32_wifi_connected", "gauge", "WiFi station connected").u32(wifiUp ? 1 : 0).ch('\n');
  metric(o, "esp32_wifi_rssi_dbm", "gauge", "WiFi RSSI").i32(wifiUp ? WiFi.RSSI() : 0).ch('\n');
  metric(o, "oblatkovac_temperature_celsius", "gauge", "Actual temperature").f1(isnan(tempC) ? 0 : tempC).ch('\n');
  metric(o, "oblatkovac_target_temperature_celsius", "gauge", "Set temperature").i32(targetC).ch('\n');
  metric(o, "oblatkovac_heater_on", "gauge", "Heater state").u32(heaterOn ? 1 : 0).ch('\n');
  metric(o, "oblatkovac_lid_open", "gauge", "Lid open state").u32(lidClosed ? 0 : 1).ch('\n');
  metric(o, "oblatkovac_nano_link_up", "gauge", "Nano UART link state").u32(nanoUp ? 1 : 0).ch('\n');
  metric(o, "oblatkovac_completed_bakes_total", "counter", "Completed bakes since boot").u32(completed).ch('\n');
  metric(o, "oblatkovac_lifetime_bakes_total", "counter", "Wafers baked over the device lifetime (not reset)").u32(lifetimeBakes).ch('\n');
  metric(o, "oblatkovac_open_events_total", "counter", "Lid opening events since boot or the last statistics reset").u32(openingEvents).ch('\n');
  metric(o, "oblatkovac_average_bake_duration_seconds", "gauge", "Average completed bake duration incl overtime")
      .f1(isnan(avgBake()) ? 0 : avgBake()).ch('\n');
  metric(o, "oblatkovac_average_lid_open_seconds", "gauge", "Average lid-open interval").f1(isnan(avgOpen()) ? 0 : avgOpen()).ch('\n');
  metric(o, "oblatkovac_wafers_per_hour", "gauge", "Estimated production rate").f1(isnan(ratePerHour()) ? 0 : ratePerHour()).ch('\n');
  metric(o, "oblatkovac_heater_on_seconds_total", "counter", "Heater on time since boot").u32((uint32_t)(heaterOnMs / 1000)).ch('\n');
  metric(o, "oblatkovac_energy_estimated_wh_total", "counter", "Estimated heater energy since boot").f1(energyWh()).ch('\n');
  metric(o, "oblatkovac_heater_power_watts", "gauge", "Configured heater power").i32(coilW).ch('\n');
  metric(o, "esp32_loop_max_ms", "gauge", "Longest main loop pass since boot").u32(maxLoopMs).ch('\n');
  metric(o, "esp32_loop_slow_total", "counter", "Main loop passes of 1 s or more since boot").u32(slowLoops).ch('\n');
}
