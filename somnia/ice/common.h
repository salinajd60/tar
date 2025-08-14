#pragma once

#include "somnia/ice/parameters.h"
#include "somnia/lib/checkpointed_map.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/massive_hash_map.h"
#include "somnia/lib/metrics.h"
#include "somnia/lib/wyhash.h"
#include "somnia/smash/smash.h"
#include "somnia/storage/snapshottable_file.h"
#include "somnia/storage/storage_database.h"
#include <cstddef>

namespace somnia::ice {
// This is the hash used for each key in the LRU cache.
using IceLocalHash = std::uint64_t;

// And we locally generate a random salt to randomise the hash function, to avoid hash attacks.
using IceLocalSalt = wyhash::Salt;

// See IceDb::GetOperationSequenceHash for an explanation of what this is.
using IceOperationSequenceHash = std::uint64_t;

// We use wyhash, so generate a wyhash salt from the seed.
inline IceLocalSalt GeneratePseudoRandomLocalSalt(std::uint64_t seed) {
  return wyhash::make_salt(seed);
}
inline IceLocalSalt GeneratePseudoRandomLocalSalt(Hash hash) {
  // Just use the first 8 bytes of the seed.
  std::uint64_t seed;
  memcpy(&seed, &hash, 8);
  return GeneratePseudoRandomLocalSalt(seed);
}

// We use a locally randomised salt in order to avoid hash attacks on the database. This is shared
// across all instances to speed up startup time.
inline wyhash::Salt GetLocalRandomisedSalt() {
  static const wyhash::Salt kLocalRandomisedSalt = wyhash::RandomSalt();
  return kLocalRandomisedSalt;
}

// Create the hasher which we use to hash the keys. Specific keys can specialise this. This hash
// remain stable across instances and nodes (i.e. be fully deterministic given the same salt).
template <typename T>
  requires(somnia::traits::IsDefinitelyTriviallyComparable<T>)
struct IceDeterministicHasher {
  std::uint64_t operator()(const T& value, const IceLocalSalt& salt) {
    // The default implementation uses wyhash.
    return wyhash::hasher<T>{}(value, salt);
  }
};

// The database uses an increasing reference iteration ID. This is incremented every time any
// reference to a value may have been invalidated.
using IceReferenceIterationId = std::uint64_t;

template <typename T>
struct IceBytewiseOrderer {
  static_assert(traits::IsDefinitelyTriviallyComparable<T>);

  bool operator()(const T& a, const T& b) const {
    // Interpret the types as bytes and compare the order of those. This works as both types are
    // trivially comparable.
    ByteSpanConst a_bytes{reinterpret_cast<const std::uint8_t*>(&a), sizeof(T)};
    ByteSpanConst b_bytes{reinterpret_cast<const std::uint8_t*>(&b), sizeof(T)};
    return memcmp(a_bytes.data(), b_bytes.data(), sizeof(T)) < 0;
  }
};

template <typename Key, typename Value>
using IceHashedUnorderedMap = UnorderedMap<Key, Value, wyhash::default_randomised_hasher<Key>>;

template <typename Key>
using IceHashedUnorderedSet = UnorderedSet<Key, wyhash::default_randomised_hasher<Key>>;

template <typename Key, typename Value>
using IceOrderedMap = OrderedMap<Key, Value, IceBytewiseOrderer<Key>>;

template <typename Key, typename Value>
using IceCheckpointedMap = CheckpointedMap<Key, Value, wyhash::default_randomised_hasher<Key>>;

struct IceMetrics {
  ThreadUnsafeCounterMetric<std::uint64_t> num_non_modifying_reads;
  ThreadUnsafeCounterMetric<std::uint64_t> num_modifying_reads;
  ThreadUnsafeCounterMetric<std::uint64_t> num_modifying_cache_misses;
  ThreadUnsafeCounterMetric<std::uint64_t> num_non_modifying_cache_misses;
  ThreadUnsafeCounterMetric<std::uint64_t> num_writes;
  ThreadUnsafeCounterMetric<std::uint64_t> num_immutable_block_reads;
  GaugeMetric<std::uint64_t> num_elements_in_cache;
  GaugeMetric<std::uint64_t> num_elements_in_pending_immutable_data;
  GaugeMetric<std::uint64_t> num_elements_in_immutable_blocks;
  ThreadUnsafeCounterMetric<std::uint64_t> num_immutable_block_bloom_reads;
  ThreadUnsafeCounterMetric<std::uint64_t> num_immutable_block_bloom_false_positives;
  ThreadUnsafeCounterMetric<std::uint64_t> num_immutable_block_bloom_true_positives;

  IceMetrics(const std::string& name)
  : num_non_modifying_reads{"ice_db_num_non_modifying_reads", {{"name", name}}}
  , num_modifying_reads{"ice_db_num_modifying_reads", {{"name", name}}}
  , num_modifying_cache_misses{"ice_db_num_modifying_cache_misses", {{"name", name}}}
  , num_non_modifying_cache_misses{"ice_db_num_non_modifying_cache_misses", {{"name", name}}}
  , num_writes{"ice_db_num_writes", {{"name", name}}}
  , num_immutable_block_reads{"ice_db_num_immutable_block_reads", {{"name", name}}}
  , num_elements_in_cache{"ice_db_num_elements_in_cache", {{"name", name}}}
  , num_elements_in_pending_immutable_data{"ice_db_num_elements_in_pending_immutable_data",
                                           {{"name", name}}}
  , num_elements_in_immutable_blocks{"ice_db_num_elements_in_immutable_blocks", {{"name", name}}}
  , num_immutable_block_bloom_reads{"ice_db_num_immutable_block_bloom_reads", {{"name", name}}}
  , num_immutable_block_bloom_false_positives{"ice_db_num_immutable_block_bloom_false_positives",
                                              {{"name", name}}}
  , num_immutable_block_bloom_true_positives{"ice_db_num_immutable_block_bloom_true_positives",
                                             {{"name", name}}} {}
};

struct IceDebugRecorderSnapshot {
  std::uint64_t next_operation_index = 0;
  Hash current_hash = ZeroHash();

  auto CollectProperties() const {
    return smash::Properties(next_operation_index, current_hash);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output,
                          "IceDebugRecorderSnapshot(next_operation_index {} current_hash {})",
                          next_operation_index, current_hash);
  }

  bool operator==(const IceDebugRecorderSnapshot&) const = default;
};

struct LRUCacheSnapshot {
  std::uint64_t num_slots;
  std::uint64_t last_slot_index_considered_for_eviction;
  std::uint64_t max_capacity;
  Hash slot_pages_hash;

  auto CollectProperties() const {
    return smash::Properties(num_slots, last_slot_index_considered_for_eviction, max_capacity,
                             slot_pages_hash);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "LRUCacheSnapshot(num_slots {} last_slot_index_considered_for_eviction {} max_capacity {} "
        "max_capacity {})",
        num_slots, last_slot_index_considered_for_eviction, max_capacity, slot_pages_hash);
  }

  bool operator==(const LRUCacheSnapshot&) const = default;

  bool EnsureAllDataIsLoaded(StorageDatabase& storage_database,
                             std::vector<Hash>& accessed_snapshot_blobs,
                             StorageKeyType storage_key_type, bool disable_peer_requesting) const {
    // Try and load the slot page data.
    std::string raw_slot_page_hashes;
    accessed_snapshot_blobs.emplace_back(slot_pages_hash);
    if (!storage_database.GetOrRequestProtocolData(
            StorageKey::KeyFromHash(storage_key_type, slot_pages_hash), raw_slot_page_hashes,
            disable_peer_requesting)) {
      // We do not have this blob yet.
      return false;
    }

    // The slot page data contains a sequence of 32-byte hashes, each its own snapshot blob. Ensure
    // these are all loaded locally.
    RELEASE_ASSERT(raw_slot_page_hashes.size() % sizeof(Hash) == 0);
    Span<const Hash> slot_page_hashes{reinterpret_cast<const Hash*>(raw_slot_page_hashes.data()),
                                      raw_slot_page_hashes.size() / sizeof(Hash)};
    std::vector<StorageKey> blob_keys;
    for (const Hash& hash : slot_page_hashes) {
      accessed_snapshot_blobs.emplace_back(hash);
      blob_keys.emplace_back(StorageKey::KeyFromHash(storage_key_type, hash));
    }

    // Run the HasDataBulk to speed up the database check.
    std::vector<std::uint8_t> blob_keys_are_present;
    blob_keys_are_present.resize(blob_keys.size());
    storage_database.HasDataBulk(blob_keys, blob_keys_are_present);

    // Then request any missing blobs.
    bool has_all_data = true;
    for (std::size_t i = 0; i < blob_keys.size(); i++) {
      if (!blob_keys_are_present[i]) {
        // We do not have this blob yet.
        if (!disable_peer_requesting) {
          storage_database.RequestProtocolData(blob_keys[i]);
        }
        has_all_data = false;
      }
    }

    return has_all_data;
  }
};

struct IceSnapshot {
  IceReferenceIterationId reference_iteration_id;
  IceOperationSequenceHash operation_sequence_hash;
  LRUCacheSnapshot cache_snapshot;
  Hash pending_immutable_data_snapshot_hash;
  std::vector<Optional<Hash>> immutable_level_blocks;
  IceDebugRecorderSnapshot ice_debug_recorder_snapshot;

  auto CollectProperties() const {
    return smash::Properties(reference_iteration_id, cache_snapshot,
                             pending_immutable_data_snapshot_hash, immutable_level_blocks,
                             ice_debug_recorder_snapshot, operation_sequence_hash);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "IceSnapshot(reference_iteration_id {} operation_sequence_hash {} cache_snapshot {} "
        "pending_immutable_data_snapshot_hash {} immutable_level_blocks {} "
        "ice_debug_recorder_snapshot {})",
        reference_iteration_id, operation_sequence_hash, cache_snapshot,
        pending_immutable_data_snapshot_hash, immutable_level_blocks, ice_debug_recorder_snapshot);
  }

  bool operator==(const IceSnapshot&) const = default;

  bool EnsureAllDataIsLoaded(StorageDatabase& storage_database,
                             std::vector<Hash>& accessed_snapshot_blobs,
                             StorageKeyType storage_key_type, bool disable_peer_requesting) const {
    // Ensure the cache snapshot is loaded.
    bool has_all_data = true;
    if (!cache_snapshot.EnsureAllDataIsLoaded(storage_database, accessed_snapshot_blobs,
                                              storage_key_type, disable_peer_requesting)) {
      has_all_data = false;
    }

    // Load the pending immutable data.
    accessed_snapshot_blobs.emplace_back(pending_immutable_data_snapshot_hash);
    if (!disable_peer_requesting) {
      storage_database.RequestProtocolData(
          StorageKey::KeyFromHash(storage_key_type, pending_immutable_data_snapshot_hash));
    }
    if (!storage_database.HasData(
            StorageKey::KeyFromHash(storage_key_type, pending_immutable_data_snapshot_hash))) {
      has_all_data = false;
    }

    // Ensure each block data is loaded.
    for (const auto& block : immutable_level_blocks) {
      if (block) {
        if (!SnapshottableFile::EnsureDataForSnapshot(storage_database, *block,
                                                      accessed_snapshot_blobs, storage_key_type,
                                                      disable_peer_requesting)) {
          has_all_data = false;
        }
      }
    }

    return has_all_data;
  }
};

template <typename Key, typename Value>
struct IceWrites {
  // This contains all writes (or creations) that were made in a transaction.
  std::vector<std::pair<Key, Optional<Value>>> writes;

  auto CollectProperties() const {
    return smash::Properties(writes);
  }
};

template <typename Value>
struct IceEncoder {
  template <typename Func>
  static auto RunFunctionWithEncoder(const IceVersionedParameters& versioned_parameters,
                                     Func&& callback) {
    // An Ice database may need to use a versioned encoder if its Value is a versioned smash type.
    // It is the responsibility of the caller to clear the encoder before use.
    if constexpr (smash::HasSmashVersionType<Value>) {
      // This is a versioned smash type. We can deduce the current value version from the Ice
      // parameters.
      auto value_version_tuple = std::make_tuple(
          static_cast<Value::SmashVersion>(versioned_parameters.ice_value_smash_version));

      static thread_local smash::PrefixVersionedSmashEncoder encoder(value_version_tuple);
      encoder.SetVersions(value_version_tuple);
      encoder.Reset();

      return callback(encoder);
    } else {
      // This is a regular type, just use a default smash encoder.
      static thread_local smash::SmashEncoder encoder;
      encoder.Reset();

      return callback(encoder);
    };
  }
};

}  // namespace somnia::ice