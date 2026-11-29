#pragma once

// Shared configuration for the Nano and ESP32 firmware.
#define WAFFLE_DEFAULT_TEMPERATURE_C 134 //134
#define WAFFLE_MIN_TEMPERATURE_C 100     //100
#define WAFFLE_MAX_TEMPERATURE_C 180     //180

#define WAFFLE_DEFAULT_BAKE_TIME_S 30   //30
#define WAFFLE_MIN_BAKE_TIME_S 10       //10
#define WAFFLE_MAX_BAKE_TIME_S 90       //90

#define WAFFLE_ENCODER_EDIT_TIMEOUT_MS 10000UL  // Exit edit mode after 10 s idle.
#define WAFFLE_BUZZER_BEEP_MS 1000UL
#define WAFFLE_DEBUG 0  // Set to 1 to print verbose UART frame diagnostics.
#define WAFFLE_DEBUG_TIMING 0  // Set to 1 to log lid -> countdown -> display timing.
// Nano status messages on USB serial ("[Nano] Heater relay ON" and so on). Set to 0 to leave them out:
// that frees about 3 KB of the Nano's flash and 280 bytes of its RAM, but nothing is printed on its USB port any more.
#ifndef WAFFLE_NANO_LOG
#define WAFFLE_NANO_LOG 1
#endif

// Hardware logic switches. Defaults keep the original behaviour.
// Lid (reed) sensor, read by the Nano on pin 6:
//   0 = HIGH means lid closed, LOW means open (original PCB).
//   1 = inverted: LOW means lid closed, HIGH means open. Use it when the lid shows as open while it is closed.
#define WAFFLE_LID_SENSOR_INVERTED 0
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
