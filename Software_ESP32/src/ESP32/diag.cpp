#include "diag.h"

#include <esp_freertos_hooks.h>

float cpuLoad = 0.0f;
uint32_t maxLoopMs = 0, slowLoops = 0;

static volatile uint32_t idleTicks = 0;
static uint32_t maxIdleTicks = 0;

static bool idleHook(void) {
  idleTicks++;
  return true;
}

void diagBegin() { esp_register_freertos_idle_hook(idleHook); }

void diagCpuTick(uint32_t now) {
  static uint32_t lastCpuCheckMs = 0;
  if (now - lastCpuCheckMs < 1000) return;
  const uint32_t ticks = __atomic_exchange_n(&idleTicks, 0u, __ATOMIC_RELAXED);  // read and clear in one step: no tick is lost
  if (ticks > maxIdleTicks) maxIdleTicks = ticks;
  if (maxIdleTicks > 0) {
    const float idlePercent = (float)ticks * 100.0f / (float)maxIdleTicks;
    cpuLoad = 100.0f - idlePercent;
    if (cpuLoad < 0.0f) cpuLoad = 0.0f;
    if (cpuLoad > 100.0f) cpuLoad = 100.0f;
  }
  lastCpuCheckMs = now;
}

// A long pass delays the Nano link: after 2 s without a message the Nano switches the heater off and the run ends.
void diagLoopDone(uint32_t loopStartMs) {
  const uint32_t took = millis() - loopStartMs;
  if (took > maxLoopMs) maxLoopMs = took;
  if (took >= 1000) slowLoops++;
}
