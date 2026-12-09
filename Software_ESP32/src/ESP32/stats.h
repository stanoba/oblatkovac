#pragma once

#include <Arduino.h>
#include "ring.h"

// History, activity log, heater events and baking statistics. Kept in RAM and saved to flash by persist.cpp, so they
// survive a restart or power loss; the statistics count since the last reset (statsReset()).
// temp10 is the median of the 1 s readings in the 10 s window; tmin10/tmax10 their extremes (tenths of a degree),
// tsd10 their population standard deviation in 0.1 degree steps and tn how many readings there were.
struct Sample { uint32_t sec; int16_t temp10; int16_t set10; int16_t tmin10, tmax10; uint8_t tsd10, tn; uint8_t heater; uint8_t lid; uint8_t run; uint8_t ready; };
// ready = 1 while a run is on and its preheat is over (the whole baking period), independent of the relay switching.
struct Activity { uint32_t sec; uint32_t epoch; int32_t value; char type[20]; };
struct HeaterEvent { uint32_t sec; uint8_t state; uint8_t baseline; };

extern Ring<Sample, 1080> history;  // one sample every 10 s: 3 hours
extern Ring<Activity, 100> activities;
extern Ring<HeaterEvent, 200> heaterEvents;
// Grows with every new activity or heater event, so the web UI can skip /api/events while nothing changed.
extern uint32_t eventRevision;
// Set when the lid opens; the next history sample then shows the lid open even if it closed again within the 10 s.
extern bool lidOpenedSinceSample;
// Bake ends: the last 11 give 10 intervals for the rate, the last 240 the per-10-minute counts. Times are in uptimeS().
extern Ring<uint32_t, 11> completedTimes;
extern Ring<uint32_t, 240> bakeLog;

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
// Seconds on the statistics clock: continues across restarts (statsSetClockBase), so history and log keep one time axis.
uint32_t uptimeS();
uint32_t bootUptimeS();  // real seconds since this boot
void statsSetClockBase(uint32_t baseS);
// Zeroes the statistics and counters; history, heater events and the activity log stay (a log entry is added).
// Wafers baked over the whole life of the device: kept in NVS, not touched by statsReset() or a factory reset.
extern uint32_t lifetimeBakes;
void lifetimeLoad();
void statsReset();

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
