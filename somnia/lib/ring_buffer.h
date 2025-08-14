#pragma once

#include "somnia/smash/smash.h"
#include <cstddef>
#include <vector>

namespace somnia {

// A ring buffer (also called a circular buffer) is a
// fixed-size data structure that operates in a FIFO
// (First-In-First-Out) manner
template <typename T>
struct RingBuffer final {
  static constexpr std::size_t kDefaultCapacity = 1024;

  RingBuffer() : RingBuffer{kDefaultCapacity} {}
  // The buffer will always have one additional element to
  // allow the checks for Full and Empty to be correct.
  RingBuffer(std::size_t capacity) : buffer(capacity + 1) {}
  RingBuffer(const RingBuffer&) = default;
  RingBuffer(RingBuffer&&) = default;

  RingBuffer& operator=(const RingBuffer&) = default;
  RingBuffer& operator=(RingBuffer&&) = default;

  // Pushes an element to the front of the buffer.
  void Push(T t) {
    if (Full()) {
      return;
    }
    buffer[front] = std::move(t);
    front = (front + 1) % buffer.size();
  }

  // Pops an element from the back of the buffer.
  void Pop() {
    if (Empty()) {
      return;
    }
    buffer[back].~T();
    back = (back + 1) % buffer.size();
  }

  // Returns a reference to the element at the front.
  T& PeekFront() {
    if (front == 0) {
      return buffer.back();
    }
    return buffer[front - 1];
  }

  // Returns a reference to the element at the front.
  const T& PeekFront() const {
    if (front == 0) {
      return buffer.back();
    }
    return buffer[front - 1];
  }

  // Returns a reference to the element at the back.
  T& PeekBack() {
    return buffer[back];
  }

  // Returns a reference to the element at the back.
  const T& PeekBack() const {
    return buffer[back];
  }

  // Tests if there are any elements in the buffer.
  bool Empty() const {
    return front == back;
  }

  // Tests if the buffer is at capacity.
  bool Full() const {
    return (front + 1) % buffer.size() == back;
  }

  // Returns the current size of the buffer.
  std::size_t Size() const {
    if (front < back) {
      return (front + buffer.size()) - back;
    }
    return front - back;
  }

  // Returns the capacity of the buffer.
  std::size_t Capacity() const {
    return buffer.size() - 1;
  }

  auto CollectProperties() const {
    return smash::Properties(buffer, front, back);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "RingBuffer(buffer {} front {} back {})", buffer, front, back);
  }

  void Clear() {
    front = {};
    back = {};
  }

private:
  std::vector<T> buffer;
  std::size_t front{};
  std::size_t back{};
};

}  // namespace somnia