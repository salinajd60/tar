#pragma once

#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/smash/smash.h"

namespace somnia::history {

struct BloomFilter {
  BloomFilter() = default;
  BloomFilter(const BloomFilter&) = default;
  BloomFilter(BloomFilter&&) = default;
  explicit BloomFilter(std::size_t num_elements, std::size_t bits_per_element);

  BloomFilter& operator=(const BloomFilter&) = default;
  BloomFilter& operator=(BloomFilter&&) = default;

  bool CouldExist(ByteSpanConst key) const;
  void Add(ByteSpanConst key);
  bool IsOptimal() const;
  bool HasAnyKeys() const;
  std::size_t BitSize() const;
  std::size_t NumHashes() const;
  static std::uint64_t DeterministicOptimalNumHashes(std::uint64_t bits_per_value);
  bool operator==(const BloomFilter& other) const;

  auto CollectProperties() const {
    return smash::Properties(num_set, num_hashes, bitfield, hash_index_mixes);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output, "BloomFilter(num_set: {}, num_hashes: {}, bitfield: {}, hash_index_mixes: {})",
        num_set, num_hashes, bitfield, hash_index_mixes);
  }

private:
  // We store a bitfield of the hash of each key % the capacity.
  std::size_t num_set{};
  std::size_t num_hashes{};
  Bitset bitfield;
  std::vector<std::uint64_t> hash_index_mixes;

  std::uint64_t DeterministicHashKey(ByteSpanConst key) const;
  std::uint64_t DeterministicMixHash(std::uint64_t key_hash, std::size_t hash_index) const;
};

}  // namespace somnia::history