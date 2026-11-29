#pragma once

#include <Arduino.h>
#include "ring.h"

// History, activity log, heater events and baking statistics. Kept in RAM only, counted since boot.
struct Sample { uint32_t sec; int16_t temp10; int16_t set10; uint8_t heater; uint8_t lid; uint8_t run; };
struct Activity { uint32_t sec; uint32_t epoch; int32_t value; char type[20]; };
struct HeaterEvent { uint32_t sec; uint8_t state; uint8_t baseline; };

extern Ring<Sample, 1080> history;  // one sample every 10 s: 3 hours
extern Ring<Activity, 100> activities;
extern Ring<HeaterEvent, 200> heaterEvents;
// Grows with every new activity or heater event, so the web UI can skip /api/events while nothing changed.
extern uint32_t eventRevision;

extern uint32_t completed, openingEvents;
extern uint64_t bakeDurationSum, lidOpenDurationSum;
extern uint32_t bakeDurationN, lidOpenDurationN;
// Heater-on time, time ready (preheated) and the part of it within 5 °C of the setpoint.
extern uint64_t heaterOnMs, readyMs, stableMs;
// Wafer-to-wafer cycle times; a gap longer than 300 s is a break, not a cycle.
extern uint32_t cycleN, cycleSum, cycleMin, cycleMax;

void statsBegin(uint32_t bootMillis);
void statsStartSampling(uint32_t now);
void statsSampleTick(uint32_t now);  // one history sample every 10 s
uint32_t uptimeS();

void addActivity(const char *type, int32_t value = 0);
void addHeaterEvent(uint32_t sec, uint8_t state, bool baseline = false);
uint8_t currentIndicatorState();  // 0 = idle (blue), 1 = heating (red), 2 = ready, setpoint reached (green)
void noteCycle(uint32_t nowS);    // a wafer was finished: cycle time and the per-10-minute log
void noteBakeTime(uint32_t nowS, uint32_t bakeS);

float avgBake();
float avgOpen();
float ratePerHour();
float energyWh();
void per10(uint16_t counts[6]);  // wafers finished in each of the last six 10-minute windows, oldest first
