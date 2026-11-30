// ############################  Static Variables  #############################

#include "shared_config.h"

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
