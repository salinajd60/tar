#include "somnia/history/bloom_filter.h"
#include "somnia/lib/wyhash.h"

namespace somnia::history {

BloomFilter::BloomFilter(std::size_t num_elements, std::size_t bits_per_element)
: num_hashes{DeterministicOptimalNumHashes(bits_per_element)}
, bitfield{num_elements * bits_per_element} {
  DEBUG_ASSERT(num_hashes > 0);

  hash_index_mixes.resize(num_hashes);
  for (std::uint64_t hash_index = 0; hash_index < num_hashes; hash_index++) {
    hash_index_mixes[hash_index] = DeterministicHashKey(StaticTypeToByteSpan(hash_index));
  }
}

bool BloomFilter::CouldExist(ByteSpanConst key) const {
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

void BloomFilter::Add(ByteSpanConst key) {
  // Hash the key.
  std::uint64_t key_hash = DeterministicHashKey(key);

  for (std::size_t hash_index = 0; hash_index < num_hashes; hash_index++) {
    // Calculate this hash of the key.
    std::uint64_t hash = DeterministicMixHash(key_hash, hash_index);

    // Convert that to a bitfield index.
    std::uint64_t bit_index = hash % bitfield.GetNumElements();

    // And set the bit.
    if (!bitfield.IsSet(bit_index)) {
      ++num_set;
      bitfield.Set(bit_index, true);
    }
  }
}

bool BloomFilter::IsOptimal() const {
  // An optimal bloom filter has 50% of its bits set.
  return num_set / static_cast<double>(BitSize()) >= 0.5;
}

bool BloomFilter::HasAnyKeys() const {
  // Adding any key will set at least one bit.
  return num_set > 0;
}

std::size_t BloomFilter::BitSize() const {
  return bitfield.GetNumElements();
}

std::size_t BloomFilter::NumHashes() const {
  return num_hashes;
}

std::uint64_t BloomFilter::DeterministicOptimalNumHashes(std::uint64_t bits_per_value) {
  // The optimal number of hashes is `round(bits_per_value * ln(2))`. This can be
  // deterministically calculated by approximating ln(2) as `710 / 1024`.
  return (bits_per_value * 710ull + 512ull) / 1024ull;
}

bool BloomFilter::operator==(const BloomFilter& other) const {
  return num_hashes == other.num_hashes && bitfield == other.bitfield;
}

std::uint64_t BloomFilter::DeterministicHashKey(ByteSpanConst key) const {
  // Use wyhash as it is deterministic given the same salt.
  return wyhash::hash(key, wyhash::kDefaultSalt);
}

std::uint64_t BloomFilter::DeterministicMixHash(std::uint64_t key_hash,
                                                std::size_t hash_index) const {
  // Mix the key hash and the hash of the hash index.
  return key_hash ^ hash_index_mixes[hash_index];
}

}  // namespace somnia::history
