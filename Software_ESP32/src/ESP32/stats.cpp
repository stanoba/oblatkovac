#include "stats.h"

#include <time.h>
#include "bake.h"
#include "nano_link.h"
#include "settings.h"

Ring<Sample, 1080> history;
Ring<Activity, 100> activities;
Ring<HeaterEvent, 200> heaterEvents;
uint32_t eventRevision = 0;
bool lidOpenedSinceSample = false;

uint32_t completed = 0, openingEvents = 0;
uint64_t bakeDurationSum = 0, lidOpenDurationSum = 0;
uint32_t bakeDurationN = 0, lidOpenDurationN = 0;
uint64_t heaterOnMs = 0, readyMs = 0, stableMs = 0;
uint32_t cycleN = 0, cycleSum = 0, cycleMin = 0, cycleMax = 0;

static uint32_t bootMs = 0, lastSampleMs = 0, lastCycleDoneMs = 0;
static const uint32_t kMaxCycleS = 300;  // a longer gap between two wafers is a break, not a cycle
Ring<uint32_t, 11> completedTimes;
Ring<uint32_t, 240> bakeLog;
static uint32_t clockBaseS = 0;

void statsBegin(uint32_t bootMillis) { bootMs = bootMillis; }
void statsStartSampling(uint32_t now) { lastSampleMs = now; }
uint32_t bootUptimeS() { return (millis() - bootMs) / 1000; }
uint32_t uptimeS() { return clockBaseS + bootUptimeS(); }
void statsSetClockBase(uint32_t baseS) { clockBaseS = baseS; }

void addActivity(const char *type, int32_t value) {
  Activity &a = activities.push();
  a.sec = uptimeS();
  const time_t now = time(nullptr);
  a.epoch = now > 1600000000 ? (uint32_t)now : 0;
  a.value = value;
  strncpy(a.type, type, sizeof(a.type) - 1);
  a.type[sizeof(a.type) - 1] = '\0';
  eventRevision++;
}

void addHeaterEvent(uint32_t sec, uint8_t state, bool baseline) {
  // An event is a change of state: the same state again (stopping a run and then switching the relay off both end in 0)
  // is not logged twice.
  if (!baseline && heaterEvents.size() && heaterEvents[heaterEvents.size() - 1].state == state) return;
  heaterEvents.push() = {sec, state, (uint8_t)(baseline ? 1 : 0)};
  eventRevision++;
}

uint8_t currentIndicatorState() {
  if (!runEnabled) return 0;
  // 1 = heating (the whole preheat counts, also the moments the relay is off in the hysteresis band), 2 = holding.
  return (heaterOn || !initialPreheatDone) ? 1 : 2;
}

// The temperature in a history sample is the median of the readings taken once a second over its 10 s, so a
// single-second glitch (a touched sensor, relay noise) does not draw a spike; the live value is not filtered.
static float tempWin[10];
static uint8_t tempWinN = 0;

static void collectTemp(uint32_t now) {
  static uint32_t lastMs = 0;
  if (now - lastMs < 1000) return;
  lastMs = now;
  if (!isnan(tempC) && tempWinN < 10) tempWin[tempWinN++] = tempC;
}

struct TempStats { int16_t med10, min10, max10; uint8_t sd10, n; };

static TempStats sampleTemp() {
  TempStats r = {-32768, 0, 0, 0, 0};
  const uint8_t n = tempWinN;
  tempWinN = 0;
  if (n == 0) {
    if (!isnan(tempC)) r.med10 = r.min10 = r.max10 = (int16_t)(tempC * 10);
    return r;
  }
  double sum = 0, sq = 0;
  for (uint8_t i = 0; i < n; i++) { sum += tempWin[i]; sq += (double)tempWin[i] * tempWin[i]; }
  const double mean = sum / n;
  const double var = sq / n - mean * mean;
  float mn = tempWin[0], mx = tempWin[0];
  for (uint8_t i = 1; i < n; i++) { if (tempWin[i] < mn) mn = tempWin[i]; if (tempWin[i] > mx) mx = tempWin[i]; }
  float med = tempWin[n - 1];  // fewer than 3 readings: the latest one, like the live value
  if (n >= 3 && !isnan(tempC)) {
    for (uint8_t i = 1; i < n; i++)  // insertion sort of at most 10 values
      for (uint8_t j = i; j > 0 && tempWin[j - 1] > tempWin[j]; j--) {
        const float x = tempWin[j];
        tempWin[j] = tempWin[j - 1];
        tempWin[j - 1] = x;
      }
    med = tempWin[n / 2];
  } else if (!isnan(tempC)) {
    med = tempC;
  }
  if (isnan(tempC)) return r;  // sensor lost right now: a gap, like before
  const int sd = var > 0 ? (int)(sqrt(var) * 10 + 0.5) : 0;
  r.med10 = (int16_t)(med * 10);
  r.min10 = (int16_t)(mn * 10);
  r.max10 = (int16_t)(mx * 10);
  r.sd10 = sd > 255 ? 255 : sd;
  r.n = n;
  return r;
}

static void addSample() {
  Sample &s = history.push();
  s.sec = uptimeS();
  const TempStats t = sampleTemp();
  s.temp10 = t.med10;
  s.tmin10 = t.min10;
  s.tmax10 = t.max10;
  s.tsd10 = t.sd10;
  s.tn = t.n;
  s.set10 = (int16_t)(targetC * 10);
  s.heater = currentIndicatorState();
  s.lid = (!lidClosed || lidOpenedSinceSample) ? 1 : 0;
  lidOpenedSinceSample = false;
  s.run = runEnabled ? 1 : 0;
  s.ready = (runEnabled && initialPreheatDone) ? 1 : 0;
}

void statsSampleTick(uint32_t now) {
  collectTemp(now);
  if (now - lastSampleMs >= 10000) {
    lastSampleMs = now;
    addSample();
  }
}

void noteCycle(uint32_t nowS) {
  bakeLog.push() = nowS;
  const uint32_t ms = millis();
  if (lastCycleDoneMs) {
    const uint32_t c = (ms - lastCycleDoneMs) / 1000;
    if (c <= kMaxCycleS) {
      cycleSum += c;
      if (!cycleN || c < cycleMin) cycleMin = c;
      if (c > cycleMax) cycleMax = c;
      cycleN++;
    }
  }
  lastCycleDoneMs = ms;
}

uint32_t lifetimeBakes = 0;
void lifetimeLoad() { lifetimeBakes = prefs.getUInt("lifeBakes", 0); }

void noteBakeTime(uint32_t nowS, uint32_t bakeS) {
  completed++;
  prefs.putUInt("lifeBakes", ++lifetimeBakes);  // one NVS write per finished wafer
  bakeDurationSum += bakeS;
  bakeDurationN++;
  completedTimes.push() = nowS;
}

void statsReset() {
  completed = openingEvents = 0;
  bakeDurationSum = lidOpenDurationSum = 0;
  bakeDurationN = lidOpenDurationN = 0;
  heaterOnMs = readyMs = stableMs = 0;
  cycleN = cycleSum = cycleMin = cycleMax = 0;
  lastCycleDoneMs = 0;  // the first wafer after the reset is not a cycle after the test one
  completedTimes.clear();
  bakeLog.clear();
  addActivity("stats_reset");
}

float avgBake() { return bakeDurationN ? (float)bakeDurationSum / bakeDurationN : NAN; }
float avgOpen() { return lidOpenDurationN ? (float)lidOpenDurationSum / lidOpenDurationN : NAN; }

float ratePerHour() {
  if (completedTimes.size() < 2) return NAN;
  const uint8_t intervals = completedTimes.size() - 1;
  uint64_t sum = 0;
  for (uint8_t i = 0; i < intervals; i++) sum += (uint32_t)(completedTimes[i + 1] - completedTimes[i]);
  const float mean = (float)sum / intervals;
  return mean > 0 ? 3600.0f / mean : NAN;
}

float energyWh() { return (float)((double)heaterOnMs * coilW / 3600000.0); }

void per10(uint16_t counts[6]) {
  for (uint8_t i = 0; i < 6; i++) counts[i] = 0;
  const uint32_t now = uptimeS();
  for (uint16_t i = 0; i < bakeLog.size(); i++) {
    const uint32_t age = now - bakeLog[i];
    if (age < 3600) counts[5 - age / 600]++;
  }
}
