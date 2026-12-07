// ############################  Static Variables  #############################

#include "shared_config.h"

// Thermostat: the heater switches on within +-hysteresis of the set temperature, applied to the temperature predicted
// predictS seconds ahead (Settings page; default and range in shared_config.h, 0 = the measured temperature).
const double hysteresis = 0.5;
// The trend for the prediction is the temperature minus its slow average over 2^predict_shift samples of 0.5 s (32 s).
const uint8_t predict_shift = 6;
// The heater stays off this far above the set temperature, whatever the prediction says.
const uint8_t predict_max_over = 3;
const int default_temp = WAFFLE_DEFAULT_TEMPERATURE_C;
// Temperature range until the ESP32 sends the one from its Settings page; max_temp and temp_floor also bound that one.
const int min_temp = WAFFLE_MIN_TEMPERATURE_C;
const int max_temp = WAFFLE_MAX_TEMPERATURE_C;
const int temp_floor = WAFFLE_MIN_TEMPERATURE_FLOOR_C;
const int default_time = WAFFLE_DEFAULT_BAKE_TIME_S;
const int min_time = WAFFLE_MIN_BAKE_TIME_S;
const int max_time = WAFFLE_MAX_BAKE_TIME_S;
// Green PWM level (0-255) mixed with full red for the yellow "baking" colour of the RGB LED.
// Raise it if yellow looks orange, lower it if yellow looks green.
const uint8_t led_yellow_green = 96;
