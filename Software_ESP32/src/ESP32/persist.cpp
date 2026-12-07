#include "persist.h"

#include <esp_partition.h>
#include <string.h>
#include <time.h>
#include "bake.h"
#include "settings.h"
#include "stats.h"

namespace {

const uint32_t kMagic = 0x54534657;  // "WFST"
const uint16_t kVersion = 2;
const uint32_t kSector = 4096, kSlotSectors = 5, kSlotBytes = kSector * kSlotSectors;
const uint32_t kSnapshotMs = 300000UL;    // while a run is on
const uint32_t kUrgentMinMs = 60000UL;    // at least this long between two snapshots, whatever the reason
const uint32_t kCounterDebounceMs = 5000UL;
const uint32_t kRestoreGapS = 10;         // assumed time between the last snapshot and the start

struct __attribute__((packed)) Header {
  uint32_t magic;
  uint16_t version, reserved;
  uint32_t seq, len, crc;
  uint32_t clockS, epoch, firstHistSec;
  uint16_t nHist, nAct, nHeat, nLog, nDone;
};
// tmin/tmax are offsets from the median temp10 in tenths of a degree (clamped to +-127).
struct __attribute__((packed)) PSample { uint16_t dSec; int16_t temp10, set10; int8_t dMin, dMax; uint8_t tsd, tn, flags; };
struct __attribute__((packed)) PHeat { uint32_t sec; uint8_t state, baseline; };
struct __attribute__((packed)) PCounters {
  uint16_t version, size;
  uint32_t completed, openingEvents;
  uint64_t bakeDurationSum, lidOpenDurationSum;
  uint32_t bakeDurationN, lidOpenDurationN;
  uint64_t heaterOnMs, readyMs, stableMs;
  uint32_t cycleN, cycleSum, cycleMin, cycleMax;
};

static_assert(sizeof(Header) + 1080 * sizeof(PSample) + 100 * sizeof(Activity) + 200 * sizeof(PHeat) + (240 + 11) * 4 <= kSlotBytes,
              "a snapshot must fit in one slot");

const esp_partition_t *part = nullptr;
uint32_t slotCount = 0, nextSlot = 0, nextSeq = 1;
uint32_t lastSnapMs = 0, savedRev = 0;
bool urgent = false;
uint32_t countersSig = 0, sigChangedMs = 0;
bool sigPending = false;

// Snapshot being written, one sector per persistTick().
uint8_t *jobBuf = nullptr;   // the running job (null = none); points into jobPool
uint8_t *jobPool = nullptr;  // one slot-sized buffer, allocated once at boot: later the heap is too fragmented for 20 KB
uint32_t jobSectors = 0, jobDone = 0, jobSlot = 0;

// Set when a snapshot was restored: the gap to the real time is corrected once the clock is synced.
bool gapFixPending = false;
uint32_t restoredEpoch = 0, restoreClock = 0;

uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n) {
  crc = ~crc;
  while (n--) {
    crc ^= *p++;
    for (uint8_t k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320UL & (0 - (crc & 1)));
  }
  return ~crc;
}

uint32_t headerCrc(const Header &h, const uint8_t *payload) {
  Header c = h;
  c.crc = 0;
  return crc32(crc32(0, (const uint8_t *)&c, sizeof c), payload, h.len);
}

uint32_t nowEpoch() {
  const time_t t = time(nullptr);
  return t > 1600000000 ? (uint32_t)t : 0;
}

uint32_t counterSig() { return completed + openingEvents + lidOpenDurationN + bakeDurationN + cycleN; }

bool erased = false;  // after a factory reset nothing is written again until the restart

void saveCounters() {
  if (erased) return;
  PCounters c = {1, sizeof(PCounters), completed, openingEvents, bakeDurationSum, lidOpenDurationSum, bakeDurationN,
                 lidOpenDurationN, heaterOnMs, readyMs, stableMs, cycleN, cycleSum, cycleMin, cycleMax};
  prefs.putBytes("stats", &c, sizeof c);
  countersSig = counterSig();
  sigPending = false;
}

void restoreCounters() {
  PCounters c;
  if (!prefs.isKey("stats") || prefs.getBytesLength("stats") != sizeof c) return;
  prefs.getBytes("stats", &c, sizeof c);
  if (c.version != 1 || c.size != sizeof c) return;
  completed = c.completed;
  openingEvents = c.openingEvents;
  bakeDurationSum = c.bakeDurationSum;
  lidOpenDurationSum = c.lidOpenDurationSum;
  bakeDurationN = c.bakeDurationN;
  lidOpenDurationN = c.lidOpenDurationN;
  heaterOnMs = c.heaterOnMs;
  readyMs = c.readyMs;
  stableMs = c.stableMs;
  cycleN = c.cycleN;
  cycleSum = c.cycleSum;
  cycleMin = c.cycleMin;
  cycleMax = c.cycleMax;
  countersSig = counterSig();
}

// Reads slot s into buf and checks it; returns its header when valid.
bool readSlot(uint32_t s, uint8_t *buf, Header &h) {
  if (esp_partition_read(part, s * kSlotBytes, &h, sizeof h) != ESP_OK) return false;
  if (h.magic != kMagic || h.version != kVersion || h.len > kSlotBytes - sizeof(Header)) return false;
  if (esp_partition_read(part, s * kSlotBytes + sizeof(Header), buf, h.len) != ESP_OK) return false;
  return headerCrc(h, buf) == h.crc;
}

void restoreSnapshot() {
  uint8_t *buf = jobPool;  // the shared slot buffer (allocated in persistBegin); no job is running yet
  if (!buf) return;
  Header best = {};
  int bestSlot = -1;
  for (uint32_t s = 0; s < slotCount; s++) {
    Header h;
    if (readSlot(s, buf, h) && (bestSlot < 0 || h.seq > best.seq)) {
      best = h;
      bestSlot = (int)s;
    }
  }
  if (bestSlot >= 0 && readSlot((uint32_t)bestSlot, buf, best)) {
    nextSeq = best.seq + 1;
    nextSlot = ((uint32_t)bestSlot + 1) % slotCount;
    const uint8_t *p = buf;
    history.clear();
    activities.clear();
    heaterEvents.clear();
    bakeLog.clear();
    completedTimes.clear();
    uint32_t sec = best.firstHistSec;
    for (uint16_t i = 0; i < best.nHist && i < history.capacity(); i++, p += sizeof(PSample)) {
      PSample ps;
      memcpy(&ps, p, sizeof ps);
      if (i) sec += ps.dSec;
      Sample &s = history.push();
      s.sec = sec;
      s.temp10 = ps.temp10;
      s.set10 = ps.set10;
      s.tmin10 = ps.temp10 == -32768 ? 0 : ps.temp10 + ps.dMin;
      s.tmax10 = ps.temp10 == -32768 ? 0 : ps.temp10 + ps.dMax;
      s.tsd10 = ps.tsd;
      s.tn = ps.tn;
      s.heater = ps.flags & 3;
      s.lid = (ps.flags >> 2) & 1;
      s.run = (ps.flags >> 3) & 1;
      s.ready = (((ps.flags >> 4) & 1) || s.heater == 2) ? 1 : 0;  // older snapshots have no ready bit
    }
    for (uint16_t i = 0; i < best.nAct && i < activities.capacity(); i++, p += sizeof(Activity)) {
      Activity &a = activities.push();
      memcpy(&a, p, sizeof a);
      a.type[sizeof(a.type) - 1] = '\0';
    }
    for (uint16_t i = 0; i < best.nHeat && i < heaterEvents.capacity(); i++, p += sizeof(PHeat)) {
      PHeat ph;
      memcpy(&ph, p, sizeof ph);
      heaterEvents.push() = {ph.sec, ph.state, ph.baseline};
    }
    for (uint16_t i = 0; i < best.nLog && i < bakeLog.capacity(); i++, p += 4) memcpy(&bakeLog.push(), p, 4);
    for (uint16_t i = 0; i < best.nDone && i < completedTimes.capacity(); i++, p += 4) memcpy(&completedTimes.push(), p, 4);
    restoreClock = best.clockS + kRestoreGapS;
    statsSetClockBase(restoreClock);
    if (best.nHist) {  // a break in the graph where the device was off
      Sample &m = history.push();
      m.sec = restoreClock;
      m.temp10 = -32768;
      m.set10 = history.size() > 1 ? history[history.size() - 2].set10 : (int16_t)(targetC * 10);  // keep the target line flat
      m.tmin10 = m.tmax10 = 0;
      m.tsd10 = m.tn = 0;
      m.heater = m.lid = m.run = m.ready = 0;
    }
    restoredEpoch = best.epoch;
    gapFixPending = best.epoch != 0;
    eventRevision++;
    Serial.printf("[ESP] Restored %u samples, %u log entries from flash (snapshot %lu)\n", best.nHist, best.nAct, (unsigned long)best.seq);
  }
}

// The device was off for longer than the assumed gap: as soon as the real time is known, the statistics clock is moved
// forward by the difference and what was recorded since the start (sec >= restoreClock) moves with it, so every restored
// entry keeps its own second and the one time axis (epoch = epochAtClock0 + sec) stays right. Moving the restored data back
// instead would push the oldest entries below zero, where they all collapsed to sec 0 with the same time.
void fixGap() {
  const uint32_t epochNow = nowEpoch();
  if (!epochNow) return;
  gapFixPending = false;
  const uint32_t epochAtRestore = epochNow - (uptimeS() - restoreClock);
  if (epochAtRestore <= restoredEpoch + kRestoreGapS) return;
  const uint32_t shift = epochAtRestore - restoredEpoch - kRestoreGapS;
  auto move = [&](uint32_t &v) {
    if (v >= restoreClock) v += shift;
  };
  statsSetClockBase(uptimeS() - bootUptimeS() + shift);
  for (uint16_t i = 0; i < history.size(); i++) move(history.at(i).sec);
  for (uint16_t i = 0; i < heaterEvents.size(); i++) move(heaterEvents.at(i).sec);
  for (uint16_t i = 0; i < activities.size(); i++) move(activities.at(i).sec);
  for (uint16_t i = 0; i < bakeLog.size(); i++) move(bakeLog.at(i));
  for (uint16_t i = 0; i < completedTimes.size(); i++) move(completedTimes.at(i));
  eventRevision++;
}

void abortJob() {
  jobBuf = nullptr;
}

// Serializes everything into one slot-sized buffer.
bool startJob() {
  abortJob();
  if (erased) return false;
  if (!jobPool) jobPool = (uint8_t *)malloc(kSlotBytes);
  if (!jobPool) return false;
  jobBuf = jobPool;
  memset(jobBuf, 0xFF, kSlotBytes);
  uint8_t *p = jobBuf + sizeof(Header);
  Header h = {};
  h.magic = kMagic;
  h.version = kVersion;
  h.seq = nextSeq;
  h.clockS = uptimeS();
  h.epoch = nowEpoch();
  h.nHist = history.size();
  h.nAct = activities.size();
  h.nHeat = heaterEvents.size();
  h.nLog = bakeLog.size();
  h.nDone = completedTimes.size();
  h.firstHistSec = h.nHist ? history[0].sec : 0;
  for (uint16_t i = 0; i < h.nHist; i++, p += sizeof(PSample)) {
    const Sample &s = history[i];
    const uint32_t d = i ? s.sec - history[i - 1].sec : 0;
    const bool gap = s.temp10 == -32768;
    const int dMin = gap ? 0 : s.tmin10 - s.temp10, dMax = gap ? 0 : s.tmax10 - s.temp10;
    PSample ps = {(uint16_t)(d > 65535 ? 65535 : d), s.temp10, s.set10,
                  (int8_t)(dMin < -127 ? -127 : (dMin > 127 ? 127 : dMin)), (int8_t)(dMax < -127 ? -127 : (dMax > 127 ? 127 : dMax)),
                  s.tsd10, s.tn, (uint8_t)((s.heater & 3) | ((s.lid & 1) << 2) | ((s.run & 1) << 3) | ((s.ready & 1) << 4))};
    memcpy(p, &ps, sizeof ps);
  }
  for (uint16_t i = 0; i < h.nAct; i++, p += sizeof(Activity)) memcpy(p, &activities[i], sizeof(Activity));
  for (uint16_t i = 0; i < h.nHeat; i++, p += sizeof(PHeat)) {
    const HeaterEvent &e = heaterEvents[i];
    PHeat ph = {e.sec, e.state, e.baseline};
    memcpy(p, &ph, sizeof ph);
  }
  for (uint16_t i = 0; i < h.nLog; i++, p += 4) memcpy(p, &bakeLog[i], 4);
  for (uint16_t i = 0; i < h.nDone; i++, p += 4) memcpy(p, &completedTimes[i], 4);
  h.len = (uint32_t)(p - jobBuf) - sizeof(Header);
  h.crc = headerCrc(h, jobBuf + sizeof(Header));
  memcpy(jobBuf, &h, sizeof h);
  jobSectors = (sizeof(Header) + h.len + kSector - 1) / kSector;  // only the sectors that hold data are erased
  jobDone = 0;
  jobSlot = nextSlot;
  urgent = false;
  return true;
}

// Erases and writes one sector; returns true when the snapshot is complete.
bool jobStep() {
  const uint32_t off = jobSlot * kSlotBytes + jobDone * kSector;
  if (esp_partition_erase_range(part, off, kSector) != ESP_OK ||
      esp_partition_write(part, off, jobBuf + jobDone * kSector, kSector) != ESP_OK) {
    Serial.println(F("[ESP] Saving statistics to flash failed"));
    abortJob();
    return true;
  }
  if (++jobDone < jobSectors) return false;
  abortJob();
  nextSeq++;
  nextSlot = (nextSlot + 1) % slotCount;
  lastSnapMs = millis();
  savedRev = eventRevision;
  return true;
}

}  // namespace

void persistBegin() {
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "stats");
  restoreCounters();
  if (part && !jobPool) jobPool = (uint8_t *)malloc(kSlotBytes);
  if (part) {
    slotCount = part->size / kSlotBytes;
    if (slotCount) restoreSnapshot();
    else part = nullptr;
  }
  if (!part) Serial.println(F("[ESP] No \"stats\" partition: only the counters survive a restart (flash once over USB)"));
  lastSnapMs = millis();
  savedRev = eventRevision;
}

void persistRequest() { urgent = true; }

void persistCountersNow() { saveCounters(); }

void persistSaveNow() {
  saveCounters();
  if (!part || !startJob()) return;
  while (jobBuf && !jobStep()) {
  }
}

void persistErase() {
  abortJob();
  erased = true;
  prefs.remove("stats");
  if (part) esp_partition_erase_range(part, 0, part->size);
  nextSlot = 0;
  nextSeq = 1;
}

void persistTick(uint32_t now) {
  if (counterSig() != countersSig) {
    if (!sigPending) {
      sigPending = true;
      sigChangedMs = now;
    } else if (now - sigChangedMs >= kCounterDebounceMs) {
      saveCounters();
    }
  }
  if (!part) return;
  if (gapFixPending) fixGap();
  if (jobBuf) {
    jobStep();
    return;
  }
  const uint32_t since = now - lastSnapMs;
  if ((urgent && since >= kUrgentMinMs) || ((runEnabled || eventRevision != savedRev) && since >= kSnapshotMs)) {
    saveCounters();
    startJob();
  }
}
