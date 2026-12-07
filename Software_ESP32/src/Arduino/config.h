// ############################  Static Variables  #############################

#include "shared_config.h"

// Thermostat. 1 = predictive: the relay switches on the temperature expected about a minute from now, because the
// sensor on the frame lags far behind the heater. 0 = plain hysteresis on the measured temperature.
#define WAFFLE_PREDICTIVE_CONTROL 1
// Predictive only: the prediction is temperature + gain x (temperature - its slow average over 2^shift samples of
// 0.5 s), so it looks about gain x 2^shift x 0.5 s ahead (64 s). A higher gain overshoots less but heats up slower.
const uint8_t predict_gain = 2;
const uint8_t predict_shift = 6;
// Predictive only: the heater stays off this far above the set temperature, whatever the prediction says.
const uint8_t predict_max_over = 3;
// Band around the set temperature, C: on below target - hysteresis, off above target + hysteresis.
const double hysteresis = 0.5;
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
