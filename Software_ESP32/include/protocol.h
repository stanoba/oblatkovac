#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace bridge {

constexpr uint32_t kBaudRate = 9600;

// Selected UART pins on the ESP32-C3 Super Mini.
constexpr uint8_t kEspRxPin = 1;
constexpr uint8_t kEspTxPin = 3;

// UART pins on the Arduino Nano, connected through the level shifter.
constexpr uint8_t kNanoRxPin = 11;
constexpr uint8_t kNanoTxPin = 12;

constexpr uint8_t kMaxLineLength = 96;

// Every line on the link is "<payload>*<CRC-8 of the payload as two upper-case hex digits>\r\n".
inline uint8_t frameCrc(const char *s, size_t n) {
  uint8_t c = 0;
  while (n--) {
    c ^= (uint8_t)*s++;
    for (uint8_t b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
  }
  return c;
}

inline char hexDigit(uint8_t v) { return v < 10 ? (char)('0' + v) : (char)('A' + v - 10); }

enum FrameStatus : uint8_t { kFrameOk, kFrameMalformed, kFrameBadCrc };

// Checks one received line. On success the '*' becomes '\0', so the line holds just the payload.
// calc and got receive the computed and the received checksum once the line has a checksum field.
inline FrameStatus checkFrame(char *line, uint8_t &calc, uint8_t &got) {
  char *star = strrchr(line, '*');
  if (!star || strlen(star) != 3) return kFrameMalformed;
  got = (uint8_t)strtoul(star + 1, nullptr, 16);
  calc = frameCrc(line, star - line);
  if (calc != got) return kFrameBadCrc;
  *star = '\0';
  return kFrameOk;
}

}  // namespace bridge
