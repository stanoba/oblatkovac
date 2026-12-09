#pragma once

#include <Arduino.h>
#include "shared_config.h"

// Opt-in latency log (WAFFLE_DEBUG_TIMING in shared_config.h): "[T] <millis> <event> <value>" on USB serial.
#if WAFFLE_DEBUG_TIMING
#define TIMING(label, value) do { Serial.print(F("[T] ")); Serial.print(millis()); Serial.print(F(" " label " ")); Serial.println(value); } while (0)
#else
#define TIMING(label, value) do { } while (0)
#endif
