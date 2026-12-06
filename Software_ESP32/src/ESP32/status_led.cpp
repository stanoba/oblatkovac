#include "status_led.h"

#include <WiFi.h>
#include "bake.h"
#include "nano_link.h"
#include "net.h"
#include "shared_config.h"

static const uint8_t kLedPin = 8;

#if WAFFLE_BOARD_SUPERMINI_PLUS

// SuperMini Plus: WS2812 RGB LED. The first matching row wins, so a fault always shows and a run is not hidden
// by Wi-Fi trouble (after 15 s without Wi-Fi the setup network stays on until the next restart):
//   Nano offline, sensor fault or overtemperature stop   red, blinking every 250 ms
//   emergency shutdown by the auto-off (60 s)            white, blinking every 125 ms
//   run: overtime, the wafer is done                     green, blinking every 500 ms
//   run: baking (countdown)                              yellow
//   run: ready, preheated and waiting for the lid        green
//   run: heating up                                      red
//   no run, setup network                                purple, blinking every 500 ms
//   no run, connecting to Wi-Fi                          blue, blinking every 250 ms
//   no run                                               dim blue
// The states are the dashboard's; the Nano's RGB LED uses the same colours.
struct Rgb {
  uint8_t r, g, b;
};
static const Rgb kOff = {0, 0, 0};
static const Rgb kRed = {255, 0, 0};
static const Rgb kGreen = {0, 255, 0};
static const Rgb kBlue = {0, 0, 255};
static const Rgb kDimBlue = {0, 0, 64};
static const Rgb kYellow = {255, 160, 0};
static const Rgb kPurple = {180, 0, 255};
static const Rgb kWhite = {255, 255, 255};

static Rgb shown = kOff;
static bool shownOnce = false;

// Scales a full-power colour to WAFFLE_RGB_LED_BRIGHTNESS; a channel that is on stays at least 1.
static uint8_t dim(uint8_t v) {
  const uint16_t scaled = ((uint16_t)v * WAFFLE_RGB_LED_BRIGHTNESS + 50) / 100;
  return v && !scaled ? 1 : (uint8_t)(scaled > 255 ? 255 : scaled);
}

// Writes to the LED only when the colour changes; one update takes about 30 µs.
static void show(const Rgb &c) {
  const Rgb out = {dim(c.r), dim(c.g), dim(c.b)};
  if (shownOnce && out.r == shown.r && out.g == shown.g && out.b == shown.b) return;
  neopixelWrite(kLedPin, out.r, out.g, out.b);
  shown = out;
  shownOnce = true;
}

void statusLedBegin() { show(kOff); }

void statusLedTick(uint32_t now) {
  Rgb color;
  uint16_t blinkMs = 0;
  if (!nanoUp || sensorFault || safetyTrip) {
    color = kRed;
    blinkMs = 250;
  } else if (autoOffAlarmActive()) {
    color = kWhite;
    blinkMs = 125;
  } else if (runEnabled) {
    if (bakeState == 2) {
      color = kGreen;
      blinkMs = 500;
    } else if (bakeState == 1) {
      color = kYellow;
    } else {
      color = initialPreheatDone ? kGreen : kRed;
    }
  } else if (apMode) {
    color = kPurple;
    blinkMs = 500;
  } else if (WiFi.status() != WL_CONNECTED) {
    color = kBlue;
    blinkMs = 250;
  } else {
    color = kDimBlue;
  }
  show(blinkMs && (now / blinkMs) % 2 ? kOff : color);
}

#else

// SuperMini: blue Wi-Fi LED, active-low by default; see WAFFLE_WIFI_LED_ACTIVE_HIGH.
static bool wifiLedState = false;
static uint32_t lastWifiLedMs = 0;

static void setWifiLed(bool on) { digitalWrite(kLedPin, (on == (WAFFLE_WIFI_LED_ACTIVE_HIGH != 0)) ? HIGH : LOW); }

void statusLedBegin() {
  pinMode(kLedPin, OUTPUT);
  setWifiLed(false);
  lastWifiLedMs = millis();
}

void statusLedTick(uint32_t now) {
  if (autoOffAlarmActive()) {  // emergency shutdown by the auto-off: fast blinking, faster than any Wi-Fi state
    if (now - lastWifiLedMs >= 80) {
      lastWifiLedMs = now;
      wifiLedState = !wifiLedState;
      setWifiLed(wifiLedState);
    }
  } else if (!apMode && WiFi.status() == WL_CONNECTED) {
    if (!wifiLedState) {
      wifiLedState = true;
      setWifiLed(true);
    }
  } else {
    const uint32_t blinkMs = apMode ? 500 : 250;
    if (now - lastWifiLedMs >= blinkMs) {
      lastWifiLedMs = now;
      wifiLedState = !wifiLedState;
      setWifiLed(wifiLedState);
    }
  }
}

#endif
