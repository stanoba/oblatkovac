#include "bake.h"

#include "nano_link.h"
#include "persist.h"
#include "settings.h"
#include "stats.h"
#include "timing.h"

bool runEnabled = false;
uint8_t bakeState = 0;
bool initialPreheatDone = false;
uint32_t bakeElapsedS = 0, overtimeS = 0;
bool safetyTrip = false;
static uint32_t autoOffAlarmUntilMs = 0;  // 0 = no alarm

bool autoOffAlarmActive() {
  if (autoOffAlarmUntilMs && (int32_t)(millis() - autoOffAlarmUntilMs) >= 0) autoOffAlarmUntilMs = 0;
  return autoOffAlarmUntilMs != 0;
}

void clearAutoOffAlarm() { autoOffAlarmUntilMs = 0; }
uint32_t lastLidActivityMs = 0;

// Set while the lid is open with a preheated plate (batter can be poured); closing it then starts the countdown.
// Without this the countdown would start by itself the moment preheating reaches the setpoint with a closed lid.
static bool bakeArmed = false;
static uint32_t bakeStartedMs = 0;

bool startRun() {
  if (!nanoUp || sensorFault) return false;
  runEnabled = true;
  clearAutoOffAlarm();
  initialPreheatDone = (!isnan(tempC) && tempC >= targetC);
  addHeaterEvent(uptimeS(), currentIndicatorState());
  addActivity("run_started");
  return true;
}

bool stopRun(const char *activity, int32_t value) {
  if (!runEnabled) return false;
  runEnabled = false;
  bakeState = 0;
  bakeElapsedS = 0;
  overtimeS = 0;
  initialPreheatDone = false;
  addHeaterEvent(uptimeS(), currentIndicatorState());
  addActivity(activity, value);
  persistRequest();
  return true;
}

void cancelBake() {
  bakeState = 0;
  bakeElapsedS = 0;
  overtimeS = 0;
  bakeArmed = false;
}

void abortRunNanoLost() {
  runEnabled = false;
  bakeState = 0;
  bakeElapsedS = 0;
  overtimeS = 0;
}

void completeBake() {
  const uint32_t now = uptimeS();
  noteCycle(now);
  const uint32_t total = (millis() - bakeStartedMs) / 1000;
  noteBakeTime(now, total);
  addActivity("bake_complete", total);
  Serial.printf("[ESP] Bake completed: count=%lu, duration=%lu s\n", (unsigned long)completed, (unsigned long)total);
  bakeState = 0;
  bakeElapsedS = 0;
  overtimeS = 0;
}

// Seconds shown as remaining: whole seconds still to go, rounded down, so the number changes as soon as the bake
// starts. It reads 0 during the last second; the bake still ends (and beeps) after the full set time.
uint32_t remainingS() {
  return bakeState == 1 && bakeElapsedS < (uint32_t)durationS ? (uint32_t)durationS - bakeElapsedS - 1 : 0;
}

void updateBake() {
  const uint32_t now = millis();
  if (!nanoUp || sensorFault || !runEnabled) {
    bakeState = 0;
    initialPreheatDone = false;
    bakeArmed = false;
    return;
  }
  if (!initialPreheatDone && !isnan(tempC) && tempC >= targetC) {
    initialPreheatDone = true;
    addHeaterEvent(uptimeS(), currentIndicatorState());
    addActivity("temp_reached", (int32_t)lroundf(tempC));
  }
  if (!initialPreheatDone) bakeArmed = false;
  if (!lidClosed) {
    if (initialPreheatDone) bakeArmed = true;
    if (bakeState == 1) bakeState = 0;
    return;
  }
  if (bakeState == 0) {
    if (!bakeArmed) return;
    bakeArmed = false;
    bakeState = 1;
    bakeStartedMs = now;
    TIMING("bake-start", durationS);
    bakeElapsedS = 0;
    overtimeS = 0;
  }
  // The set time may change during a bake, so countdown or overtime follows from the elapsed time on every pass.
  bakeElapsedS = (now - bakeStartedMs) / 1000;
  const uint32_t limit = (uint32_t)durationS;
  if (bakeElapsedS >= limit) {
    if (bakeState == 1) {
      bakeState = 2;
      addActivity("timer_done", durationS);
    }
    overtimeS = bakeElapsedS - limit;
  } else {
    bakeState = 1;
    overtimeS = 0;
  }
}

static void stopForSafety(const char *type, int32_t value) {
  stopRun(type, value);
  Serial.printf("[ESP] Heating stopped: %s (%ld)\n", type, (long)value);
  nanoSendNow();
}

void updateGuards() {
  static uint32_t lastMs = 0;
  static bool wasRun = false;
  const uint32_t now = millis(), dt = lastMs ? now - lastMs : 0;
  lastMs = now;
  if (nanoUp && heaterOn) heaterOnMs += dt;
  if (runEnabled && initialPreheatDone && nanoUp && !sensorFault && !isnan(tempC)) {
    readyMs += dt;
    if (fabsf(tempC - targetC) <= 5.0f) stableMs += dt;
  }
  if (runEnabled && !wasRun) {
    safetyTrip = false;
    lastLidActivityMs = now;
  }
  if (runEnabled && !isnan(tempC) && tempC >= safeTempC()) {
    safetyTrip = true;
    stopForSafety("overtemp_stop", (int32_t)lroundf(tempC));
  } else if (runEnabled && autoOffMin > 0 && now - lastLidActivityMs >= (uint32_t)autoOffMin * 60000UL) {
    autoOffAlarmUntilMs = (now + WAFFLE_AUTO_OFF_ALARM_MS) | 1;  // |1: never 0
    stopForSafety("auto_off", autoOffMin);
  }
  wasRun = runEnabled;
}
