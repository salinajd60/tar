#pragma once

#include "ice_debug_recorder.h"
#include "ice_handle.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice_background_worker.h"
#include "somnia/ice/ice_local_immutable_block_cache.h"
#include "somnia/ice/immutable_block.h"
#include "somnia/ice/lru_cache.h"
#include "somnia/ice/parameters.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include "somnia/storage/storage_database.h"
#include <optional>

namespace somnia::ice::internal {

struct IceImmutableLevel {
  // Each level has either zero or one immutable block. When a new block needs to be added to an
  // existing immutable level which already has a block, they are merged and sent to the level
  // below.
  Optional<ImmutableBlock> immutable_block;
};

// This IceDatabaseState stores and makes modifications to the live database state. This class is
// not exposed to the user, but it is shared with IceModifier's to be able to modify the database.
template <typename Key, typename Value>
struct IceDatabaseState {
  IceDatabaseState(const IceParameters& parameters);

  // This method is and must remain fully thread-safe with other calls to
  // `GetWithoutModifyingDatabase`.
  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<Value>> GetWithoutModifyingDatabase(
      const Key& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) const {
    metrics.num_non_modifying_reads.Increment();

    // First look in the in memory cache.
    Optional<const Value&> value = in_memory_cache->TryGetValueWithoutMarking(key);

    if (LIKELY(value)) {
      // The value exists in the in memory cache.
      return *value;
    } else {
      // The value is not in the in memory cache. Get it from out of cache. We use the
      // `IceLocalImmutableBlockCache` in these reads because this call is not used during standard
      // execution, so we care a lot less about predictable performance.
      Optional<Value> out_of_cache_result = TRY(GetOutOfCacheKey(true, key, resource_manager));
      if (out_of_cache_result) {
        metrics.num_non_modifying_cache_misses.Increment();
      }
      return out_of_cache_result;
    }
  }

  FLATTEN FORCE_INLINE void PrefetchKey(const Key& key) const {
    in_memory_cache->PrefetchKey(key);
  }

  // This reference is valid until the next read or write.
  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<Value&>>
  GetReference(const Key& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    ice_debug_recorder.AddOperation("GetReference", key);
    metrics.num_modifying_reads.Increment();

    // First mix in this key being looked up. We don't mix in a constant referring to GetReference
    // as this is the most common modification.
    //
    // This calculation is ran in parallel to the hashing of the key by the cache below on
    // out-of-order chips, so the latency cost should be very close to zero.
    MixInOperationSequenceHash<Key>(key);

    // Then look in the in memory cache.
    Optional<Value&> result = in_memory_cache->TryGetValue(key);

    if (UNLIKELY(!result)) {
      // The value is not in the in memory cache. Get it from out of cache, without using the
      // `IceLocalImmutableBlockCache` so that we get predictable performance across all nodes.
      Optional<Value> out_of_cache_result = TRY(GetOutOfCacheKey(false, key, resource_manager));
      if (out_of_cache_result) {
        // The value existed, but was just not in our cache. Try to add it into the in memory cache
        // and return a reference to the added value if successful.
        metrics.num_modifying_cache_misses.Increment();
        result = TRY(AddKeyToInMemoryCache(key, *out_of_cache_result, reference_iteration_id,
                                           resource_manager));
      } else {
        // The value does not exist.
        return std::nullopt;
      }
    }

    if (ice_debug_recorder.IsEnabled() && result) {
      // Record the value in the ice debug recorder, before any modifications are made.
      ice_debug_recorder.AddOperation("GetReferenceResult", key, *result);
    }

    // The value exists in cache.
    return result;
  }

  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Value&>
  CreateValue(const Key& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    ice_debug_recorder.AddOperation("CreateValue", key);
    metrics.num_writes.Increment();

    // This key must not exist yet.
    DEBUG_ASSERT(!*GetWithoutModifyingDatabase(key));

    // Mix in the identifier that we have created a value to the current operations hash.
    MixInOperationSequenceHash<std::uint64_t>(kCreateValueOperationHashIdentifier);
    // And then mix in the key being created.
    MixInOperationSequenceHash<Key>(key);

    // Add this value into the cache.
    return AddKeyToInMemoryCache(key, Value(), reference_iteration_id, resource_manager);
  }

  void RemoveKeyAddedThisTick(const Key& key) {
    ice_debug_recorder.AddOperation("RemoveKeyAddedThisTick", key);
    metrics.num_writes.Increment();

    // We are removing a key which must exist and must have been added this tick. This means it must
    // be in the in-memory cache, or the pending immutable data (as no flushes will have happened
    // yet).
    if (in_memory_cache->TryGetValueWithoutMarking(key)) {
      // The key is in the in memory cache.
      in_memory_cache->RemoveElementFromCache(key);
    } else {
      // The key is in the pending immutable data.
      DEBUG_ASSERT(pending_immutable_data.count(key));
      pending_immutable_data.erase(key);
    }

    // Mix in the identifier that we have removed a value to the current operations hash.
    MixInOperationSequenceHash<std::uint64_t>(kRemoveKeyOperationHashIdentifier);
    // And then mix in the key being removed.
    MixInOperationSequenceHash<Key>(key);
  }

  void Tick(StorageDatabase& storage_database, UnixTimestampMillis current_time,
            const Hash& random_seed) {
    ice_debug_recorder.AddOperation("Tick", current_time, random_seed);

    // Ticking is a modifying operation to the database, as it controls when data is flushed,
    // background operations are completed, etc. Include the tick parameters in the operation
    // sequence hash.
    MixInOperationSequenceHash<std::uint64_t>(kTickOperationHashIdentifier);
    MixInOperationSequenceHash<UnixTimestampMillis>(current_time);
    MixInOperationSequenceHash<Hash>(random_seed);

    // Delete any of the expired old immutable blocks.
    for (auto it = old_immutable_blocks.begin(); it != old_immutable_blocks.end();) {
      if (RealClock::now() >
          it->first + parameters.local_parameters.old_immutable_block_time_to_live) {
        // This block has expired. Delete it, but under `immutable_levels_lock` as
        // `TryGetValueFromImmutableBlock` reads this data.
        spdlog::info("Expiring old immutable block {} on database {}.", it->second.GetBlockHash(),
                     parameters.local_parameters.name);
        std::lock_guard guard{immutable_levels_lock};
        it = old_immutable_blocks.erase(it);
      } else {
        // This block has not expired yet.
        ++it;
      }
    }

    // See if we need to flush the pending data.
    PotentiallyFlushPendingData(storage_database, current_time, random_seed);

    // Process the background worker results.
    background_worker.ProcessResults(current_time);

    // Update the metrics.
    UpdateMetrics();
  }

  void ForceAllOpenHandlesToReloadValues() {
    // HandleViews reload their values when the reference iteration ID changes, so we can just bump
    // this. This is a modifying operation, as the reference iteration ID is used in the snapshots.
    reference_iteration_id++;
    MixInOperationSequenceHash<std::uint64_t>(kForceInvalidateOpenHandlesHashIdentifier);
  }

  bool PumpSnapshot(StorageDatabase& storage_database) {
    return in_memory_cache->PumpSnapshot(storage_database, current_versioned_parameters);
  }

  IceSnapshot TakeSnapshot(StorageDatabase& storage_database);
  void LoadSnapshot(StorageDatabase& storage_database, const IceSnapshot& snapshot);
  void ChangeCacheSize(StorageDatabase& storage_database, std::uint64_t new_num_elements);
  Optional<Value> TryGetValueFromImmutableBlock(const Hash& block_hash, const Key& key,
                                                bool& block_present) const;

  void PotentiallyFlushPendingData(StorageDatabase& storage_database,
                                   UnixTimestampMillis current_time, const Hash& random_seed);

  const IceOrderedMap<Key, Value>& GetPendingImmutableData() const {
    return pending_immutable_data;
  }

  IceOperationSequenceHash GetOperationSequenceHash() const {
    return current_operation_sequence_hash;
  }

  IceReferenceIterationId GetCurrentReferenceIterationId() const {
    return reference_iteration_id;
  }

  IceMetrics& GetMetrics() {
    return metrics;
  }

  void SetVersionedParameters(StorageDatabase& storage_database,
                              const IceVersionedParameters& versioned_parameters);
  void UpdateMetrics();
  void DebugPrint();
  void AssertIsEquivalent(const IceDatabaseState<Key, Value>& other) const;
  void ForEachKey(FunctionView<void(const Key&)> callback) const;

private:
  static constexpr std::uint64_t kCreateValueOperationHashIdentifier = 1;
  static constexpr std::uint64_t kRemoveKeyOperationHashIdentifier = 2;
  static constexpr std::uint64_t kTickOperationHashIdentifier = 3;
  static constexpr std::uint64_t kSnapshotOperationHashIdentifier = 4;
  static constexpr std::uint64_t kForceInvalidateOpenHandlesHashIdentifier = 5;
  // We flush the pending data in a background thread, but require the flush to start and stop at
  // deterministic times on all nodes. This is controlled by passing a deterministic timestamp to
  // Tick, but we also mix in this as an internal operation to check against any divergences in the
  // background threading behaviour.
  static constexpr std::uint64_t kFlushPendingDataStartOperationHashIdentifier = 5;
  static constexpr std::uint64_t kFlushPendingDataFinishOperationHashIdentifier = 6;
  static constexpr std::uint64_t kChangeCacheSizeOperationHashIdentifier = 7;

  IceParameters parameters;
  IceVersionedParameters current_versioned_parameters;
  mutable IceMetrics metrics{parameters.local_parameters.name};
  IceReferenceIterationId reference_iteration_id = 0;
  IceDebugRecorder ice_debug_recorder{parameters, reference_iteration_id};
  std::unique_ptr<ApproximateLRUCache<Key, Value>> in_memory_cache;
  std::unique_ptr<IceLocalImmutableBlockCache<Key, Value>> local_immutable_block_cache;
  IceOrderedMap<Key, Value> pending_immutable_data;
  // We lock the immutable levels when the main Ice thread modifies the set of blocks themselves, or
  // when `TryGetValueFromImmutableBlock` is called, so that the latter can be called from any
  // thread. Note that we do not lock when the main Ice thread reads `immutable_levels`, as we know
  // that is not concurrent with any writes as only the main thread modifies this list.
  mutable FastLock immutable_levels_lock;
  std::vector<IceImmutableLevel> immutable_levels;
  // We keep old immutable blocks which we have merged away, so that `TryGetValueFromImmutableBlock`
  // can still succeed on blocks which have been recently merged.
  std::vector<std::pair<RealClock::time_point, ImmutableBlock>> old_immutable_blocks;
  bool flush_in_progress = false;
  IceOperationSequenceHash current_operation_sequence_hash = 1;
  IceBackgroundWorker background_worker{parameters};

  template <typename T>
  void MixInOperationSequenceHash(const T& identifier) {
    // Hash the identifier using the default seed, so that all nodes agree.
    std::uint64_t identifier_hash = IceDeterministicHasher<T>{}(identifier, wyhash::kDefaultSalt);

    // The mix below is a multiply, so we disallow mixing with zero to avoid collapsing the rolling
    // hash, or one to avoid a no-op. We set the second-lowest bit to fix this multiple by <= 1
    // problem in a branch-less way.
    identifier_hash |= 0b10;

    // And then mix this into the current operation sequence hash.
    current_operation_sequence_hash =
        wyhash::detail::mix(current_operation_sequence_hash, identifier_hash);
  }

  template <typename ResourceManager = NoOpResourceManager>
  NO_INLINE Result<Value&>
  AddKeyToInMemoryCache(const Key& key, const Value& value,
                        IceReferenceIterationId& reference_iteration_id,
                        ResourceManager& resource_manager = kDefaultNoOpResourceManager);
  template <typename ResourceManager = NoOpResourceManager>
  NO_INLINE Result<Optional<Value>>
  GetOutOfCacheKey(bool use_local_block_cache, const Key& key,
                   ResourceManager& resource_manager = kDefaultNoOpResourceManager) const;
  Hash CreatePendingImmutableDataSnapshot(StorageDatabase& storage_database,
                                          const IceVersionedParameters versioned_parameters) const;
  void LoadPendingImmutableDataSnapshot(StorageDatabase& storage_database,
                                        const Hash& snapshot_hash);
};

}  // namespace somnia::ice::internal