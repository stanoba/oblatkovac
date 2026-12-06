#pragma once

#include <Arduino.h>

// Keeps statistics, history and logs over restarts and power loss with little flash wear.
//  - Counters (~100 bytes) go to NVS 5 s after a wafer, a lid opening or a cycle was counted: NVS spreads the writes.
//  - History and logs (about 13 KB) go to the "stats" partition, a ring of 8 slots of 4 sectors. Every snapshot goes
//    to the next slot with a sequence number and a CRC, so a write cut short leaves the previous one intact. It is
//    written every 5 minutes while a run is on (or after new log entries), at the latest 60 s after a stop or a reset,
//    and at once before a restart or an update. Devices without the partition keep only the counters.
void persistBegin();               // after loadSettings(): restores counters, history and logs
void persistTick(uint32_t now);    // from loop(): debounced counters, one flash sector of a snapshot per pass
void persistRequest();             // a snapshot soon (run stopped, statistics reset)
void persistSaveNow();             // counters and snapshot, synchronous: call before ESP.restart() and OTA
void persistCountersNow();         // counters only
void persistErase();               // factory reset: forget everything saved
