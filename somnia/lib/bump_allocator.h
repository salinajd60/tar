#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"

namespace somnia {

struct BumpAllocator {
  ByteSpan Allocate(std::size_t num_bytes) {
    if (num_bytes_allocated + num_bytes <= buffer.size()) {
      // This fits inside our bump allocation.
      std::size_t pointer = num_bytes_allocated;
      num_bytes_allocated += num_bytes;
      return ByteSpan(&buffer[pointer], num_bytes);
    } else {
      // This doesn't fit inside our bump allocator. Allocate on the overflow.
      std::uint8_t* buffer = new std::uint8_t[num_bytes];

      // Store in our overflow buffer.
      overflows.emplace_back(num_bytes, buffer);

      return ByteSpan(buffer, num_bytes);
    }
  }

  template <std::size_t Alignment>
  ByteSpan AllocateAligned(std::size_t num_bytes) {
    ByteSpan non_aligned = Allocate(num_bytes + Alignment);

    // Round up to the nearest alignment.
    std::uintptr_t pointer = reinterpret_cast<std::uintptr_t>(non_aligned.data());
    pointer = Alignment * ((pointer + Alignment - 1) / Alignment);

    return ByteSpan(reinterpret_cast<std::uint8_t*>(pointer), num_bytes);
  }

  template <typename T, typename... Args>
  T* EmplaceType(Args... args) {
    ByteSpan data = AllocateAligned<alignof(T)>(sizeof(T));
    return new (data.data()) T{std::forward<Args>(args)...};
  }

  void FreeAll() {
    if (!overflows.empty()) {
      // The bump allocator overflowed, as we did not have enough bytes in our single buffer.
      // Increase the size of our single buffer, to allow for this amount in the future.
      for (const auto& [size, _] : overflows) {
        num_bytes_allocated += size;
      }
      buffer.resize(num_bytes_allocated);

      // Then clear the overflows.
      overflows.clear();
      overflows.shrink_to_fit();
    }

    num_bytes_allocated = 0;
  }

private:
  std::vector<std::uint8_t> buffer;
  std::size_t num_bytes_allocated = 0;
  std::vector<std::pair<std::size_t, std::unique_ptr<std::uint8_t[]>>> overflows;
};

}  // namespace somnia