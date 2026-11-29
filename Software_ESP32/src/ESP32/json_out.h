#pragma once

#include <Arduino.h>

// Writes a response through a small buffer and hands it on piece by piece (HTTP chunked transfer), so a long
// reply such as three hours of history never has to fit into one heap block. Numbers are formatted exactly
// like Arduino String() formats them, so the output is the same as when the firmware built one big String.
class ChunkedOut {
 public:
  typedef void (*Sink)(const char *data, size_t len);
  explicit ChunkedOut(Sink sink) : sink_(sink), len_(0) {}
  ~ChunkedOut() { flush(); }
  ChunkedOut(const ChunkedOut &) = delete;
  ChunkedOut &operator=(const ChunkedOut &) = delete;

  ChunkedOut &raw(const char *s);
  ChunkedOut &raw(const char *s, size_t n);
  ChunkedOut &ch(char c);
  ChunkedOut &u32(uint32_t v);
  ChunkedOut &i32(int32_t v);
  ChunkedOut &f1(float v);        // one decimal, like String(v, 1)
  ChunkedOut &f1OrNull(float v);  // null for NaN
  ChunkedOut &boolean(bool v);    // true / false
  ChunkedOut &str(const char *s);  // quoted and escaped JSON string
  ChunkedOut &str(const String &s);
  // Hands the buffered bytes to the sink. Never passes zero bytes: an empty chunk ends a chunked response.
  void flush();

 private:
  ChunkedOut &escaped(const char *s, size_t n);
  Sink sink_;
  size_t len_;
  char buf_[512];
};
