#include <Arduino.h>
#include <SoftwareSerial.h>
#include <EEPROM.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <thermistor.h>
#include "pins.h"
#include "config.h"
#include "protocol.h"
#include "firmware_version.h"

// Opt-in latency log (WAFFLE_DEBUG_TIMING in shared_config.h): "[T] <millis> <event> <value>" on USB serial.
#if WAFFLE_DEBUG_TIMING
#define TIMING(label, value) do { Serial.print(F("[T] ")); Serial.print(millis()); Serial.print(F(" " label " ")); Serial.println(value); } while (0)
#else
#define TIMING(label, value) do { } while (0)
#endif

SoftwareSerial espLink(bridge::kNanoRxPin, bridge::kNanoTxPin);
U8G2_SH1106_128X64_NONAME_1_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, i2c_scl_pin, i2c_sda_pin);
// Sensor 0 corresponds to TEMP_SENSOR_0 (table 80) in Configuration.h and index 0 in heater_ttbl_map
thermistor therm1(thermistor_pin, 0);

static float temperatureC = NAN;
static int targetC = default_temp;
static int durationS = default_time;
static bool runRequested = false;
static bool runInterlockLatch = false;
static bool heaterOn = false;
static bool lidClosed = false;
static bool linkUp = false;
static bool faultSensor = false;
static bool linkLogInitialized = false, lastLoggedLinkUp = false;
static bool faultLogInitialized = false, lastLoggedFault = false;
static bool lastLoggedHeater = false;
static uint32_t lastHeartbeat = 0;
static uint32_t lastSample = 0;
static uint32_t lastFallbackStatus = 0;
static uint32_t txSeq = 0;
static uint32_t lastCommandSeq = 0;
static bool haveCommandSeq = false;
static char rxLine[bridge::kMaxLineLength];
static uint8_t rxLen = 0;
static bool telemetryLid = false;     // lid state the ESP32 was last told
static uint32_t lastFrameSentMs = 0;
static bool buttonStable = HIGH;
static bool buttonRaw = HIGH;
static uint32_t buttonChangedAt = 0;
static bool prevLidClosed = false;
static uint32_t lidTransitionAt = 0;
static uint32_t openStartedAt = 0;
static uint32_t lidOpenSeconds = 0;
static uint32_t displayCount = 0;
static uint32_t displayRemaining = 0;
static uint32_t displayOvertime = 0;
static uint8_t displayMode = 0;
static bool timerBeepActive = false;
static uint32_t timerBeepOffAt = 0;
static bool targetReachedBeeped = false;
static uint8_t encoderState = 0;
static int8_t encoderSteps = 0;
static bool encoderButtonStable = HIGH;
static bool encoderButtonRaw = HIGH;
static uint32_t encoderButtonChangedAt = 0;
// Encoder button: a short press (acts on release) changes the edit mode, holding it shows the ESP32 IP address.
static const uint16_t kShortPressMaxMs = 1000;
static const uint16_t kIpHoldMs = 3000;
static const uint16_t kIpScreenMs = 5000;
static uint32_t encoderPressStartedMs = 0;
static uint32_t ipScreenShownMs = 0;
static bool encoderPressPending = false;
static bool ipScreenActive = false;
static uint32_t espIp = 0;        // from STATE, first octet in the top byte; 0 = none
static bool espIpIsAp = false;    // address of the ESP32 setup network
static uint32_t lastDisplay = 0;
static bool displayNeedsUpdate = true;
// Reversed from the previous mapping so clockwise rotation increases values.
static const int8_t encoderTable[16] = {0,1,-1,0,-1,0,0,1,1,0,0,-1,0,-1,1,0};

// Encoder edit mode: 0 = idle, 1 = edit temperature, 2 = edit time
static uint8_t encoderEditMode = 0;
static uint32_t encoderIdleMs = 0;   // millis() when encoderEditMode was last changed
static bool blinkState = false;
static uint32_t lastBlinkMs = 0;

// Synchronized event queue: events are sent immediately following command reception
// to avoid bus contention on half-duplex SoftwareSerial.
static int8_t pendingEncSteps = 0;
static bool pendingMode = false;
static bool pendingStart = false;
static bool pendingStop = false;

static uint8_t crc8(const char *s, size_t n) {
  uint8_t c = 0;
  while (n--) { c ^= (uint8_t)*s++; for (uint8_t b=0;b<8;b++) c = (c & 0x80) ? (uint8_t)((c<<1)^0x07) : (uint8_t)(c<<1); }
  return c;
}

static bool validFrame(char *line) {
  char *star = strrchr(line, '*');
  if (!star || strlen(star) != 3) {
    Serial.print(F("[Nano Format ERR] star="));
    Serial.println(star ? star : "null");
    return false;
  }
  uint8_t got = (uint8_t)strtoul(star + 1, nullptr, 16);
  uint8_t calc = crc8(line, star - line);
  if (calc != got) {
    Serial.print(F("[Nano CRC ERR] calc=0x")); Serial.print(calc, HEX);
    Serial.print(F(" got=0x")); Serial.print(got, HEX);
    Serial.print(F(" line=")); Serial.println(line);
    return false;
  }
  *star = '\0';
  return true;
}

static void sendFrame(const char *payload) {
  espLink.print(payload); espLink.print('*');
  char hex[3]; snprintf(hex, sizeof(hex), "%02X", crc8(payload, strlen(payload)));
  espLink.println(hex);
  lastFrameSentMs = millis();
}

static void sendEvent(const char *event, const char *value = nullptr) {
  char payload[40];
  if (value) snprintf(payload, sizeof(payload), "EV,%lu,%s,%s", (unsigned long)++txSeq, event, value);
  else snprintf(payload, sizeof(payload), "EV,%lu,%s", (unsigned long)++txSeq, event);
  sendFrame(payload);
}

static void sendAck(const char *seq, bool accepted) {
  char payload[32];
  snprintf(payload, sizeof(payload), "ACK,%s,%s", seq, accepted ? "OK" : "ERR");
  sendFrame(payload);
}

static void sendTelemetry() {
#if WAFFLE_DEBUG_TIMING
  static bool reportedLid = false;
  if (lidClosed != reportedLid) { reportedLid = lidClosed; TIMING("lid-sent", lidClosed); }
#endif
  char out[bridge::kMaxLineLength];
  // AVR printf does not enable floating-point formatting by default; %.1f
  // becomes '?' on Nano. Encode tenths as integers and format the decimal
  // point ourselves so the existing ESP32 protocol/parser stays unchanged.
  int tempTenths = -10;
  if (!isnan(temperatureC) && !faultSensor) {
    tempTenths = (int)(temperatureC * 10.0f + (temperatureC >= 0.0f ? 0.5f : -0.5f));
  }
  int tempWhole = tempTenths / 10;
  int tempFraction = tempTenths % 10;
  if (tempFraction < 0) tempFraction = -tempFraction;
  snprintf(out, sizeof(out), "IO,%lu,%d.%d,%u,%u,%u,%u,%lu,%u,%d,%d",
    (unsigned long)++txSeq,
    tempWhole,
    tempFraction,
    lidClosed ? 1 : 0,
    heaterOn ? 1 : 0,
    faultSensor ? 1 : 0,
    encoderEditMode,
    (unsigned long)lidOpenSeconds,
    linkUp ? 1 : 0,
    targetC,
    durationS);
  sendFrame(out);
  telemetryLid = lidClosed;
  lidOpenSeconds = 0;
}

static void flushPendingEvents() {
  if (pendingStop) {
    sendEvent("STOP");
    pendingStop = false;
  }
  if (pendingStart) {
    sendEvent("START");
    pendingStart = false;
  }
  // pendingMode is now handled locally on Nano (encoder edit mode cycles 0->1->2->0)
  pendingMode = false;
  // Sync the final absolute values so the ESP32 does not have to infer which
  // setting an encoder delta belongs to.
  if (encoderEditMode == 0 && pendingEncSteps != 0) {
    char payload[48];
    snprintf(payload, sizeof(payload), "EV,%lu,SET,%d,%d",
      (unsigned long)++txSeq, targetC, durationS);
    sendFrame(payload);
    pendingEncSteps = 0;
  }
}

static void rejectCommand(const char *seq, const char *reason, const char *command = nullptr) {
  Serial.print(F("[Nano] Rejected ESP command seq=")); Serial.print(seq);
  Serial.print(F(" reason=")); Serial.print(reason);
  if (command) { Serial.print(F(" command=")); Serial.print(command); }
  Serial.print(F(" lastSeq=")); Serial.print(lastCommandSeq);
  Serial.print(F(" target=")); Serial.print(targetC);
  Serial.print(F(" time=")); Serial.println(durationS);
  sendAck(seq, false);
}

static void handleFrame(char *line) {
  if (!validFrame(line)) return;
  char *save = nullptr;
  char *type = strtok_r(line, ",", &save);
  char *seq = strtok_r(nullptr, ",", &save);
  if (!type || !seq || strcmp(type, "CMD") != 0) return;
  uint32_t incomingSeq = strtoul(seq, nullptr, 10);
  char *cmd = strtok_r(nullptr, ",", &save);
  if (!cmd) return;
  if (strcmp(cmd, "HELLO") == 0) {
    Serial.print(F("[Nano] Accepted HELLO seq=")); Serial.println(incomingSeq);
    lastCommandSeq = incomingSeq; haveCommandSeq = true;
    lastHeartbeat = millis(); linkUp = true; runRequested = false; runInterlockLatch=true; heaterOn = false;
    digitalWrite(relay_pin, LOW);
    sendAck(seq, true);
    flushPendingEvents();
    sendTelemetry();
    displayNeedsUpdate = true;
    return;
  }
  if (haveCommandSeq && (int32_t)(incomingSeq - lastCommandSeq) <= 0) {
    // If ESP rebooted or sequence wrapped by a large jump, resynchronize
    if ((int32_t)(lastCommandSeq - incomingSeq) > 50) {
      lastCommandSeq = incomingSeq;
    } else {
      rejectCommand(seq, "sequence_not_newer", cmd);
      return;
    }
  }
  // An explicit settings save from the web UI overrides any in-progress local
  // encoder edit and discards its queued update.
  if (strcmp(cmd, "SET") == 0) {
    char *t = strtok_r(nullptr, ",", &save);
    char *d = strtok_r(nullptr, ",", &save);
    int newTarget = t ? atoi(t) : -1;
    int newDuration = d ? atoi(d) : -1;
    if (newTarget < min_temp || newTarget > max_temp || newDuration < min_time || newDuration > max_time) {
      rejectCommand(seq, "value_out_of_range", cmd); return;
    }
    lastCommandSeq = incomingSeq; haveCommandSeq = true; lastHeartbeat = millis(); linkUp = true;
    targetC = newTarget; durationS = newDuration;
    encoderEditMode = 0; pendingEncSteps = 0;
    Serial.print(F("[Nano] Accepted web settings seq=")); Serial.print(incomingSeq);
    Serial.print(F(" target=")); Serial.print(targetC); Serial.print(F(" time=")); Serial.println(durationS);
    sendAck(seq, true); flushPendingEvents(); sendTelemetry(); displayNeedsUpdate = true;
    return;
  }
  if (strcmp(cmd, "STATE") != 0) { rejectCommand(seq, "unknown_command", cmd); return; }
  char *t = strtok_r(nullptr, ",", &save);
  char *d = strtok_r(nullptr, ",", &save);
  char *run = strtok_r(nullptr, ",", &save);
  char *count = strtok_r(nullptr, ",", &save);
  char *remaining = strtok_r(nullptr, ",", &save);
  char *overtime = strtok_r(nullptr, ",", &save);
  char *mode = strtok_r(nullptr, ",", &save);
  if (!(t && d && run && count && remaining && overtime && mode)) { rejectCommand(seq, "missing_state_field"); return; }
  int newTarget = atoi(t), newDuration = atoi(d);
  if (newTarget < min_temp || newTarget > max_temp || newDuration < min_time || newDuration > max_time) {
    Serial.print(F("[Nano] Warning: state target/time out of range: target=")); Serial.print(newTarget);
    Serial.print(F(" C time=")); Serial.print(newDuration); Serial.println(F(" s"));
    lastCommandSeq = incomingSeq; haveCommandSeq = true; lastHeartbeat = millis(); linkUp = true;
    sendAck(seq, true); flushPendingEvents(); sendTelemetry();
    return;
  }
  lastCommandSeq = incomingSeq; haveCommandSeq = true; lastHeartbeat = millis(); linkUp = true;
#if WAFFLE_DEBUG
  Serial.print(F("[Nano] Accepted STATE seq=")); Serial.println(incomingSeq);
#endif
  // Only overwrite target/duration from ESP32 when encoder is idle (not while user is editing)
  if (encoderEditMode == 0 && pendingEncSteps == 0) {
    targetC = newTarget; durationS = newDuration;
  }
  bool requested = atoi(run) != 0;
  if (!requested) runInterlockLatch = false;
  runRequested = requested && !runInterlockLatch;
  if (!runRequested) targetReachedBeeped = false;
  displayCount = strtoul(count, nullptr, 10);
  displayRemaining = strtoul(remaining, nullptr, 10);
  displayOvertime = strtoul(overtime, nullptr, 10);
  const char *ipField = strtok_r(nullptr, ",", &save);  // optional: older ESP32 firmware does not send it
  espIpIsAp = ipField && ipField[0] == 'P';  // 'P' = setup network, never a hex digit
  espIp = ipField ? strtoul(ipField + (espIpIsAp ? 1 : 0), nullptr, 16) : 0;
  uint8_t previousDisplayMode = displayMode;
  displayMode = (uint8_t)atoi(mode);
#if WAFFLE_DEBUG_TIMING
  static uint32_t receivedKey = 0;
  const uint32_t key = ((uint32_t)displayMode << 24) | displayRemaining;
  if (key != receivedKey) { receivedKey = key; TIMING("rx-mode", displayMode); TIMING("rx-remaining", displayRemaining); }
#endif
  if (displayMode == 2 && previousDisplayMode != 2) {
    timerBeepActive = true;
    timerBeepOffAt = millis() + WAFFLE_BUZZER_BEEP_MS;
    digitalWrite(buzzer_pin, HIGH);
    Serial.println(F("[Nano] Bake timer elapsed; buzzer ON"));
  }

  // Synchronous response: ACK -> pending events -> IO telemetry
  sendAck(seq, true);
  flushPendingEvents();
  sendTelemetry();
  displayNeedsUpdate = true;
}

static void pollSerial() {
  while (espLink.available()) {
    char c = (char)espLink.read();
    if (c == '\n' || c == '\r') {
      if (rxLen) {
        rxLine[rxLen] = 0;
#if WAFFLE_DEBUG
        Serial.print(F("[Nano RX] ")); Serial.println(rxLine);
#endif
        handleFrame(rxLine);
        rxLen = 0;
      }
    } else if (rxLen < sizeof(rxLine) - 1) {
      rxLine[rxLen++] = c;
      // Auto-flush on *XX — splits concatenated frames that arrive without \n
      if (rxLen >= 3 &&
          rxLine[rxLen - 3] == '*' &&
          isxdigit((unsigned char)rxLine[rxLen - 2]) &&
          isxdigit((unsigned char)rxLine[rxLen - 1])) {
        rxLine[rxLen] = 0;
#if WAFFLE_DEBUG
        Serial.print(F("[Nano RX] ")); Serial.println(rxLine);
#endif
        handleFrame(rxLine);
        rxLen = 0;
      }
    } else {
      Serial.println(F("[Nano RX overflow]"));
      rxLen = 0;
    }
  }
}

static void pollEncoder(uint32_t now) {
  uint8_t next = (digitalRead(encoder_clk_pin) ? 2 : 0) | (digitalRead(encoder_dt_pin) ? 1 : 0);
  encoderSteps += encoderTable[(encoderState << 2) | next];
  encoderState = next;
  if (encoderSteps >= 4) {
    if (encoderEditMode != 0) encoderIdleMs = now;
    if (encoderEditMode == 1) {
      // Edit temperature locally; send delta to ESP32
      targetC = constrain(targetC + 1, min_temp, max_temp);
      pendingEncSteps += 1;
      displayNeedsUpdate = true;
    } else if (encoderEditMode == 2) {
      durationS = constrain(durationS + 1, min_time, max_time);
      pendingEncSteps += 1;
      displayNeedsUpdate = true;
    }
    encoderSteps = 0;
  } else if (encoderSteps <= -4) {
    if (encoderEditMode != 0) encoderIdleMs = now;
    if (encoderEditMode == 1) {
      targetC = constrain(targetC - 1, min_temp, max_temp);
      pendingEncSteps -= 1;
      displayNeedsUpdate = true;
    } else if (encoderEditMode == 2) {
      durationS = constrain(durationS - 1, min_time, max_time);
      pendingEncSteps -= 1;
      displayNeedsUpdate = true;
    }
    encoderSteps = 0;
  }

  bool raw = digitalRead(encoder_sw_pin);
  if (raw != encoderButtonRaw) { encoderButtonRaw = raw; encoderButtonChangedAt = now; }
  if (now - encoderButtonChangedAt >= 50 && raw != encoderButtonStable) {
    encoderButtonStable = raw;
    if (encoderButtonStable == LOW) {
      encoderPressStartedMs = now;
      encoderPressPending = true;
      if (ipScreenActive) {  // a press only closes the IP screen
        ipScreenActive = false;
        encoderPressPending = false;
        displayNeedsUpdate = true;
      }
    } else if (encoderPressPending) {
      encoderPressPending = false;
      if (now - encoderPressStartedMs < kShortPressMaxMs) {
        // Cycle: 0 (idle) -> 1 (temp) -> 2 (time) -> 0 (idle)
        encoderEditMode = (encoderEditMode + 1) % 3;
        encoderIdleMs = now;
        blinkState = true;
        lastBlinkMs = now;
        displayNeedsUpdate = true;
      }
    }
  }

  if (encoderPressPending && encoderButtonStable == LOW && now - encoderPressStartedMs >= kIpHoldMs) {
    encoderPressPending = false;  // the release that follows does nothing
    ipScreenActive = true;
    ipScreenShownMs = now;
    displayNeedsUpdate = true;
  }
  if (ipScreenActive && now - ipScreenShownMs >= kIpScreenMs) {
    ipScreenActive = false;
    displayNeedsUpdate = true;
  }

  // Auto-return to idle after 5 seconds of no button press
  if (encoderEditMode != 0 && now - encoderIdleMs >= WAFFLE_ENCODER_EDIT_TIMEOUT_MS) {
    encoderEditMode = 0;
    displayNeedsUpdate = true;
  }

  // Blink timer: 500 ms period
  if (encoderEditMode != 0 && now - lastBlinkMs >= 500) {
    blinkState = !blinkState;
    lastBlinkMs = now;
    displayNeedsUpdate = true;
  }
}

// OLED graphics. The thermometer, clock and warning glyphs come from the original firmware in
// ../Software; the flame and broken-link bitmaps (XBM) are local.
static const unsigned char flameBits[] PROGMEM = {
  0x40, 0x00, 0x60, 0x00, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x01, 0xf8, 0x05,
  0xfa, 0x0d, 0xfe, 0x07, 0xff, 0x0f, 0xcf, 0x0f, 0x87, 0x0f, 0x07, 0x0f,
  0x07, 0x07, 0x8e, 0x07, 0xfc, 0x03, 0xf8, 0x01
};
static const unsigned char linkBrokenBits[] PROGMEM = {
  0x00, 0x20, 0x04, 0x00, 0x00, 0x40, 0x02, 0x00, 0x00, 0xc0, 0x03, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0x1f, 0xf8, 0x7f,
  0xff, 0x3f, 0xfc, 0xff, 0x03, 0x00, 0x00, 0xc0, 0x03, 0x00, 0x00, 0xc0,
  0x03, 0x00, 0x00, 0xc0, 0x03, 0x00, 0x00, 0xc0, 0x03, 0x00, 0x00, 0xc0,
  0x03, 0x00, 0x00, 0xc0, 0xff, 0x3f, 0xfc, 0xff, 0xfe, 0x1f, 0xf8, 0x7f,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x03, 0x00,
  0x00, 0x40, 0x02, 0x00, 0x00, 0x20, 0x04, 0x00
};

static const uint32_t kConnectingScreenMs = 3000UL;  // after boot, before "ESP32 OFFLINE" may show
static bool warningPhase = true;                     // blinks the sensor warning

static void drawSensorFaultScreen() {
  if (warningPhase) {
    oled.setFont(u8g2_font_streamline_interface_essential_circle_triangle_t);
    oled.drawGlyph(53, 21, 0x33);
  }
  oled.setFont(u8g2_font_7x14B_tr);
  oled.setCursor(25, 36); oled.print(F("TEMP SENSOR"));
  oled.setCursor(22, 49); oled.print(F("DISCONNECTED"));
  oled.setCursor(29, 63); oled.print(F("HEATER OFF"));
}

static void drawLinkLostScreen() {
  oled.drawXBMP(48, 0, 32, 20, linkBrokenBits);
  oled.setFont(u8g2_font_7x14B_tr);
  oled.setCursor(18, 35); oled.print(F("ESP32 OFFLINE"));
  oled.setCursor(29, 49); oled.print(F("HEATER OFF"));
  // The plate may still be hot.
  oled.setFont(u8g2_font_6x10_tr);
  oled.setCursor(25, 61); oled.print(F("Temp: ")); oled.print(temperatureC, 1); oled.print(F(" C"));
}

static void drawConnectingScreen() {
  oled.setFont(u8g2_font_7x14B_tr);
  oled.setCursor(18, 38); oled.print(F("Connecting..."));
}

// Small ring plus "C": the _tr/_tn fonts have no degree sign.
static void drawCelsius(uint8_t x, uint8_t baseline) {
  oled.drawCircle(x + 2, baseline - 8, 2);
  oled.setCursor(x + 7, baseline); oled.print('C');
}

// Every field starts at a fixed column, so nothing moves while a value blinks or changes width.
static void drawMainScreen() {
  oled.setFont(u8g2_font_streamline_weather_t);
  oled.drawGlyph(4, 30, 0x36);   // thermometer
  oled.setFont(u8g2_font_streamline_interface_essential_circle_triangle_t);
  oled.drawGlyph(0, 63, 0x36);   // clock
  if (heaterOn) oled.drawXBMP(114, 24, 12, 16, flameBits);

  // Measured temperature, large and right aligned to x = 88 (digits 13 px, dot 7 px).
  oled.setFont(u8g2_font_helvB18_tn);
  const uint8_t integerDigits = temperatureC >= 99.95f ? 3 : (temperatureC >= 9.95f ? 2 : 1);
  oled.setCursor(88 - (integerDigits * 13 + 20), 20); oled.print(temperatureC, 1);

  oled.setFont(u8g2_font_7x14B_tr);
  drawCelsius(91, 20);

  // Set temperature - blinks when encoderEditMode == 1. Padded to 3 digits.
  oled.setCursor(30, 38); oled.print(F("Set "));
  if (encoderEditMode != 1 || blinkState) {
    if (targetC < 100) oled.print(' ');
    oled.print(targetC);
    drawCelsius(30 + 7 * 7 + 3, 38);
  }

  // Time / countdown. The clock icon is the label. While the time is being edited (encoderEditMode == 2)
  // the blinking set time replaces the countdown or overtime; they return when editing ends.
  oled.setCursor(30, 58);
  const bool editingTime = encoderEditMode == 2;
  if (!editingTime && displayMode == 2) {
    oled.print(F("+ ")); oled.print(displayOvertime); oled.print(F(" s"));
  } else if (!editingTime || blinkState) {
    const uint32_t seconds = (!editingTime && displayMode == 1) ? displayRemaining : (uint32_t)durationS;
    if (seconds < 10) oled.print(' ');
    oled.print(seconds); oled.print(F(" s"));
  }

  // Wafer counter on its own in the bottom right corner; room for "#9999".
  oled.setFont(u8g2_font_6x10_tr);
  oled.setCursor(98, 58); oled.print('#'); oled.print(displayCount);
}

static uint8_t decimalDigits(uint8_t value) { return value >= 100 ? 3 : (value >= 10 ? 2 : 1); }

// Longest address is 15 characters of 7 px = 105 px.
static void drawIpScreen() {
  oled.setFont(u8g2_font_7x14B_tr);
  oled.setCursor(36, 20); oled.print(F("ESP32 IP"));
  if (espIp == 0) {
    oled.setCursor(46, 42); oled.print(F("No IP"));
    return;
  }
  const uint8_t a = espIp >> 24, b = espIp >> 16, c = espIp >> 8, d = espIp;
  const uint8_t length = 3 + decimalDigits(a) + decimalDigits(b) + decimalDigits(c) + decimalDigits(d);
  oled.setCursor((128 - 7 * length) / 2, 42);
  oled.print(a); oled.print('.'); oled.print(b); oled.print('.'); oled.print(c); oled.print('.'); oled.print(d);
  if (espIpIsAp) {
    oled.setFont(u8g2_font_6x10_tr);
    oled.setCursor(22, 60); oled.print(F("Wi-Fi setup AP"));
  }
}

// A sensor fault has priority over a lost link; both already force the heater off in loop().
static void renderDisplay() {
  const bool connecting = !linkUp && !haveCommandSeq && millis() < kConnectingScreenMs;
  oled.firstPage(); do {
    if (faultSensor) drawSensorFaultScreen();
    else if (connecting) drawConnectingScreen();
    else if (!linkUp) drawLinkLostScreen();
    else if (ipScreenActive) drawIpScreen();
    else drawMainScreen();
  } while (oled.nextPage());
}

// Everything renderDisplay() shows. A redraw takes over 100 ms and blocks loop(), so it runs only when this changes.
struct DisplayContent {
  int16_t tempTenths, target, duration;
  uint32_t remaining, overtime, count, ip;
  uint8_t flags, mode, editMode;
};

static DisplayContent currentDisplayContent() {
  DisplayContent c;
  memset(&c, 0, sizeof(c));
  const bool connecting = !linkUp && !haveCommandSeq && millis() < kConnectingScreenMs;
  c.tempTenths = isnan(temperatureC) ? -1 : (int16_t)(temperatureC * 10.0f + 0.5f);
  c.target = targetC; c.duration = durationS;
  c.remaining = displayRemaining; c.overtime = displayOvertime; c.count = displayCount;
  c.mode = displayMode; c.editMode = encoderEditMode;
  c.ip = ipScreenActive ? espIp : 0;
  c.flags = (faultSensor ? 1 : 0) | (linkUp ? 2 : 0) | (connecting ? 4 : 0) | (heaterOn ? 8 : 0)
          | ((encoderEditMode != 0 && blinkState) ? 16 : 0) | ((faultSensor && warningPhase) ? 32 : 0)
          | (ipScreenActive ? 64 : 0) | ((ipScreenActive && espIpIsAp) ? 128 : 0);
  return c;
}

void setup() {
  Serial.begin(115200);
  Serial.println(F("[Nano] Booting I/O and thermostat firmware"));
  Serial.print(F("[Nano] Firmware v")); Serial.print(FIRMWARE_VERSION); Serial.print(' '); Serial.print(FIRMWARE_BUILD_DATE); Serial.print(' '); Serial.println(FIRMWARE_BUILD_TIME);
  pinMode(relay_pin, OUTPUT); pinMode(buzzer_pin, OUTPUT);
  pinMode(led_green_pin, OUTPUT); pinMode(led_red_pin, OUTPUT); pinMode(led_blue_pin, OUTPUT);
  pinMode(encoder_sw_pin, INPUT_PULLUP); pinMode(start_stop_button_pin, INPUT);
  pinMode(encoder_dt_pin, INPUT); pinMode(encoder_clk_pin, INPUT);
  pinMode(reed_contact_pin, INPUT);
  digitalWrite(relay_pin, LOW); digitalWrite(buzzer_pin, LOW);
  if (EEPROM.read(0) >= min_temp && EEPROM.read(0) <= max_temp) targetC=EEPROM.read(0);
  if (EEPROM.read(1) >= min_time && EEPROM.read(1) <= max_time) durationS=EEPROM.read(1);
  Serial.print(F("[Nano] Legacy settings: target=")); Serial.print(targetC);
  Serial.print(F(" C, duration=")); Serial.print(durationS); Serial.println(F(" s"));
  oled.begin();
  oled.setBusClock(400000); // Set U8g2 I2C bus clock to 400kHz
  espLink.begin(bridge::kBaudRate);
  encoderState=(digitalRead(encoder_clk_pin)?2:0)|(digitalRead(encoder_dt_pin)?1:0);
  encoderButtonStable=encoderButtonRaw=digitalRead(encoder_sw_pin);
  buttonStable=buttonRaw=digitalRead(start_stop_button_pin);
  lastHeartbeat=0;
  lastFallbackStatus=millis();lastSample=millis();temperatureC=therm1.analog2temp();faultSensor=isnan(temperatureC)||temperatureC<1.0f||temperatureC>250.0f;displayNeedsUpdate=true;
}

void loop() {
  pollSerial();
  const uint32_t now=millis();
  pollEncoder(now);

  if (timerBeepActive && (int32_t)(now - timerBeepOffAt) >= 0) {
    timerBeepActive = false;
    digitalWrite(buzzer_pin, LOW);
    Serial.println(F("[Nano] Timer buzzer OFF"));
  }

  // The existing PCB uses LOW for the open/reset state and HIGH for closed.
  bool rawClosed = (digitalRead(reed_contact_pin) == HIGH) != (WAFFLE_LID_SENSOR_INVERTED != 0); // see shared_config.h
  if (rawClosed != prevLidClosed && now-lidTransitionAt >= 50) {
    prevLidClosed=rawClosed; lidClosed=rawClosed; lidTransitionAt=now;
    if (!lidClosed) openStartedAt=now;
    else if (openStartedAt) { lidOpenSeconds=(now-openStartedAt)/1000; openStartedAt=0; }
  } else if (rawClosed == prevLidClosed && now-lidTransitionAt >= 50) lidClosed=rawClosed;

#if WAFFLE_DEBUG_TIMING
  static bool loggedLid = false;
  if (lidClosed != loggedLid) { loggedLid = lidClosed; TIMING("lid-edge", lidClosed); }
#endif

  // Report a lid change at once instead of waiting for the next poll. Not while a command is arriving: SoftwareSerial
  // cannot receive while it sends. If this frame gets lost, the reply to the next poll carries the same state.
  if (linkUp && lidClosed != telemetryLid && rxLen == 0 && !espLink.available() && millis() - lastFrameSentMs >= 50) {
    sendTelemetry();
  }

  bool rawButton = digitalRead(start_stop_button_pin);
  if (rawButton != buttonRaw) { buttonRaw=rawButton; buttonChangedAt=now; }
  if (now-buttonChangedAt>=30 && buttonRaw!=buttonStable) {
    buttonStable=rawButton;
    if (buttonStable==LOW) {
      if (runRequested || heaterOn) {
        Serial.println(F("[Nano] Local STOP pressed; relay disabled immediately"));
        runRequested=false; runInterlockLatch=true; heaterOn=false;
        digitalWrite(relay_pin,LOW);
        pendingStop=true;
        sendEvent("STOP"); // Send immediately so ESP reacts at once
      }
      else if (linkUp && now-lastHeartbeat < 2000) {
        Serial.println(F("[Nano] Local START requested"));
        pendingStart=true;
      }
    }
  }

  linkUp = haveCommandSeq && (now - lastHeartbeat < 2000);
  if (!linkUp) {
    runRequested = false;
    runInterlockLatch = true;
    heaterOn = false;
    digitalWrite(relay_pin, LOW);
  }
  if (now-lastSample >= 500) {
    lastSample=now;
    warningPhase = !warningPhase;
    temperatureC=therm1.analog2temp();
    faultSensor = isnan(temperatureC) || temperatureC < 1.0f || temperatureC > 250.0f;
    displayNeedsUpdate = true;
    if (!runRequested) targetReachedBeeped = false;
    else if (!targetReachedBeeped && !faultSensor && temperatureC >= targetC) {
      targetReachedBeeped = true;
      timerBeepActive = true;
      timerBeepOffAt = now + WAFFLE_BUZZER_BEEP_MS;
      digitalWrite(buzzer_pin, HIGH);
      Serial.println(F("[Nano] Target temperature reached; buzzer ON"));
    }
    if (!linkUp || faultSensor || !runRequested) heaterOn=false;
    else if (temperatureC >= targetC + hysteresis) heaterOn=false;
    else if (temperatureC <= targetC - hysteresis) heaterOn=true;
    digitalWrite(relay_pin, heaterOn ? HIGH : LOW);
    digitalWrite(led_red_pin, heaterOn ? HIGH : LOW);
    digitalWrite(led_green_pin, runRequested && !heaterOn ? HIGH : LOW);
    digitalWrite(led_blue_pin, (!linkUp || faultSensor) ? HIGH : (!runRequested ? HIGH : LOW));
  }
  if (!linkLogInitialized || linkUp != lastLoggedLinkUp) {
    Serial.println(linkUp ? F("[Nano] ESP UART link online") : F("[Nano] ESP UART link offline; heater forced OFF"));
    lastLoggedLinkUp=linkUp; linkLogInitialized=true;
  }
  if (!faultLogInitialized || faultSensor != lastLoggedFault) {
    if (faultSensor) {
      Serial.print(F("[Nano] ERROR: thermistor fault (temp=")); Serial.print(temperatureC);
      Serial.print(F(" C, raw ADC=")); Serial.print(analogRead(thermistor_pin)); Serial.println(F(")"));
    } else {
      Serial.print(F("[Nano] Thermistor reading valid: ")); Serial.print(temperatureC); Serial.println(F(" C"));
    }
    lastLoggedFault=faultSensor; faultLogInitialized=true;
  }
  if (heaterOn != lastLoggedHeater) {
    Serial.println(heaterOn ? F("[Nano] Heater relay ON") : F("[Nano] Heater relay OFF"));
    lastLoggedHeater=heaterOn;
  }

  // Fallback telemetry sent only when link is down, to assist resynchronization
  if (!linkUp && now-lastFallbackStatus >= 1000) {
    lastFallbackStatus=now;
    sendTelemetry();
  }

  // Render display during the safe quiet window after serial frame processing
  static DisplayContent drawn;
  static bool drawnOnce = false;
  if (displayNeedsUpdate && now-lastDisplay >= 200) {
    displayNeedsUpdate=false;
    const DisplayContent content = currentDisplayContent();
    if (drawnOnce && memcmp(&content, &drawn, sizeof(content)) == 0) return;  // last statement of loop()
    drawn = content; drawnOnce = true;
    lastDisplay=now;
#if WAFFLE_DEBUG_TIMING
    const uint32_t drawStartMs = millis();
#endif
    renderDisplay();
#if WAFFLE_DEBUG_TIMING
    static uint32_t shownKey = 0;
    const uint32_t key = ((uint32_t)displayMode << 24) | displayRemaining;
    if (key != shownKey) { shownKey = key; TIMING("shown-remaining", displayRemaining); TIMING("draw-ms", millis() - drawStartMs); }
#endif
  }
}
