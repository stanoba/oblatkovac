#pragma once

// Shared configuration for the Nano and ESP32 firmware.
// Set temperature. The range in use is set on the ESP32's Settings page; these are its defaults and bounds:
//   WAFFLE_MIN_TEMPERATURE_C        default minimum
//   WAFFLE_MAX_TEMPERATURE_C        default maximum and the ceiling: Settings can only lower it
//   WAFFLE_MIN_TEMPERATURE_FLOOR_C  lowest minimum Settings accepts
// The ESP32 stops heating 10 °C above the maximum from Settings, so at most at WAFFLE_MAX_TEMPERATURE_C + 10 °C.
#define WAFFLE_DEFAULT_TEMPERATURE_C 134 //134
#define WAFFLE_MIN_TEMPERATURE_C 100     //100
#define WAFFLE_MAX_TEMPERATURE_C 220     //200
#define WAFFLE_MIN_TEMPERATURE_FLOOR_C 19
// Defaults of the two preset buttons on the dashboard (adjustable in Settings): baking and burning in the plates.
#define WAFFLE_PRESET1_TEMPERATURE_C WAFFLE_DEFAULT_TEMPERATURE_C
#define WAFFLE_PRESET2_TEMPERATURE_C 200

#define WAFFLE_DEFAULT_BAKE_TIME_S 30   //30
#define WAFFLE_MIN_BAKE_TIME_S 10       //10
#define WAFFLE_MAX_BAKE_TIME_S 90       //90

// Thermostat prediction in seconds (Settings page, "Temperature prediction"). The Nano switches the heater on the
// temperature expected this far ahead, from its trend, to make up for a sensor that lags behind the heater.
// 0 = off: plain hysteresis on the measured temperature. About 64 s suits a thermistor on the frame; one directly on
// the plate needs little or none (0-15 s). How to choose it from an export: docs/ANALYZE_EXPORT.md.
#define WAFFLE_DEFAULT_PREDICT_S 64
#define WAFFLE_MAX_PREDICT_S 120

// The lid contact must read the same for this long before a change counts (a flickering contact is one opening).
#ifndef WAFFLE_LID_DEBOUNCE_MS
#define WAFFLE_LID_DEBOUNCE_MS 300UL
#endif
#define WAFFLE_ENCODER_EDIT_TIMEOUT_MS 10000UL  // Exit edit mode after 10 s idle.
// Buzzer: setpoint reached = 2 short beeps, bake time over = 1 long; faults, once each: overtemperature = 5 short,
// sensor = 4 short, link to the ESP32 lost during a run = 2 short and a long one.
#define WAFFLE_BUZZER_BEEP_MS 1000UL
#define WAFFLE_BUZZER_SHORT_MS 150UL
#define WAFFLE_BUZZER_GAP_MS 150UL
// A fault beeps again only after it has been gone this long, so a loose sensor that flickers does not keep beeping.
#define WAFFLE_BUZZER_ALARM_REARM_MS 10000UL
// Emergency shutdown by the inactivity auto-off: the ESP32 status LED signals it this long, until a run starts
// or the Start/Stop button is pressed; the Nano plays three long beeps once.
#define WAFFLE_AUTO_OFF_ALARM_MS 60000UL
#define WAFFLE_DEBUG 0  // Set to 1 to print verbose UART frame diagnostics.
#define WAFFLE_DEBUG_TIMING 0  // Set to 1 to log lid -> countdown -> display timing.
// Nano status messages on USB serial ("[Nano] Heater relay ON" and so on). Off (0) by default, which saves about 3 KB of
// the Nano's flash and 280 bytes of its RAM; nothing is printed on its USB port then. Set to 1 for troubleshooting.
#ifndef WAFFLE_NANO_LOG
#define WAFFLE_NANO_LOG 0
#endif

// Hardware logic switches. Defaults keep the original behaviour.
// The lid (reed) sensor on the Nano's pin 6 reads HIGH when the lid is closed (original PCB). For the other wiring,
// switch on "Lid sensor inverted" on the ESP32's Settings page.
// ESP32 board, set by the PlatformIO environment, not here:
//   env esp32c3       ESP32-C3 SuperMini: blue Wi-Fi LED on GPIO8, polarity per WAFFLE_WIFI_LED_ACTIVE_HIGH below.
//   env esp32c3_plus  ESP32-C3 SuperMini Plus: WS2812 RGB LED on GPIO8 shows the machine state (status_led.cpp).
//                     The board's blue LED shares GPIO8 and stays off.
#ifndef WAFFLE_BOARD_SUPERMINI_PLUS
#define WAFFLE_BOARD_SUPERMINI_PLUS 0
#endif
// Brightness of that RGB LED in percent (1-100); a WS2812 at full power is dazzling.
#define WAFFLE_RGB_LED_BRIGHTNESS 10
// Blue Wi-Fi LED on GPIO8 of the ESP32-C3 Mini / Super Mini (env esp32c3 only):
//   0 = active-low (LOW switches the LED on), as on the original board.
//   1 = active-high (HIGH switches the LED on). Use it when the LED is on while Wi-Fi is down and off while connected.
#define WAFFLE_WIFI_LED_ACTIVE_HIGH 0

static_assert(WAFFLE_MIN_TEMPERATURE_FLOOR_C <= WAFFLE_MIN_TEMPERATURE_C && WAFFLE_MIN_TEMPERATURE_C < WAFFLE_MAX_TEMPERATURE_C,
              "temperature range: floor <= minimum < maximum");
static_assert(WAFFLE_DEFAULT_TEMPERATURE_C >= WAFFLE_MIN_TEMPERATURE_C && WAFFLE_DEFAULT_TEMPERATURE_C <= WAFFLE_MAX_TEMPERATURE_C,
              "default temperature outside the default range");
static_assert(WAFFLE_DEFAULT_PREDICT_S >= 0 && WAFFLE_DEFAULT_PREDICT_S <= WAFFLE_MAX_PREDICT_S && WAFFLE_MAX_PREDICT_S <= 255,
              "prediction: 0 <= default <= maximum <= 255 s");
static_assert(WAFFLE_MAX_TEMPERATURE_C <= 240, "the maximum must stay well below the Nano's 250 C sensor limit");
static_assert(WAFFLE_PRESET1_TEMPERATURE_C >= WAFFLE_MIN_TEMPERATURE_FLOOR_C && WAFFLE_PRESET1_TEMPERATURE_C <= WAFFLE_MAX_TEMPERATURE_C &&
              WAFFLE_PRESET2_TEMPERATURE_C >= WAFFLE_MIN_TEMPERATURE_FLOOR_C && WAFFLE_PRESET2_TEMPERATURE_C <= WAFFLE_MAX_TEMPERATURE_C,
              "preset temperatures outside floor..maximum");
