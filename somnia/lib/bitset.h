#pragma once

#include "somnia/lib/common.h"
#include <atomic>
#include <memory>
#include <vector>

namespace somnia {

struct Bitset {
public:
  static constexpr auto kBitsPerCell = sizeof(std::uint64_t) * 8;

  Bitset() : Bitset(0) {}

  explicit Bitset(std::size_t capacity) {
    ResizeUninitialised(capacity);
    Clear();
  }

  static std::size_t NumCellsForCapacity(std::size_t capacity) {
    return (capacity + kBitsPerCell - 1) / kBitsPerCell;
  }

  // All data will be uninitialised after this call.
  void ResizeUninitialised(std::size_t new_capacity) {
    capacity = new_capacity;
    num_cells = NumCellsForCapacity(capacity);
    if (UNLIKELY(data.size() < num_cells)) {
      data.resize(num_cells);
    }
    // We must set the final cell to zero, so that the `ForEachTrue` does not go past the actual
    // capacity.
    if (num_cells > 0) {
      data[num_cells - 1] = 0;
    }
  }

  void Clear() {
    for (std::size_t i = 0; i < num_cells; i++) {
      data[i] = 0;
    }
  }

  std::size_t GetNumElements() const {
    return capacity;
  }

  std::size_t GetNumCells() const {
    return num_cells;
  }

  Span<const std::uint64_t> GetCellData() const {
    return {data.data(), num_cells};
  }

  Span<std::uint64_t> GetCellData() {
    return {data.data(), num_cells};
  }

  std::size_t GetNumSetSlow() const {
    std::size_t count = 0;
    ForEachTrue([&](std::size_t) { count++; });
    return count;
  }

  void Set(std::size_t index, bool value) {
    RELEASE_ASSERT(index < capacity);
    std::size_t cell_index = index / kBitsPerCell;
    auto cell_offset = static_cast<std::uint64_t>(index % kBitsPerCell);
    auto mask_in_cell = std::uint64_t(1) << cell_offset;
    uint64_t& cell = data[cell_index];
    if (value) {
      cell = cell | mask_in_cell;
    } else {
      cell = cell & ~mask_in_cell;
    }
  }

  bool IsSet(std::size_t index) const {
    DEBUG_ASSERT(index < capacity);
    std::size_t cell_index = index / kBitsPerCell;
    auto cell_offset = static_cast<std::uint64_t>(index % kBitsPerCell);

    std::uint64_t cell_value = data[cell_index];
    return ((cell_value >> cell_offset) & std::uint64_t(1)) == std::uint64_t(1);
  }

  template <typename F>
  void ForEachTrue(F&& functor) const {
    for (std::size_t cell_index = 0; cell_index < num_cells; cell_index++) {
      std::uint64_t cell_value = data[cell_index];
      ProcessCell(functor, cell_index, cell_value);
    }
  }

  bool operator==(const Bitset& other) const {
    return capacity == other.capacity && data == other.data;
  }

  // Bitwise AND operator. Returns the minimum length Bitset between the two inputs.
  Bitset operator&(const Bitset& other) const {
    Bitset result(std::min(this->GetNumElements(), other.GetNumElements()));
    std::transform(this->data.begin(), this->data.begin() + result.data.size(), other.data.begin(),
                   result.data.begin(), std::bit_and<std::uint64_t>());
    return result;
  }

  // Bitwise OR operator. Returns the minimum length Bitset between the two inputs.
  Bitset operator|(const Bitset& other) const {
    Bitset result(std::min(this->GetNumElements(), other.GetNumElements()));
    std::transform(this->data.begin(), this->data.begin() + result.data.size(), other.data.begin(),
                   result.data.begin(), std::bit_or<std::uint64_t>());
    return result;
  }

  // Bitwise NOT operator.
  Bitset operator~() const {
    Bitset result(this->GetNumElements());
    std::transform(this->data.begin(), this->data.begin() + result.data.size(), result.data.begin(),
                   std::bit_not<std::uint64_t>());
    return result;
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "Bitset(capacity: {}, num_cells: {}, data: {})", capacity,
                          num_cells, data);
  }

private:
  friend struct BitsetThreadSafeWrapper;

  std::size_t capacity = 0;
  std::size_t num_cells = 0;
  std::vector<std::uint64_t> data;

  template <typename F>
  void ProcessCell(const F& functor, size_t cell_index, uint64_t cell_value) const {
    static_assert(std::is_invocable_r_v<void, F, std::size_t>);
    while (cell_value != 0) {
      uint64_t t = KeepLeastSignificantBit(cell_value);
      auto trailing_zeroes = NumTrailingZeros(cell_value);
      std::size_t index = (Bitset::kBitsPerCell * cell_index) + trailing_zeroes;
      functor(index);
      cell_value ^= t;
    }
  }
};

struct BitsetThreadSafeWrapper {
public:
  BitsetThreadSafeWrapper(Bitset& bitset) : bitset{bitset} {}

  // This can be called in parallel to other calls to `Set`, but not in parallel to any methods on
  // the underlying bitset.
  void Set(std::size_t index, bool value) {
    // Load the cell reference that we are changing.
    RELEASE_ASSERT(index < bitset.capacity);
    std::size_t cell_index = index / Bitset::kBitsPerCell;
    auto cell_offset = static_cast<std::uint64_t>(index % Bitset::kBitsPerCell);
    auto mask_in_cell = std::uint64_t(1) << cell_offset;

    // Load the value into an atomic_ref, so that we can atomically modify it.
    std::atomic_ref<uint64_t> cell{bitset.data[cell_index]};

    // Then modify the cell atomically.
    if (value) {
      ALLOW_UNUSED(cell.fetch_or(mask_in_cell));
    } else {
      ALLOW_UNUSED(cell.fetch_and(~mask_in_cell));
    }
  }

private:
  Bitset& bitset;
};

}  // namespace somnia
