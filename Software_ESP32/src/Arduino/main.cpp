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

// Status messages on USB serial (WAFFLE_NANO_LOG in shared_config.h). Switched off, the messages and the
// Serial port drop out of the firmware; the WAFFLE_DEBUG and WAFFLE_DEBUG_TIMING output still uses Serial.
#if WAFFLE_NANO_LOG
static Print &nanoLog = Serial;
#else
struct NullLog {
  template <typename T> void print(const T &) {}
  template <typename T> void print(const T &, int) {}
  template <typename T> void println(const T &) {}
  template <typename T> void println(const T &, int) {}
};
static NullLog nanoLog;
#endif

SoftwareSerial espLink(bridge::kNanoRxPin, bridge::kNanoTxPin);
U8G2_SH1106_128X64_NONAME_1_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, i2c_scl_pin, i2c_sda_pin);
// Sensor 0 corresponds to TEMP_SENSOR_0 (table 80) in Configuration.h and index 0 in heater_ttbl_map
thermistor therm1(thermistor_pin, 0);

static float temperatureC = NAN;
static int targetC = default_temp;
static int durationS = default_time;
// Range of the set temperature, sent by the ESP32 with every STATE and SET (its Settings page). Until the first
// command arrives, the compiled defaults apply.
static int limitMinC = min_temp, limitMaxC = max_temp;
static bool runRequested = false;
static uint8_t predictS = WAFFLE_DEFAULT_PREDICT_S;  // from STATE; no run is possible without one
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
static uint8_t beepCount = 0;         // pulses in the pattern playing, 0 = silent
static uint8_t beepIndex = 0;         // pulse playing or next to play
static uint8_t beepLongMask = 0;      // bit i set: pulse i is long
static bool beepOn = false;
static uint32_t beepToggleAt = 0;
static bool targetReachedBeeped = false;
static bool lastAutoOffAlarm = false;  // the auto-off flag of the last STATE, to beep on its rising edge
static bool linkLostWhileRunning = false;
// Fault alarms, in order of priority: overtemperature, sensor, link lost during a run.
static bool alarmArmed[3] = {true, true, true};
static uint32_t alarmClearSince[3] = {0, 0, 0};
static uint8_t encoderState = 0;
static int8_t encoderSteps = 0;
static bool encoderButtonStable = HIGH;
static bool encoderButtonRaw = HIGH;
static uint32_t encoderButtonChangedAt = 0;
// Encoder button: a short press (acts on release) changes the edit mode, holding it shows the ESP32 IP address.
static const uint16_t kShortPressMaxMs = 1000;
static const uint16_t kIpHoldMs = 3000;
static const uint16_t kResetHoldMs = 10000;  // held this long (the IP screen shows from 3 s on): reset statistics and counters
static const uint16_t kResetWarnMs = 8000;   // from here the display says that the counters are about to be reset
static uint8_t resetScreen = 0;              // 0 none, 1 holding towards the reset, 2 reset done
static uint32_t resetDoneUntilMs = 0;        // 0 = not shown
static bool resetHoldArmed = false;          // the current press may still reach kResetHoldMs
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
static uint8_t encSendTries = 0;
static bool pendingMode = false;
static bool pendingStart = false;
static bool pendingStop = false;
static bool pendingResetStats = false;  // encoder button held for kResetHoldMs

// Temperature in 0.1 C expected predictS seconds from now: the reading plus its trend, where the reading minus its
// slow average is the change over about 32 s. Called once per sample, also without a run, so the average is up to
// date when one starts. A sensor fault restarts the average from the next valid reading.
static int16_t predictTenths() {
  static int32_t sum = 0;  // slow average in 0.1 C, times 2^predict_shift; 0 = not started
  if (faultSensor) { sum = 0; return 0; }
  const int16_t now10 = (int16_t)(temperatureC * 10.0f + 0.5f);
  if (!sum) sum = (int32_t)now10 << predict_shift;
  const int16_t trend = now10 - (int16_t)(sum >> predict_shift);
  sum += trend;
  return now10 + (int16_t)(((int32_t)trend * predictS) >> 5);  // shift: no 32-bit division, the flash is tight
}

static bool validFrame(char *line) {
  uint8_t calc = 0, got = 0;
  switch (bridge::checkFrame(line, calc, got)) {
    case bridge::kFrameOk:
      return true;
    case bridge::kFrameMalformed: {
      const char *star = strrchr(line, '*');
      nanoLog.print(F("[Nano Format ERR] star="));
      nanoLog.println(star ? star : "null");
      return false;
    }
    default:
      nanoLog.print(F("[Nano CRC ERR] calc=0x")); nanoLog.print(calc, HEX);
      nanoLog.print(F(" got=0x")); nanoLog.print(got, HEX);
      nanoLog.print(F(" line=")); nanoLog.println(line);
      return false;
  }
}

static void sendFrame(const char *payload) {
  const uint8_t crc = bridge::frameCrc(payload, strlen(payload));
  espLink.print(payload); espLink.print('*');
  espLink.print(bridge::hexDigit(crc >> 4)); espLink.println(bridge::hexDigit(crc & 0x0F));
  lastFrameSentMs = millis();
}

// Writes one protocol line into a caller's buffer and cuts it off where snprintf() would. snprintf() itself
// would link about 1 KB of vfprintf, which the Nano's flash cannot spare.
class LineWriter {
 public:
  LineWriter(char *buf, uint8_t size) : buf_(buf), size_(size), len_(0) { buf_[0] = '\0'; }
  LineWriter &text(const char *s) {
    while (*s && len_ + 1 < size_) buf_[len_++] = *s++;
    buf_[len_] = '\0';
    return *this;
  }
  LineWriter &ch(char c) { const char s[2] = {c, '\0'}; return text(s); }
  LineWriter &num(long v) { char t[12]; return text(ltoa(v, t, 10)); }
  LineWriter &unum(unsigned long v) { char t[11]; return text(ultoa(v, t, 10)); }

 private:
  char *buf_;
  uint8_t size_, len_;
};

// Buzzer patterns, played from loop() without blocking: `pulses` beeps WAFFLE_BUZZER_GAP_MS apart, short
// (WAFFLE_BUZZER_SHORT_MS) or, where bit i of `longMask` is set, long (WAFFLE_BUZZER_BEEP_MS). A new pattern replaces
// one still playing.
static uint16_t beepPulseMs(uint8_t i) { return (beepLongMask >> i) & 1 ? WAFFLE_BUZZER_BEEP_MS : WAFFLE_BUZZER_SHORT_MS; }

static void startBeep(uint8_t pulses, uint8_t longMask) {
  beepCount = pulses; beepIndex = 0; beepLongMask = longMask; beepOn = true;
  beepToggleAt = millis() + beepPulseMs(0);
  digitalWrite(buzzer_pin, HIGH);
}

static void updateBeep(uint32_t now) {
  if (beepCount == 0 || (int32_t)(now - beepToggleAt) < 0) return;
  if (beepOn) {
    beepOn = false;
    if (++beepIndex >= beepCount) beepCount = 0;
    beepToggleAt = now + WAFFLE_BUZZER_GAP_MS;
  } else {
    beepOn = true;
    beepToggleAt = now + beepPulseMs(beepIndex);
  }
  digitalWrite(buzzer_pin, beepOn ? HIGH : LOW);
}

static void sendEvent(const char *event, const char *value = nullptr) {
  char payload[40];
  LineWriter line(payload, sizeof(payload));
  line.text("EV,").unum(++txSeq).ch(',').text(event);
  if (value) line.ch(',').text(value);
  sendFrame(payload);
}

static void sendAck(const char *seq, bool accepted) {
  char payload[32];
  LineWriter(payload, sizeof(payload)).text("ACK,").text(seq).ch(',').text(accepted ? "OK" : "ERR");
  sendFrame(payload);
}

static void sendTelemetry() {
#if WAFFLE_DEBUG_TIMING
  static bool reportedLid = false;
  if (lidClosed != reportedLid) { reportedLid = lidClosed; TIMING("lid-sent", lidClosed); }
#endif
  char out[bridge::kMaxLineLength];
  // The temperature goes out in tenths with the decimal point written by hand, so no floating-point
  // formatting is needed and the ESP32 parser reads the same "IO" line as before.
  int tempTenths = -10;
  if (!isnan(temperatureC) && !faultSensor) {
    tempTenths = (int)(temperatureC * 10.0f + (temperatureC >= 0.0f ? 0.5f : -0.5f));
  }
  int tempWhole = tempTenths / 10;
  int tempFraction = tempTenths % 10;
  if (tempFraction < 0) tempFraction = -tempFraction;
  // IO,seq,temp,lidClosed,heater,fault,editMode,lidOpenS,link,target,duration
  LineWriter line(out, sizeof(out));
  line.text("IO,").unum(++txSeq)
      .ch(',').num(tempWhole).ch('.').num(tempFraction)
      .ch(',').unum(lidClosed ? 1 : 0)
      .ch(',').unum(heaterOn ? 1 : 0)
      .ch(',').unum(faultSensor ? 1 : 0)
      .ch(',').unum(encoderEditMode)
      .ch(',').unum(lidOpenSeconds)
      .ch(',').unum(linkUp ? 1 : 0)
      .ch(',').num(targetC)
      .ch(',').num(durationS);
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
  if (pendingResetStats) {
    sendEvent("RESETSTATS");
    pendingResetStats = false;
  }
  // pendingMode is now handled locally on Nano (encoder edit mode cycles 0->1->2->0)
  pendingMode = false;
  // Sync the final absolute values so the ESP32 does not have to infer which
  // setting an encoder delta belongs to.
  if (encoderEditMode == 0 && pendingEncSteps != 0) {
    if (encSendTries < 4) {
      char payload[48];
      LineWriter(payload, sizeof(payload)).text("EV,").unum(++txSeq).text(",SET,").num(targetC).ch(',').num(durationS);
      sendFrame(payload);
      encSendTries++;
    } else {
      pendingEncSteps = 0;  // gave up: the ESP32's value wins
    }
  }
  if (pendingEncSteps == 0) encSendTries = 0;
}

static void rejectCommand(const char *seq, const char *reason, const char *command = nullptr) {
  nanoLog.print(F("[Nano] Rejected ESP command seq=")); nanoLog.print(seq);
  nanoLog.print(F(" reason=")); nanoLog.print(reason);
  if (command) { nanoLog.print(F(" command=")); nanoLog.print(command); }
  nanoLog.print(F(" lastSeq=")); nanoLog.print(lastCommandSeq);
  nanoLog.print(F(" target=")); nanoLog.print(targetC);
  nanoLog.print(F(" time=")); nanoLog.println(durationS);
  sendAck(seq, false);
}

// Changes the set temperature. Raising it during a run does not start the preheating again: "ready" and the
// setpoint beep belong to the run, as on the ESP32; the heater simply heats to the new value.
static void setTarget(int newTarget) { targetC = newTarget; }

// Reads the temperature range at the end of STATE and SET. Older ESP32 firmware sends none: the compiled defaults
// apply, so the link keeps working until both boards are updated. False when it is outside the compiled bounds.
static bool parseTempRange(const char *lo, const char *hi, int &minC, int &maxC) {
  if (!lo || !hi) {
    minC = min_temp;
    maxC = max_temp;
    return true;
  }
  minC = atoi(lo);
  maxC = atoi(hi);
  return minC >= temp_floor && maxC <= max_temp && minC < maxC;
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
    nanoLog.print(F("[Nano] Accepted HELLO seq=")); nanoLog.println(incomingSeq);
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
    char *lo = strtok_r(nullptr, ",", &save);
    char *hi = strtok_r(nullptr, ",", &save);
    int newMin = 0, newMax = 0;
    if (!parseTempRange(lo, hi, newMin, newMax)) { rejectCommand(seq, "value_out_of_range", cmd); return; }
    int newTarget = t ? atoi(t) : -1;
    int newDuration = d ? atoi(d) : -1;
    if (newTarget < newMin || newTarget > newMax || newDuration < min_time || newDuration > max_time) {
      rejectCommand(seq, "value_out_of_range", cmd); return;
    }
    lastCommandSeq = incomingSeq; haveCommandSeq = true; lastHeartbeat = millis(); linkUp = true;
    limitMinC = newMin; limitMaxC = newMax;
    setTarget(newTarget); durationS = newDuration;
    encoderEditMode = 0; pendingEncSteps = 0;
    nanoLog.print(F("[Nano] Accepted web settings seq=")); nanoLog.print(incomingSeq);
    nanoLog.print(F(" target=")); nanoLog.print(targetC); nanoLog.print(F(" time=")); nanoLog.println(durationS);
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
  char *ipField = strtok_r(nullptr, ",", &save);  // IP and range are optional: older ESP32 firmware leaves them out
  char *lo = strtok_r(nullptr, ",", &save);
  char *hi = strtok_r(nullptr, ",", &save);
  char *autoOffField = strtok_r(nullptr, ",", &save);  // 1 while the ESP32 signals an auto-off shutdown; optional
  char *predictField = strtok_r(nullptr, ",", &save);  // prediction in seconds; optional
  if (!(t && d && run && count && remaining && overtime && mode)) { rejectCommand(seq, "missing_state_field"); return; }
  int newMin = 0, newMax = 0;
  if (!parseTempRange(lo, hi, newMin, newMax)) { rejectCommand(seq, "value_out_of_range", cmd); return; }
  limitMinC = newMin; limitMaxC = newMax;
  setTarget(constrain(targetC, limitMinC, limitMaxC));  // keeps a value being edited on the encoder inside the range
  int newTarget = atoi(t), newDuration = atoi(d);
  // Out-of-range values are not taken over, but the rest of the state (above all the run request) still is.
  const bool valuesOk = newTarget >= limitMinC && newTarget <= limitMaxC && newDuration >= min_time && newDuration <= max_time;
  if (!valuesOk) {
    nanoLog.print(F("[Nano] Warning: state target/time out of range: target=")); nanoLog.print(newTarget);
    nanoLog.print(F(" C time=")); nanoLog.print(newDuration); nanoLog.println(F(" s"));
  }
  lastCommandSeq = incomingSeq; haveCommandSeq = true; lastHeartbeat = millis(); linkUp = true;
#if WAFFLE_DEBUG
  Serial.print(F("[Nano] Accepted STATE seq=")); Serial.println(incomingSeq);
#endif
  // Only overwrite target/duration from ESP32 when encoder is idle (not while user is editing)
  // A change made on the encoder is sent to the ESP32 again with each state until the state echoes it (a lost
  // frame must not let the ESP32's old value overwrite it).
  if (pendingEncSteps != 0 && encoderEditMode == 0 && newTarget == targetC && newDuration == durationS) { pendingEncSteps = 0; encSendTries = 0; }
  if (valuesOk && encoderEditMode == 0 && pendingEncSteps == 0) {
    setTarget(newTarget); durationS = newDuration;
  }
  bool requested = atoi(run) != 0;
  if (!requested) runInterlockLatch = false;
  runRequested = requested && !runInterlockLatch;
  if (!runRequested) targetReachedBeeped = false;
  displayCount = strtoul(count, nullptr, 10);
  displayRemaining = strtoul(remaining, nullptr, 10);
  displayOvertime = strtoul(overtime, nullptr, 10);
  espIpIsAp = ipField && ipField[0] == 'P';  // 'P' = setup network, never a hex digit
  espIp = ipField ? strtoul(ipField + (espIpIsAp ? 1 : 0), nullptr, 16) : 0;
  uint8_t previousDisplayMode = displayMode;
  displayMode = (uint8_t)atoi(mode);
#if WAFFLE_DEBUG_TIMING
  static uint32_t receivedKey = 0;
  const uint32_t key = ((uint32_t)displayMode << 24) | displayRemaining;
  if (key != receivedKey) { receivedKey = key; TIMING("rx-mode", displayMode); TIMING("rx-remaining", displayRemaining); }
#endif
  const bool autoOffAlarm = autoOffField && atoi(autoOffField) != 0;
  if (autoOffAlarm && !lastAutoOffAlarm) {
    startBeep(3, 0b111);  // emergency shutdown by the auto-off: three long beeps
    nanoLog.println(F("[Nano] Auto-off shutdown; three long beeps"));
  }
  lastAutoOffAlarm = autoOffAlarm;
  const int newPredict = predictField ? atoi(predictField) : WAFFLE_DEFAULT_PREDICT_S;
  predictS = constrain(newPredict, 0, WAFFLE_MAX_PREDICT_S);
  if (displayMode == 2 && previousDisplayMode != 2) {
    startBeep(1, 0b1);
    nanoLog.println(F("[Nano] Bake timer elapsed; long beep"));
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
      nanoLog.println(F("[Nano RX overflow]"));
      rxLen = 0;
    }
  }
}

static void pollEncoder(uint32_t now) {
  uint8_t next = (digitalRead(encoder_clk_pin) ? 2 : 0) | (digitalRead(encoder_dt_pin) ? 1 : 0);
  encoderSteps += encoderTable[(encoderState << 2) | next];
  encoderState = next;
  if (encoderSteps >= 4) {
    if (encoderEditMode != 0) { encoderIdleMs = now; encSendTries = 0; }
    if (encoderEditMode == 1) {
      // Edit temperature locally; send delta to ESP32
      setTarget(constrain(targetC + 1, limitMinC, limitMaxC));
      pendingEncSteps += 1;
      displayNeedsUpdate = true;
    } else if (encoderEditMode == 2) {
      durationS = constrain(durationS + 1, min_time, max_time);
      pendingEncSteps += 1;
      displayNeedsUpdate = true;
    }
    encoderSteps = 0;
  } else if (encoderSteps <= -4) {
    if (encoderEditMode != 0) { encoderIdleMs = now; encSendTries = 0; }
    if (encoderEditMode == 1) {
      targetC = constrain(targetC - 1, limitMinC, limitMaxC);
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
      resetHoldArmed = true;
      if (ipScreenActive) {  // a press only closes the IP screen
        ipScreenActive = false;
        encoderPressPending = false;
        resetHoldArmed = false;
        displayNeedsUpdate = true;
      }
    } else {
      resetHoldArmed = false;
    }
    if (encoderButtonStable == HIGH && encoderPressPending) {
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
  if (resetHoldArmed && encoderButtonStable == LOW && now - encoderPressStartedMs >= kResetHoldMs) {
    resetHoldArmed = false;  // once per press
    if (linkUp) {
      pendingResetStats = true;
      startBeep(3, 0);  // statistics and counters are being reset
      nanoLog.println(F("[Nano] Encoder held 10 s: statistics reset requested"));
    } else {
      startBeep(1, 0b1);  // no link to the ESP32: nothing was reset
    }
    ipScreenActive = false;
    resetDoneUntilMs = (now + 2000UL) | 1;
    displayNeedsUpdate = true;
  }
  {
    uint8_t next = 0;
    if (resetHoldArmed && encoderButtonStable == LOW && now - encoderPressStartedMs >= kResetWarnMs) next = 1;
    else if (resetDoneUntilMs && (int32_t)(now - resetDoneUntilMs) < 0) next = 2;
    else resetDoneUntilMs = 0;
    if (next != resetScreen) { resetScreen = next; displayNeedsUpdate = true; }
  }
  // While the button is still held the IP screen stays: it disappears only at the reset (10 s) or on release plus 5 s.
  if (ipScreenActive && now - ipScreenShownMs >= kIpScreenMs && !(resetHoldArmed && encoderButtonStable == LOW)) {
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

// OLED graphics (XBM). The thermometer, clock and warning icons are the glyphs the original firmware in
// ../Software draws from two U8g2 icon fonts, copied pixel for pixel: u8g2_font_streamline_weather_t 0x36 and
// u8g2_font_streamline_interface_essential_circle_triangle_t 0x36 and 0x33. Storing only these three saves
// about 1.3 KB of flash over linking both fonts. Like a font glyph, drawXBMP() also clears the unset pixels
// of its box, so the screen looks exactly as before. The flame and broken-link bitmaps are local.
static const unsigned char thermometerBits[] PROGMEM = {  // 14 x 21
  0x18, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x3c, 0x24, 0x00, 0x24, 0x00,
  0x24, 0x00, 0x24, 0x3c, 0x24, 0x00, 0x24, 0x00, 0x3c, 0x00, 0x3c, 0x3c,
  0x3c, 0x00, 0x3c, 0x00, 0x7e, 0x00, 0xdf, 0x00, 0xbf, 0x00, 0xbf, 0x00,
  0xff, 0x00, 0x7e, 0x00, 0x3c, 0x00
};
static const unsigned char clockBits[] PROGMEM = {  // 21 x 21
  0x00, 0x1f, 0x00, 0xc0, 0x60, 0x00, 0x30, 0x80, 0x01, 0x08, 0x04, 0x02,
  0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x02, 0x04, 0x08, 0x02, 0x04, 0x08,
  0x01, 0x04, 0x10, 0x01, 0x0e, 0x10, 0x01, 0xff, 0x10, 0x01, 0x0e, 0x10,
  0x01, 0x04, 0x10, 0x02, 0x00, 0x08, 0x02, 0x00, 0x08, 0x04, 0x00, 0x04,
  0x04, 0x00, 0x04, 0x08, 0x00, 0x02, 0x30, 0x80, 0x01, 0xc0, 0x60, 0x00,
  0x00, 0x1f, 0x00
};
static const unsigned char warningBits[] PROGMEM = {  // 21 x 21
  0x00, 0x04, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x11, 0x00, 0x00, 0x11, 0x00,
  0x80, 0x20, 0x00, 0x80, 0x20, 0x00, 0x40, 0x4e, 0x00, 0x40, 0x5b, 0x00,
  0x20, 0x97, 0x00, 0x20, 0x97, 0x00, 0x10, 0x1f, 0x01, 0x10, 0x0e, 0x01,
  0x08, 0x0e, 0x02, 0x08, 0x00, 0x02, 0x04, 0x0e, 0x04, 0x04, 0x1f, 0x04,
  0x02, 0x1f, 0x08, 0x02, 0x1f, 0x08, 0x01, 0x0e, 0x10, 0x01, 0x00, 0x10,
  0xfe, 0xff, 0x0f
};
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
  if (warningPhase) oled.drawXBMP(53, 0, 21, 21, warningBits);  // formerly glyph 0x33 with its baseline at (53, 21)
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
  oled.drawXBMP(7, 9, 14, 21, thermometerBits);  // formerly glyph 0x36 with its baseline at (4, 30)
  oled.drawXBMP(0, 42, 21, 21, clockBits);       // formerly glyph 0x36 with its baseline at (0, 63)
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
// From 8 s of holding the encoder button until the reset at 10 s, then for 2 s after it.
static void drawResetScreen() {
  oled.setFont(u8g2_font_7x14B_tr);
  if (resetScreen == 1) {
    oled.setCursor(15, 26); oled.print(F("Reset counters"));
    oled.setFont(u8g2_font_6x10_tr);
    oled.setCursor(25, 48); oled.print(F("keep holding..."));
  } else {
    oled.setCursor(36, 26); oled.print(F("Counters"));
    oled.setCursor(43, 46); oled.print(F("reset OK"));
  }
}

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
    else if (resetScreen) drawResetScreen();
    else if (ipScreenActive) drawIpScreen();
    else drawMainScreen();
  } while (oled.nextPage());
}

// Everything renderDisplay() shows. A redraw takes over 100 ms and blocks loop(), so it runs only when this changes.
struct DisplayContent {
  int16_t tempTenths, target, duration;
  uint32_t remaining, overtime, count, ip;
  uint8_t flags, mode, editMode, resetScreen;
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
  c.resetScreen = resetScreen;
  c.flags = (faultSensor ? 1 : 0) | (linkUp ? 2 : 0) | (connecting ? 4 : 0) | (heaterOn ? 8 : 0)
          | ((encoderEditMode != 0 && blinkState) ? 16 : 0) | ((faultSensor && warningPhase) ? 32 : 0)
          | (ipScreenActive ? 64 : 0) | ((ipScreenActive && espIpIsAp) ? 128 : 0);
  return c;
}

// RGB LED (red D13, green D9, blue D8): the machine state, in the colours of the ESP32 SuperMini Plus.
// The first matching row wins; the order follows the OLED screens:
//   sensor fault                                      red, blinking every 250 ms
//   first 3 s after power-on, no ESP32 command yet    blue, blinking every 250 ms (OLED: "Connecting...")
//   no ESP32 link                                     red, blinking every 250 ms
//   run: overtime, the wafer is done                  green, blinking every 500 ms
//   run: baking (countdown)                           yellow
//   run: setpoint reached (the buzzer has beeped)     green
//   run: heating up                                   red
//   no run, the ESP32 only on its setup network       purple, blinking every 500 ms
//   no run, the ESP32 without an address              blue, blinking every 250 ms
//   no run                                            blue
// D13 and D8 have no PWM, so red and blue are either on or off. Green (D9) is turned down for yellow,
// which otherwise looks green; see led_yellow_green in config.h.
enum StatusLedColor : uint8_t { kLedOff, kLedRed, kLedGreen, kLedBlue, kLedYellow, kLedPurple, kLedWhite };

struct StatusLedInputs {
  bool sensorFault, bootConnecting, linkUp, run, preheated, setupNetwork, noAddress, autoOffAlarm;
  uint8_t bakeMode;  // from STATE: 0 idle, 1 countdown, 2 overtime
};

static uint8_t statusLedColor(const StatusLedInputs &in, uint32_t now) {
  uint8_t color;
  uint16_t blinkMs = 0;
  if (in.sensorFault) { color = kLedRed; blinkMs = 250; }
  else if (in.bootConnecting) { color = kLedBlue; blinkMs = 250; }
  else if (!in.linkUp) { color = kLedRed; blinkMs = 250; }
  else if (in.autoOffAlarm) { color = kLedWhite; blinkMs = 125; }  // emergency shutdown by the auto-off
  else if (in.run) {
    if (in.bakeMode == 2) { color = kLedGreen; blinkMs = 500; }
    else if (in.bakeMode == 1) color = kLedYellow;
    else color = in.preheated ? kLedGreen : kLedRed;
  }
  else if (in.setupNetwork) { color = kLedPurple; blinkMs = 500; }
  else if (in.noAddress) { color = kLedBlue; blinkMs = 250; }
  else color = kLedBlue;
  return (blinkMs && (now / blinkMs) % 2) ? (uint8_t)kLedOff : color;
}

// Writes the pins only when the colour changes.
static void writeStatusLed(uint8_t color) {
  static uint8_t shown = 0xFF;  // nothing written yet
  if (color == shown) return;
  shown = color;
  digitalWrite(led_red_pin, (color == kLedRed || color == kLedYellow || color == kLedPurple || color == kLedWhite) ? HIGH : LOW);
  digitalWrite(led_blue_pin, (color == kLedBlue || color == kLedPurple || color == kLedWhite) ? HIGH : LOW);
  analogWrite(led_green_pin, (color == kLedGreen || color == kLedWhite) ? 255 : (color == kLedYellow ? led_yellow_green : 0));
}

static void updateStatusLed(uint32_t now) {
  StatusLedInputs in;
  in.sensorFault = faultSensor;
  in.bootConnecting = !linkUp && !haveCommandSeq && now < kConnectingScreenMs;
  in.linkUp = linkUp;
  in.run = runRequested;
  in.preheated = targetReachedBeeped;
  in.setupNetwork = espIpIsAp;
  in.noAddress = espIp == 0;
  in.autoOffAlarm = lastAutoOffAlarm;
  in.bakeMode = displayMode;
  writeStatusLed(statusLedColor(in, now));
}

void setup() {
#if WAFFLE_NANO_LOG || WAFFLE_DEBUG || WAFFLE_DEBUG_TIMING
  Serial.begin(115200);
#endif
  nanoLog.println(F("[Nano] Booting I/O and thermostat firmware"));
  nanoLog.print(F("[Nano] Firmware v")); nanoLog.print(FIRMWARE_VERSION); nanoLog.print(' '); nanoLog.print(FIRMWARE_BUILD_DATE); nanoLog.print(' '); nanoLog.println(FIRMWARE_BUILD_TIME);
  pinMode(relay_pin, OUTPUT); pinMode(buzzer_pin, OUTPUT);
  pinMode(led_green_pin, OUTPUT); pinMode(led_red_pin, OUTPUT); pinMode(led_blue_pin, OUTPUT);
  pinMode(encoder_sw_pin, INPUT_PULLUP); pinMode(start_stop_button_pin, INPUT);
  pinMode(encoder_dt_pin, INPUT); pinMode(encoder_clk_pin, INPUT);
  pinMode(reed_contact_pin, INPUT);
  digitalWrite(relay_pin, LOW); digitalWrite(buzzer_pin, LOW);
  // Widest range here: the ESP32 imports the value only if it fits the range set on its Settings page.
  if (EEPROM.read(0) >= temp_floor && EEPROM.read(0) <= max_temp) targetC=EEPROM.read(0);
  if (EEPROM.read(1) >= min_time && EEPROM.read(1) <= max_time) durationS=EEPROM.read(1);
  nanoLog.print(F("[Nano] Legacy settings: target=")); nanoLog.print(targetC);
  nanoLog.print(F(" C, duration=")); nanoLog.print(durationS); nanoLog.println(F(" s"));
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

  updateBeep(now);

  // HIGH means the lid is closed (original PCB). For the other wiring the ESP32 turns the reported state round
  // ("Lid sensor inverted" on its Settings page); the Nano itself only passes the contact on.
  bool rawClosed = digitalRead(reed_contact_pin) == HIGH;
  // Debounce: the contact must read the same for WAFFLE_LID_DEBOUNCE_MS before the lid counts as opened or closed,
  // so a flickering contact is one opening, not a burst of them.
  static bool lidRawLast = false, lidSeen = false;
  if (!lidSeen) { lidSeen = true; lidRawLast = prevLidClosed = lidClosed = rawClosed; lidTransitionAt = now; }
  if (rawClosed != lidRawLast) { lidRawLast = rawClosed; lidTransitionAt = now; }
  if (rawClosed != prevLidClosed && now-lidTransitionAt >= WAFFLE_LID_DEBOUNCE_MS) {
    prevLidClosed=rawClosed; lidClosed=rawClosed;
    if (!lidClosed) openStartedAt=now;
    else if (openStartedAt) { lidOpenSeconds=(now-openStartedAt)/1000; openStartedAt=0; }
  }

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
        nanoLog.println(F("[Nano] Local STOP pressed; relay disabled immediately"));
        runRequested=false; runInterlockLatch=true; heaterOn=false;
        digitalWrite(relay_pin,LOW);
        pendingStop=true;
        sendEvent("STOP"); // Send immediately so ESP reacts at once
      }
      else if (linkUp && now-lastHeartbeat < 2000) {
        nanoLog.println(F("[Nano] Local START requested"));
        pendingStart=true;
      }
    }
  }

  linkUp = haveCommandSeq && (now - lastHeartbeat < 2000);
  if (!linkUp) {
    if (runRequested) linkLostWhileRunning = true;  // the heater stops unexpectedly: alarm (not when idle, e.g. an ESP32 update)
    runRequested = false;
    runInterlockLatch = true;
    heaterOn = false;
    digitalWrite(relay_pin, LOW);
  } else linkLostWhileRunning = false;
  if (now-lastSample >= 500) {
    lastSample=now;
    warningPhase = !warningPhase;
    temperatureC=therm1.analog2temp();
    faultSensor = isnan(temperatureC) || temperatureC < 1.0f || temperatureC > 250.0f;
    displayNeedsUpdate = true;
    if (!runRequested) targetReachedBeeped = false;
    else if (!targetReachedBeeped && !faultSensor && temperatureC >= targetC) {
      targetReachedBeeped = true;
      startBeep(2, 0);
      nanoLog.println(F("[Nano] Target temperature reached; two short beeps"));
    }
    // Fault alarms, each once when its fault appears, not repeated while it lasts; each rearms only after
    // WAFFLE_BUZZER_ALARM_REARM_MS without that fault. Overtemperature (a valid reading at the critical temperature,
    // Settings maximum + 10 C as the ESP32's stop; here also without a run, e.g. a stuck relay): five short beeps.
    // Sensor fault (e.g. the thermometer unplugged): four short. Link to the ESP32 lost during a run: two short and a
    // long one. A pattern starts only when the buzzer is silent, so two faults at once play one after the other,
    // the more serious first.
    const bool active[3] = {!faultSensor && temperatureC >= limitMaxC + 10, faultSensor, linkLostWhileRunning};
    for (uint8_t i = 0; i < 3; i++) {
      if (active[i]) {
        if (alarmArmed[i] && beepCount == 0) {
          alarmArmed[i] = false;
          static const uint8_t pulses[3] = {5, 4, 3}, longMask[3] = {0, 0, 0b100};
          startBeep(pulses[i], longMask[i]);
          nanoLog.print(F("[Nano] Fault alarm ")); nanoLog.println(i);
        }
        alarmClearSince[i] = now;
      } else if (!alarmArmed[i] && now - alarmClearSince[i] >= WAFFLE_BUZZER_ALARM_REARM_MS) {
        alarmArmed[i] = true;
      }
    }
    const int16_t predicted = predictTenths();
    const int16_t band = (int16_t)(hysteresis * 10);
    if (!linkUp || faultSensor || !runRequested || temperatureC >= limitMaxC + 10) heaterOn=false;  // the last one: independent of the target
    else if (predicted >= targetC * 10 + band || temperatureC >= targetC + predict_max_over) heaterOn=false;
    else if (predicted <= targetC * 10 - band) heaterOn=true;
    digitalWrite(relay_pin, heaterOn ? HIGH : LOW);
  }
  updateStatusLed(now);
  if (!linkLogInitialized || linkUp != lastLoggedLinkUp) {
    nanoLog.println(linkUp ? F("[Nano] ESP UART link online") : F("[Nano] ESP UART link offline; heater forced OFF"));
    lastLoggedLinkUp=linkUp; linkLogInitialized=true;
  }
  if (!faultLogInitialized || faultSensor != lastLoggedFault) {
    if (faultSensor) {
      nanoLog.print(F("[Nano] ERROR: thermistor fault (temp=")); nanoLog.print(temperatureC);
      nanoLog.print(F(" C, raw ADC=")); nanoLog.print(analogRead(thermistor_pin)); nanoLog.println(F(")"));
    } else {
      nanoLog.print(F("[Nano] Thermistor reading valid: ")); nanoLog.print(temperatureC); nanoLog.println(F(" C"));
    }
    lastLoggedFault=faultSensor; faultLogInitialized=true;
  }
  if (heaterOn != lastLoggedHeater) {
    nanoLog.println(heaterOn ? F("[Nano] Heater relay ON") : F("[Nano] Heater relay OFF"));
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
