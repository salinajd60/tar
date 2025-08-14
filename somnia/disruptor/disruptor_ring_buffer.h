#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/mmap_buffer.h"

namespace somnia::disruptor {

inline std::size_t GetDisruptorRingBufferPageSize() {
  return GetMMAPBufferPageSize();
}

void* AllocateRingBufferMemory(std::size_t capacity_bytes, int& output_fd);
void FreeRingBufferMemory(void* pointer, std::size_t capacity_bytes, int fd);

// This is the storage ring buffer for a disruptor. We mmap the same physical memory to adjacent
// virtual memory blocks, so that we can return arbitrary sized spans into this ring buffer even if
// the span covers a wrap around.
template <typename T>
struct DisruptorRingBuffer {
  DisruptorRingBuffer(std::size_t capacity) : capacity{capacity} {
    RELEASE_ASSERT(IsPowerOfTwo(capacity));
    RELEASE_ASSERT((capacity * sizeof(T)) % GetDisruptorRingBufferPageSize() == 0);
    capacity_mask = capacity - 1;

    // Allocate the ring buffer memory, which handles the wrap around automatically.
    data_pointer =
        static_cast<T*>(AllocateRingBufferMemory(capacity * sizeof(T), data_file_descriptor));
    RELEASE_ASSERT(data_pointer != nullptr);

    // Then default construct each element in the ring buffer.
    for (std::size_t i = 0; i < capacity; i++) {
      new (data_pointer + i) T;
    }
  }

  ~DisruptorRingBuffer() {
    // Destroy all elements in the ring buffer.
    for (std::size_t i = 0; i < capacity; i++) {
      data_pointer[i].~T();
    }

    // Free the ring buffer memory.
    FreeRingBufferMemory(data_pointer, capacity * sizeof(T), data_file_descriptor);
  }

  NON_COPYABLE_OR_MOVABLE(DisruptorRingBuffer);

  std::uint64_t GetCapacity() const {
    return capacity;
  }

  T& operator[](std::uint64_t index) {
    return data_pointer[index & capacity_mask];
  }

  Span<T> GetRange(std::uint64_t index, std::uint64_t count) {
    DEBUG_ASSERT(count <= capacity);
    return Span<T>(&data_pointer[index & capacity_mask], count);
  }

private:
  std::uint64_t capacity;
  std::uint64_t capacity_mask;
  int data_file_descriptor;
  T* data_pointer;
};

}  // namespace somnia::disruptor