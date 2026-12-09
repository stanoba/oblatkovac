#pragma once

#include <Arduino.h>

// UART link to the Nano: telemetry in, control state out.
extern float tempC;  // NaN when unknown or out of range
extern bool lidClosed, heaterOn, sensorFault;
extern bool nanoUp;  // a valid frame arrived within the last 2 s
extern uint8_t encoderEditState;  // as reported by the Nano: 0 not editing, 1 temperature, 2 time
extern uint32_t lastAckSeq;
extern bool lastAckOk;
extern uint32_t lidOpenStartMs;  // when the lid opened; 0 while it is closed

void nanoLinkBegin();
void nanoLinkStartControl(uint32_t now);  // the first control message goes out 500 ms after this
void pollNano();
void nanoStatusTick(uint32_t now);   // works out nanoUp; ends the run when the link is lost
void nanoControlTick(uint32_t now);  // sends HELLO, STATE or SET to the Nano when due
void nanoSendNow();                  // sends the next control message without waiting for the 500 ms poll
void nanoQueueSettings();            // the next control message carries the bake settings (SET)
