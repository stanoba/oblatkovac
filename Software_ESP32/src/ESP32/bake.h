#pragma once

#include <Arduino.h>

// Run state, bake countdown and the ESP32's own safety limits.
extern bool runEnabled;
extern uint8_t bakeState;          // 0 idle, 1 countdown, 2 overtime
extern bool initialPreheatDone;    // the setpoint has been reached since the run started
extern uint32_t bakeElapsedS, overtimeS;
extern bool safetyTrip;            // the run was stopped for overtemperature
extern uint32_t lastLidActivityMs; // for auto-off
// The run was stopped by the inactivity auto-off (emergency shutdown): true for WAFFLE_AUTO_OFF_ALARM_MS or until
// a run starts or the Start/Stop button is pressed. Drives the ESP32 LED and the Nano's buzzer.
bool autoOffAlarmActive();
void clearAutoOffAlarm();

// Starts a run if the Nano is online and the sensor is fine; logs it. Returns false when refused.
bool startRun();
// Stops the run and logs the given activity. Returns false (and logs nothing) when no run was active,
// so a STOP that arrives twice, from the Nano button or a double click, is logged once.
bool stopRun(const char *activity, int32_t value = 0);
// The Nano link was lost: ends the run without a log entry.
void abortRunNanoLost();
// Ends a countdown or overtime without counting a wafer; the run goes on.
void cancelBake();

void updateBake();
void completeBake();  // the lid opened during overtime: a wafer is done
uint32_t remainingS();
void updateGuards();  // heater-on time, stability, overtemperature limit and auto-off
