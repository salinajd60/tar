#pragma once

#include "somnia/ice/common.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"

namespace somnia::ice::internal {

// This is a fully deterministic bloom filter. Given the same inputs it will return the exact same
// answers to `CouldExist` on all machines. Use the `BloomFilterThreadSafeWrapper` to build the
// bloom filter.
struct BloomFilter {
  explicit BloomFilter(std::size_t num_elements, std::size_t bits_per_element,
                       IceLocalSalt hash_salt)
  : num_hashes{DeterministicOptimalNumHashes(bits_per_element)}
  , bitfield{num_elements * bits_per_element}
  , hash_salt{hash_salt} {
    DEBUG_ASSERT(num_hashes > 0);

    hash_index_mixes.resize(num_hashes);
    for (std::uint64_t hash_index = 0; hash_index < num_hashes; hash_index++) {
      hash_index_mixes[hash_index] = DeterministicHashKey(StaticTypeToByteSpan(hash_index));
    }
  }

  bool CouldExist(ByteSpanConst key) const {
    // Hash the key.
    std::uint64_t key_hash = DeterministicHashKey(key);

    // Check each hash function.
    for (std::size_t hash_index = 0; hash_index < num_hashes; hash_index++) {
      // Calculate this hash of the key.
      std::uint64_t hash = DeterministicMixHash(key_hash, hash_index);

      // Convert that to a bitfield index.
      std::uint64_t bit_index = hash % bitfield.GetNumElements();

      // And look up the bit.
      if (!bitfield.IsSet(bit_index)) {
        // This key must not be in the filter.
        return false;
      }
    }

    return true;
  }

  std::size_t BitSize() const {
    return bitfield.GetNumElements();
  }

  std::size_t NumHashes() const {
    return num_hashes;
  }

  static std::uint64_t DeterministicOptimalNumHashes(std::uint64_t bits_per_value) {
    // The optimal number of hashes is `round(bits_per_value * ln(2))`. This can be
    // deterministically calculated by approximating ln(2) as `710 / 1024`.
    return (bits_per_value * 710ull + 512ull) / 1024ull;
  }

  double ProbabilityOfFalsePositive(std::size_t num_unique_elements) const {
    return pow(1.0f -
                   exp(-static_cast<double>(num_hashes) /
                       (static_cast<double>(BitSize()) / static_cast<double>(num_unique_elements))),
               static_cast<double>(num_hashes));
  }

  bool operator==(const BloomFilter& other) const {
    return num_hashes == other.num_hashes && bitfield == other.bitfield &&
        hash_salt == other.hash_salt;
  }

private:
  friend struct BloomFilterThreadSafeWrapper;

  // We store a bitfield of the hash of each key % the capacity.
  std::size_t num_hashes;
  Bitset bitfield;
  IceLocalSalt hash_salt;
  std::vector<std::uint64_t> hash_index_mixes;

  std::uint64_t DeterministicHashKey(ByteSpanConst key) const {
    // Use wyhash as it is deterministic given the same salt.
    return wyhash::hash(key, hash_salt);
  }

  std::uint64_t DeterministicMixHash(std::uint64_t key_hash, std::size_t hash_index) const {
    // Mix the key hash and the hash of the hash index.
    return key_hash ^ hash_index_mixes[hash_index];
  }
};

struct BloomFilterThreadSafeWrapper {
public:
  BloomFilterThreadSafeWrapper(BloomFilter& bloom_filter)
  : bloom_filter{bloom_filter}, bitset_wrapper{bloom_filter.bitfield} {}

  // This can be called in parallel to other calls to `Add`, but not in parallel to any methods on
  // the underlying bloom filter.
  void Add(ByteSpanConst key) {
    // Hash the key.
    std::uint64_t key_hash = bloom_filter.DeterministicHashKey(key);

    for (std::size_t hash_index = 0; hash_index < bloom_filter.num_hashes; hash_index++) {
      // Calculate this hash of the key.
      std::uint64_t hash = bloom_filter.DeterministicMixHash(key_hash, hash_index);

      // Convert that to a bitfield index.
      std::uint64_t bit_index = hash % bloom_filter.bitfield.GetNumElements();

      // And set the bit, supporting concurrent writes using the thread-safe wrapper.
      bitset_wrapper.Set(bit_index, true);
    }
  }

private:
  const BloomFilter& bloom_filter;
  // We use a thread-safe wrapper to be able to modify the bloom filter bitset concurrently.
  BitsetThreadSafeWrapper bitset_wrapper;
};

}  // namespace somnia::ice::internal