#pragma once

#include <Arduino.h>

// The board LED on GPIO8; which one depends on the PlatformIO environment (WAFFLE_BOARD_SUPERMINI_PLUS):
// - SuperMini: blue LED for Wi-Fi. Steady while connected, blinking every 250 ms while connecting and every
//   500 ms on the setup network.
// - SuperMini Plus: WS2812 RGB LED for the machine state; the colours are listed in status_led.cpp.
void statusLedBegin();
void statusLedTick(uint32_t now);
