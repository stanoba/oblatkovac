#pragma once

#include <Arduino.h>

// CPU load from the FreeRTOS idle hook, and how long loop() takes.
extern float cpuLoad;      // percent: idle-hook calls in the last second against the most seen in any second
extern uint32_t maxLoopMs; // longest loop() pass since boot
extern uint32_t slowLoops; // loop() passes of 1 s or more: half the time after which the Nano drops the link

void diagBegin();
void diagCpuTick(uint32_t now);
void diagLoopDone(uint32_t loopStartMs);
