#pragma once

#include <stdint.h>

// Fixed-size ring buffer for the logs kept in RAM. push() overwrites the oldest entry once the buffer is full;
// index 0 is always the oldest entry and size() - 1 the newest.
template <typename T, uint16_t N>
class Ring {
 public:
  // Returns the slot for a new entry, which the caller fills in.
  T &push() {
    T &slot = items_[head_];
    head_ = (uint16_t)((head_ + 1) % N);
    if (count_ < N) count_++;
    return slot;
  }
  uint16_t size() const { return count_; }
  static constexpr uint16_t capacity() { return N; }
  void clear() { head_ = 0; count_ = 0; }
  T &at(uint16_t i) { return items_[(uint16_t)((head_ + N - count_ + i) % N)]; }
  const T &operator[](uint16_t i) const { return items_[(uint16_t)((head_ + N - count_ + i) % N)]; }

 private:
  T items_[N];
  uint16_t head_ = 0, count_ = 0;
};
