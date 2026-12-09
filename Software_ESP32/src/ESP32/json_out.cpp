#include "json_out.h"

#include <stdio.h>
#include <string.h>

ChunkedOut &ChunkedOut::raw(const char *s, size_t n) {
  while (n) {
    if (len_ == sizeof(buf_)) flush();
    size_t take = sizeof(buf_) - len_;
    if (take > n) take = n;
    memcpy(buf_ + len_, s, take);
    len_ += take;
    s += take;
    n -= take;
  }
  return *this;
}

ChunkedOut &ChunkedOut::raw(const char *s) { return raw(s, strlen(s)); }

ChunkedOut &ChunkedOut::ch(char c) {
  if (len_ == sizeof(buf_)) flush();
  buf_[len_++] = c;
  return *this;
}

ChunkedOut &ChunkedOut::u32(uint32_t v) {
  char t[12];
  snprintf(t, sizeof(t), "%lu", (unsigned long)v);
  return raw(t);
}

ChunkedOut &ChunkedOut::i32(int32_t v) {
  char t[12];
  snprintf(t, sizeof(t), "%ld", (long)v);
  return raw(t);
}

// String(float, 1) calls dtostrf(value, 3, 1, buffer); doing the same keeps every digit identical.
ChunkedOut &ChunkedOut::f1(float v) {
  char t[48];
  return raw(dtostrf(v, 3, 1, t));
}

ChunkedOut &ChunkedOut::f1OrNull(float v) { return isnan(v) ? raw("null") : f1(v); }

ChunkedOut &ChunkedOut::boolean(bool v) { return raw(v ? "true" : "false"); }

// Same rules as the firmware's jsonEscape(): quote and backslash escaped, CR and LF as \r and \n,
// other control characters dropped, everything else (UTF-8 included) passed through.
ChunkedOut &ChunkedOut::escaped(const char *s, size_t n) {
  ch('"');
  for (size_t i = 0; i < n; i++) {
    const char c = s[i];
    if (c == '"' || c == '\\') { ch('\\'); ch(c); }
    else if (c == '\n') raw("\\n");
    else if (c == '\r') raw("\\r");
    else if ((uint8_t)c >= 0x20) ch(c);
  }
  return ch('"');
}

ChunkedOut &ChunkedOut::str(const char *s) { return escaped(s, strlen(s)); }

ChunkedOut &ChunkedOut::str(const String &s) { return escaped(s.c_str(), s.length()); }

void ChunkedOut::flush() {
  if (!len_) return;
  sink_(buf_, len_);
  len_ = 0;
}
