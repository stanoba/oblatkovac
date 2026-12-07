#include "nano_link.h"

#include <HardwareSerial.h>
#include <WiFi.h>
#include "bake.h"
#include "net.h"
#include "persist.h"
#include "protocol.h"
#include "settings.h"
#include "stats.h"
#include "timing.h"

using namespace bridge;

float tempC = NAN;
bool lidClosed = false, heaterOn = false, sensorFault = true;
bool nanoUp = false;
uint8_t encoderEditState = 0;
uint32_t lastAckSeq = 0;
bool lastAckOk = false;
uint32_t lidOpenStartMs = 0;

static HardwareSerial nanoLink(1);
static char rxLine[kMaxLineLength];
static uint8_t rxLen = 0;
static uint32_t seq = 0, lastNanoSeq = 0, settingsCommandSeq = 0;
static uint32_t lastControlMs = 0, lastNanoFrameMs = 0, lastHelloMs = 0;
// Set when the Nano should hear about a change before the next 500 ms poll (lid moved, countdown second ticked).
static bool controlDue = false;
static bool encoderTimeMode = false, haveHeaterState = false, previousNanoUp = false;
static bool haveNanoSeq = false, nanoSessionStarted = false, settingsSyncPending = false;
static bool nanoLinkLogInitialized = false, lastLoggedNanoUp = false;

void nanoLinkBegin() { nanoLink.begin(kBaudRate, SERIAL_8N1, kEspRxPin, kEspTxPin); }

void nanoSendNow() { lastControlMs = 0; }

void nanoQueueSettings() { settingsSyncPending = true; }

static void sendFrame(const char *payload) {
  const uint8_t crc = frameCrc(payload, strlen(payload));
  const char h[3] = {hexDigit(crc >> 4), hexDigit(crc & 0x0F), '\0'};
  nanoLink.print(payload);
  nanoLink.print('*');
  nanoLink.println(h);
#if WAFFLE_DEBUG
  Serial.printf("[ESP TX] %s*%s\n", payload, h);
#endif
}

static void parseTelemetry(char *&save) {
  // IO,seq,temp,lidClosed,heater,fault,editMode,lidOpenS,nanoLink,target,duration
  char *t = strtok_r(nullptr, ",", &save);
  char *closed = strtok_r(nullptr, ",", &save);
  char *heat = strtok_r(nullptr, ",", &save);
  char *fault = strtok_r(nullptr, ",", &save);
  char *editMode = strtok_r(nullptr, ",", &save);
  strtok_r(nullptr, ",", &save);  // lid-open seconds: not used, the open time is measured here between transitions
  strtok_r(nullptr, ",", &save);  // the Nano's view of the link: not used
  char *legacyT = strtok_r(nullptr, ",", &save);
  char *legacyD = strtok_r(nullptr, ",", &save);
  const bool wasClosed = lidClosed, wasHeater = heaterOn;
  if (t) {
    const float v = atof(t);
    tempC = (v < 0 || v > 250) ? NAN : v;
  }
  if (closed) lidClosed = (atoi(closed) != 0) != lidSensorInverted;  // the Nano reports the contact as wired
  if (heat) heaterOn = atoi(heat) != 0;
  if (fault) sensorFault = atoi(fault) != 0;
  if (!haveHeaterState) {
    addHeaterEvent(uptimeS(), currentIndicatorState(), true);
    haveHeaterState = true;
  } else if (wasHeater != heaterOn) {
    addHeaterEvent(uptimeS(), currentIndicatorState());
    addActivity(heaterOn ? "heater_on" : "heater_off");
  }
  if (runEnabled && !initialPreheatDone && !isnan(tempC) && tempC >= targetC) {
    initialPreheatDone = true;
    addHeaterEvent(uptimeS(), currentIndicatorState());
    addActivity("temp_reached", (int32_t)lroundf(tempC));
  }
  if (wasClosed && !lidClosed) {
    lidOpenStartMs = millis();
    lidOpenedSinceSample = true;
    openingEvents++;
    addActivity("lid_open");
    if (bakeState == 2) {
      completeBake();
    } else {
      bakeState = 0;
      bakeElapsedS = 0;
      overtimeS = 0;
    }
  }
  if (wasClosed != lidClosed) {
    lastLidActivityMs = millis();
    controlDue = true;
    TIMING("lid-rx", lidClosed);
  }
  if (!wasClosed && lidClosed && lidOpenStartMs) {
    const uint32_t d = (millis() - lidOpenStartMs) / 1000;
    lidOpenDurationSum += d;
    lidOpenDurationN++;
    addActivity("lid_closed", d);
    lidOpenStartMs = 0;
  }
  // The Nano also reports its EEPROM settings; they are imported once when NVS has none.
  if (legacyT && legacyD) {
    const int lt = atoi(legacyT), ld = atoi(legacyD);
    if (lt >= minTempC && lt <= maxTempC && ld >= WAFFLE_MIN_BAKE_TIME_S && ld <= WAFFLE_MAX_BAKE_TIME_S) {
      if (importTargetPending || targetC < minTempC || targetC > maxTempC) {
        targetC = lt;
        prefs.putInt("target", lt);
        importTargetPending = false;
      }
      if (importDurationPending || durationS < WAFFLE_MIN_BAKE_TIME_S || durationS > WAFFLE_MAX_BAKE_TIME_S) {
        durationS = ld;
        prefs.putInt("duration", ld);
        importDurationPending = false;
      }
    }
  }
  if (editMode) {
    encoderEditState = (uint8_t)atoi(editMode);
    encoderTimeMode = encoderEditState == 2;
  }
}

static void parseEvent(char *&save) {
  char *ev = strtok_r(nullptr, ",", &save);
  if (!ev) return;
  if (!strcmp(ev, "START")) {
    if (startRun()) Serial.println(F("[ESP] Local START accepted"));
    else Serial.println(F("[ESP] Local START rejected: Nano offline or sensor fault"));
  } else if (!strcmp(ev, "STOP")) {
    // The Nano sends STOP at once and repeats it with its next reply, in case the first copy was lost.
    clearAutoOffAlarm();
    if (stopRun("run_stopped")) Serial.println(F("[ESP] Local STOP received"));
    else Serial.println(F("[ESP] Local STOP received; already stopped"));
  } else if (!strcmp(ev, "RESETSTATS")) {  // encoder button held for 10 s on the Nano
    statsReset();
    persistCountersNow();
    persistRequest();
    Serial.println(F("[ESP] Statistics reset from the Nano"));
  } else if (!strcmp(ev, "SET")) {
    char *t = strtok_r(nullptr, ",", &save);
    char *d = strtok_r(nullptr, ",", &save);
    const int newTarget = t ? atoi(t) : -1, newDuration = d ? atoi(d) : -1;
    if (!importTargetPending && !importDurationPending && newTarget >= minTempC && newTarget <= maxTempC &&
        newDuration >= WAFFLE_MIN_BAKE_TIME_S && newDuration <= WAFFLE_MAX_BAKE_TIME_S) {
      if (targetC != newTarget) {
        addActivity("target_changed", newTarget);
      }
      if (durationS != newDuration) addActivity("time_changed", newDuration);
      targetC = newTarget;
      durationS = newDuration;
      settingsDirty = true;
      settingsChangedMs = millis();
      Serial.printf("[ESP] Nano settings changed: target=%d C, duration=%d s\n", targetC, durationS);
    }
  } else if (!strcmp(ev, "ENC")) {
    char *deltaText = strtok_r(nullptr, ",", &save);
    const int delta = deltaText ? atoi(deltaText) : 0;
    if (!importTargetPending && !importDurationPending && delta) {
      if (encoderTimeMode) {
        durationS = constrain(durationS + delta, WAFFLE_MIN_BAKE_TIME_S, WAFFLE_MAX_BAKE_TIME_S);
        addActivity("time_changed", durationS);
      } else {
        const int nextTarget = constrain(targetC + delta, minTempC, maxTempC);
        targetC = nextTarget;
        addActivity("target_changed", targetC);
      }
      settingsDirty = true;
      settingsChangedMs = millis();
      Serial.printf("[ESP] Encoder changed setting: target=%d C, duration=%d s\n", targetC, durationS);
    }
  }
}

static void parseNano(char *line) {
  uint8_t calc = 0, got = 0;
  if (checkFrame(line, calc, got) != kFrameOk) {
    Serial.printf("[ESP CRC ERR] %s\n", line);
    return;
  }
  char *save = nullptr;
  char *kind = strtok_r(line, ",", &save);
  char *seqStr = strtok_r(nullptr, ",", &save);
  if (!kind || !seqStr) return;
  if (!strcmp(kind, "ACK")) {
    lastAckSeq = strtoul(seqStr, nullptr, 10);
    char *result = strtok_r(nullptr, ",", &save);
    lastAckOk = result && !strcmp(result, "OK");
    if (!lastAckOk) Serial.printf("[ESP] Nano rejected command sequence %lu\n", (unsigned long)lastAckSeq);
    else lastNanoFrameMs = millis();
    // A SET is done once answered, also when rejected: repeating it would leave the link carrying nothing but SET,
    // and without STATE the Nano drops the link. A rejection means the two firmwares disagree on the limits.
    if (settingsSyncPending && lastAckSeq == settingsCommandSeq) {
      settingsSyncPending = false;
      if (!lastAckOk) {
        Serial.printf("[ESP] Nano rejected the settings (target=%d C, duration=%d s); flash matching firmware to both boards\n",
                      targetC, durationS);
        addActivity("nano_rejected", targetC);
      }
    }
    return;
  }
  if (strcmp(kind, "IO") && strcmp(kind, "EV")) return;
  const uint32_t incomingSeq = strtoul(seqStr, nullptr, 10);
  // Old or repeated frames are dropped; a big step back means the Nano restarted.
  if (haveNanoSeq && (int32_t)(incomingSeq - lastNanoSeq) <= 0 && (int32_t)(lastNanoSeq - incomingSeq) <= 50) return;
  lastNanoSeq = incomingSeq;
  haveNanoSeq = true;
  lastNanoFrameMs = millis();
  if (!strcmp(kind, "IO")) parseTelemetry(save);
  else parseEvent(save);
}

void pollNano() {
  while (nanoLink.available()) {
    const char c = (char)nanoLink.read();
    if (c == '\n' || c == '\r') {
      if (rxLen) {
        rxLine[rxLen] = 0;
#if WAFFLE_DEBUG
        Serial.printf("[ESP RX] %s\n", rxLine);
#endif
        parseNano(rxLine);
        rxLen = 0;
      }
    } else if (rxLen < sizeof(rxLine) - 1) {
      rxLine[rxLen++] = c;
    } else {
      rxLen = 0;
    }
  }
}

static void sendNanoHello() {
  char out[32];
  snprintf(out, sizeof(out), "CMD,%lu,HELLO", (unsigned long)++seq);
  sendFrame(out);
  lastHelloMs = millis();
  nanoSessionStarted = true;
  haveNanoSeq = false;
}

// IP field of STATE: eight hex digits (first octet first), prefixed with 'P' (not a hex digit) for the setup network,
// "0" when there is none.
static void nanoIpField(char *out, size_t size) {
  IPAddress ip;
  const char *prefix = "";
  if (WiFi.status() == WL_CONNECTED) {
    ip = WiFi.localIP();
  } else if (apMode) {
    ip = WiFi.softAPIP();
    prefix = "P";
  } else {
    snprintf(out, size, "0");
    return;
  }
  snprintf(out, size, "%s%02X%02X%02X%02X", prefix, ip[0], ip[1], ip[2], ip[3]);
}

// STATE and SET end with the range of the set temperature (Settings), which the Nano uses for its own checks
// and for the encoder. STATE also carries the auto-off alarm flag and the thermostat's prediction in seconds.
static void sendNanoState() {
  char ipText[12];
  nanoIpField(ipText, sizeof(ipText));
  const uint32_t rem = remainingS();
  const int sT = constrain(targetC, minTempC, maxTempC);
  const int sD = constrain(durationS, WAFFLE_MIN_BAKE_TIME_S, WAFFLE_MAX_BAKE_TIME_S);
  char out[kMaxLineLength];
  snprintf(out, sizeof(out), "CMD,%lu,STATE,%d,%d,%u,%lu,%lu,%lu,%u,%s,%d,%d,%d,%d", (unsigned long)++seq, sT, sD, runEnabled ? 1 : 0,
           (unsigned long)completed, (unsigned long)rem, (unsigned long)overtimeS, (unsigned)bakeState, ipText, minTempC, maxTempC,
           autoOffAlarmActive() ? 1 : 0, predictS);
  sendFrame(out);
}

static void sendNanoSettings() {
  settingsCommandSeq = ++seq;
  const int sT = constrain(targetC, minTempC, maxTempC);
  const int sD = constrain(durationS, WAFFLE_MIN_BAKE_TIME_S, WAFFLE_MAX_BAKE_TIME_S);
  char out[48];
  snprintf(out, sizeof(out), "CMD,%lu,SET,%d,%d,%d,%d", (unsigned long)settingsCommandSeq, sT, sD, minTempC, maxTempC);
  sendFrame(out);
}

void nanoStatusTick(uint32_t now) {
  nanoUp = (lastNanoFrameMs > 0) && (now - lastNanoFrameMs < 2000);
  if (!nanoLinkLogInitialized || nanoUp != lastLoggedNanoUp) {
    Serial.println(nanoUp ? F("[ESP] Nano UART online") : F("[ESP] Nano UART offline; run disabled"));
    lastLoggedNanoUp = nanoUp;
    nanoLinkLogInitialized = true;
  }
  if (!nanoUp && previousNanoUp) {
    abortRunNanoLost();
    nanoSessionStarted = false;
    haveNanoSeq = false;
  }
  previousNanoUp = nanoUp;
}

void nanoControlTick(uint32_t now) {
  static uint32_t lastBakeTick = 0;
  const uint32_t bakeTick = ((uint32_t)bakeState << 24) | bakeElapsedS;
  if (bakeTick != lastBakeTick) {
    lastBakeTick = bakeTick;
    controlDue = true;
  }
  // At least 200 ms between messages, so the Nano has finished replying (its serial port cannot send and receive at once).
  if ((now - lastControlMs >= 500 || (controlDue && nanoUp && now - lastControlMs >= 200)) && !importTargetPending && !importDurationPending) {
    lastControlMs = now;
    controlDue = false;
#if WAFFLE_DEBUG_TIMING
    static uint32_t sentTick = 0;
    if (nanoUp && bakeTick != sentTick) {
      sentTick = bakeTick;
      TIMING("tx-elapsed", bakeElapsedS);
    }
#endif
    if (!nanoUp) {
      heaterOn = false;
      if (!nanoSessionStarted || now - lastHelloMs >= 500) sendNanoHello();
    } else {
      nanoSessionStarted = true;
      if (settingsSyncPending) sendNanoSettings();
      else sendNanoState();
    }
  }
}

void nanoLinkStartControl(uint32_t now) { lastControlMs = now; }
