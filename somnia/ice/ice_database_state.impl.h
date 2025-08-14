#include "somnia/ice/common.h"
#include "somnia/ice/ice_background_worker.h"
#include "somnia/ice/ice_database_state.h"
#include "somnia/ice/immutable_block_merger.h"
#include "somnia/ice/parameters.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/result.h"
#include <optional>

namespace somnia::ice::internal {

template <typename Key, typename Value>
IceDatabaseState<Key, Value>::IceDatabaseState(const IceParameters& parameters)
: parameters{parameters} {
  in_memory_cache = std::make_unique<ApproximateLRUCache<Key, Value>>(
      parameters, parameters.protocol_parameters.initial_in_memory_cache_size_elements);
  local_immutable_block_cache =
      std::make_unique<IceLocalImmutableBlockCache<Key, Value>>(parameters);

  // Add the first empty level.
  immutable_levels.emplace_back();
}

template <typename Key, typename Value>
IceSnapshot IceDatabaseState<Key, Value>::TakeSnapshot(StorageDatabase& storage_database) {
  auto start_time = RealClock::now();

  // Make sure there are no background tasks in progress.
  background_worker.BlockingFlushAllRequests();

  // Create the snapshot.
  IceSnapshot snapshot;
  snapshot.reference_iteration_id = reference_iteration_id;
  snapshot.ice_debug_recorder_snapshot = ice_debug_recorder.TakeSnapshot();

  // Taking a snapshot is a modifying operation, as it can force any in-process block merges to
  // complete early.
  MixInOperationSequenceHash<std::uint64_t>(kSnapshotOperationHashIdentifier);

  // First snapshot the in memory cache.
  snapshot.cache_snapshot =
      in_memory_cache->CreateSnapshot(storage_database, current_versioned_parameters);

  // Then snapshot the pending immutable data.
  snapshot.pending_immutable_data_snapshot_hash =
      CreatePendingImmutableDataSnapshot(storage_database, current_versioned_parameters);

  // Then add the immutable levels, touching each level in the storage database, as it is being
  // referenced in this snapshot.
  for (const auto& level : immutable_levels) {
    if (level.immutable_block) {
      Hash level_hash = level.immutable_block->GetBlockHash();
      storage_database.TouchProtocolTemporaryKey(
          StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, level_hash));
      snapshot.immutable_level_blocks.emplace_back(level_hash);
    } else {
      snapshot.immutable_level_blocks.emplace_back(std::nullopt);
    }
  }

  // Finally add the current operation sequence hash.
  snapshot.operation_sequence_hash = current_operation_sequence_hash;

  spdlog::info("Created IceDb snapshot for {} in {} millis", parameters.local_parameters.name,
               DurationToUnixMillis(RealClock::now() - start_time));
  return snapshot;
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::LoadSnapshot(StorageDatabase& storage_database,
                                                const IceSnapshot& snapshot) {
  // Load the reference iteration ID and debug recorder snapshot.
  reference_iteration_id = snapshot.reference_iteration_id;
  ice_debug_recorder.LoadSnapshot(snapshot.ice_debug_recorder_snapshot);

  // Load the current operation sequence hash.
  current_operation_sequence_hash = snapshot.operation_sequence_hash;

  // Load the pending immutable data snapshot before loading the in-memory cache snapshot, so that
  // we can use it as an overflow for the cache snapshot, in the case the snapshot contains more
  // data than our cache is configured for.
  LoadPendingImmutableDataSnapshot(storage_database, snapshot.pending_immutable_data_snapshot_hash);

  // Then load the cache and immutable levels in parallel.
  std::lock_guard guard{immutable_levels_lock};
  immutable_levels.clear();
  immutable_levels.resize(snapshot.immutable_level_blocks.size());
  ParallelForEachOnNewThreads(immutable_levels.size() + 1, [&](std::size_t worker_index) {
    if (worker_index == immutable_levels.size()) {
      // This is the worker to load the LRU cache.
      in_memory_cache->LoadSnapshot(storage_database, snapshot.cache_snapshot,
                                    pending_immutable_data);
      return;
    }

    // Otherwise load the immutable block at this index.
    std::size_t block_index = worker_index;
    if (!snapshot.immutable_level_blocks[block_index]) {
      // There was no block at this level.
      return;
    }

    // Load the immutable block.
    ImmutableBlock block =
        ImmutableBlock::LoadBlock(parameters, current_versioned_parameters, storage_database,
                                  *snapshot.immutable_level_blocks[block_index]);
    immutable_levels[block_index].immutable_block = std::move(block);
  });

  // Loading a snapshot is not a modifying operation, so the current operation sequence hash should
  // be the same.
  RELEASE_ASSERT(current_operation_sequence_hash == snapshot.operation_sequence_hash);

  spdlog::info("Loaded IceDb snapshot for {}", parameters.local_parameters.name);
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::ChangeCacheSize(StorageDatabase& storage_database,
                                                   std::uint64_t new_num_elements) {
  ice_debug_recorder.AddOperation("ChangeCacheSize", new_num_elements);

  if (in_memory_cache->MaxCapacity() == new_num_elements) {
    // This is not actually changing the cache size. Nothing to do.
    return;
  }

  // Changing the cache size is a modifying operation.
  MixInOperationSequenceHash<std::uint64_t>(kChangeCacheSizeOperationHashIdentifier);
  MixInOperationSequenceHash<std::uint64_t>(new_num_elements);

  // We change the cache size by taking a snapshot, then re-creating the `ApproximateLRUCache` with
  // the new cache size, and then loading the snapshot we just took. The `ApproximateLRUCache`
  // supports loading a snapshot with any cache size which is why this is possible.
  spdlog::info("Changing Ice cache size on {} from {} to {}", parameters.local_parameters.name,
               in_memory_cache->MaxCapacity(), new_num_elements);
  LRUCacheSnapshot cache_snapshot =
      in_memory_cache->CreateSnapshot(storage_database, current_versioned_parameters, true);
  in_memory_cache = std::make_unique<ApproximateLRUCache<Key, Value>>(parameters, new_num_elements);
  in_memory_cache->LoadSnapshot(storage_database, cache_snapshot, pending_immutable_data);
}

template <typename Key, typename Value>
Optional<Value>
IceDatabaseState<Key, Value>::TryGetValueFromImmutableBlock(const Hash& block_hash, const Key& key,
                                                            bool& block_present) const {
  // Acquire the lock around the set of immutable blocks, as this method can be called from any
  // thread.
  std::lock_guard guard{immutable_levels_lock};

  // Then look to see if we currently have this block hash installed, or the block is still in
  // `old_immutable_blocks`.
  Optional<const ImmutableBlock&> immutable_block;
  for (const IceImmutableLevel& level : immutable_levels) {
    if (level.immutable_block && level.immutable_block->GetBlockHash() == block_hash) {
      // This is the block.
      immutable_block = *level.immutable_block;
      break;
    }
  }
  if (!immutable_block) {
    for (const auto& [_, block] : old_immutable_blocks) {
      if (block.GetBlockHash() == block_hash) {
        // This is the block.
        immutable_block = block;
        break;
      }
    }
  }

  if (!immutable_block) {
    // The block was not found in our list of installed or old blocks.
    block_present = false;
    return std::nullopt;
  }

  // We have this block still available. Look for this key.
  block_present = true;

  // Interpret the key directly as bytes.
  static_assert(traits::IsDefinitelyTriviallyComparable<Key>);
  ByteSpanConst serialised_key = StaticTypeToByteSpan(key);

  if (!immutable_block->CouldContain(serialised_key)) {
    // This block does not contain this key.
    return std::nullopt;
  }

  // See if this key is in the immutable block cache. This cache is fully thread-safe.
  Optional<Optional<Value>> cached_lookup =
      local_immutable_block_cache->TryLookupKey(immutable_block->GetBlockHash(), key);
  if (cached_lookup) {
    // This lookup is cached.
    return *cached_lookup;
  }

  // Read from the block.
  Optional<Value> block_value;
  auto serialised_value = immutable_block->Get(serialised_key);
  if (serialised_value) {
    block_value = smash::DeserialiseFromBufferChecked<Value>(*serialised_value);
  }

  // Add the lookup result to the cache.
  local_immutable_block_cache->AddLookupToCache(immutable_block->GetBlockHash(), key, block_value);

  return block_value;
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::PotentiallyFlushPendingData(StorageDatabase& storage_database,
                                                               UnixTimestampMillis current_time,
                                                               const Hash& random_seed) {
  RELEASE_ASSERT(immutable_levels.size() > 0);
  if (flush_in_progress) {
    // We cannot flush the pending data as there is already a flush in progress.
    return;
  }

  // Calculate the target size of the first immutable level.
  std::uint64_t first_level_size = parameters.protocol_parameters.first_level_size_before_dynamic;
  if (current_versioned_parameters.dynamic_first_level_size) {
    // Calculate the first level size as a function of the cache size.
    first_level_size = IntCeilDiv(in_memory_cache->MaxCapacity(),
                                  parameters.protocol_parameters.first_level_size_divisor);
    RELEASE_ASSERT(first_level_size > 0);
  }

  if (pending_immutable_data.size() <= first_level_size) {
    // We do not have enough pending data for a flush.
    return;
  }

  // Mark that we have started a flush.
  RELEASE_ASSERT(!flush_in_progress);
  flush_in_progress = true;

  // Mark that we are starting a flush.
  MixInOperationSequenceHash<std::uint64_t>(kFlushPendingDataStartOperationHashIdentifier);
  MixInOperationSequenceHash<UnixTimestampMillis>(current_time);
  MixInOperationSequenceHash<Hash>(random_seed);

  // We are looking to add the current in memory data into the immutable levels. Each
  // immutable level has zero or one immutable blocks, and if we want to add a block to a
  // level that already has a block, those blocks must be merged and will 'overflow' into
  // the level below.
  std::vector<const ImmutableBlock*> blocks_to_merge;
  std::vector<std::size_t> level_indices_to_merge;

  // Add in the immutable blocks.
  std::uint64_t merged_num_elements_upper_bound = pending_immutable_data.size();
  for (std::size_t level_index = 0; level_index < immutable_levels.size(); level_index++) {
    std::uint64_t level_num_elements_upper_bound = first_level_size << (level_index + 1);

    if (immutable_levels[level_index].immutable_block) {
      // This level already has a block, so we can't merge into this level anyway. Add this block.
      merged_num_elements_upper_bound +=
          immutable_levels[level_index].immutable_block->NumElements();
      blocks_to_merge.emplace_back(&*immutable_levels[level_index].immutable_block);
      level_indices_to_merge.emplace_back(level_index);
      continue;
    } else {
      // This level has a free space. See if we can definitely place the merged result into this
      // level (or a sooner one).
      if (merged_num_elements_upper_bound < level_num_elements_upper_bound) {
        // We will definitely be able to merge into this level or above. Stop.
        break;
      } else {
        // We may not be able to fit the merged result into this level. Carry on.
      }
    }
  }

  // Make a copy of the current pending data to merged into the new block.
  IceOrderedMap<Key, Value> pending_data_to_flush = pending_immutable_data;

  // Calculate the end time that this merge will be applied in.
  UnixTimestampMillis num_millis_required = (1000 * merged_num_elements_upper_bound) /
      current_versioned_parameters.num_elements_to_merge_per_second;
  UnixTimestampMillis end_timestamp = current_time + num_millis_required;

  // And then kick off a background task to merge these blocks.
  struct FlushPendingDataBackgroundResult {
    ImmutableBlock merged_block;
    IceOrderedMap<Key, Value> pending_data_that_was_flushed;
  };
  background_worker.StartBackgroundTask<FlushPendingDataBackgroundResult>(
      end_timestamp,
      [params = &parameters, versioned_params = current_versioned_parameters,
       storage_database_ptr = &storage_database, random_seed, blocks_to_merge,
       pending_data_to_flush = std::move(pending_data_to_flush),
       merged_num_elements_upper_bound]() {
        // This is called on the background thread, and actually merges the blocks.
        ImmutableBlock merged_result = ImmutableBlockMerger<Key, Value>::MergeBlocks(
            *params, versioned_params, *storage_database_ptr, pending_data_to_flush,
            blocks_to_merge, random_seed);
        RELEASE_ASSERT(merged_result.NumElements() <= merged_num_elements_upper_bound);

        FlushPendingDataBackgroundResult result;
        result.merged_block = std::move(merged_result);
        result.pending_data_that_was_flushed = std::move(pending_data_to_flush);
        return result;
      },
      [this, level_indices_to_merge, first_level_size](FlushPendingDataBackgroundResult&& result) {
        // This is called on the main thread, and applies the merged result.
        RELEASE_ASSERT(flush_in_progress);
        flush_in_progress = false;

        // Mark that we are finishing a flush.
        MixInOperationSequenceHash<std::uint64_t>(kFlushPendingDataFinishOperationHashIdentifier);
        // Include the resulting block hash in the operation hash as protection against the merging
        // being non-deterministic.
        MixInOperationSequenceHash<Hash>(result.merged_block.GetBlockHash());

        // Acquire the write lock over the immutable levels as we change them below.
        std::lock_guard guard{immutable_levels_lock};

        // First clear all of the blocks which we were merging, and place them into
        // `old_immutable_blocks`.
        for (auto level_index : level_indices_to_merge) {
          RELEASE_ASSERT(level_index < immutable_levels.size());
          RELEASE_ASSERT(immutable_levels[level_index].immutable_block);
          old_immutable_blocks.emplace_back(
              RealClock::now(), std::move(*immutable_levels[level_index].immutable_block));
          immutable_levels[level_index].immutable_block.reset();
        }

        // We then need to clear the pending immutable data that was merged into this block. More
        // elements could have been added or removed from this map during the background merge, so
        // we need to only remove the elements that were actually flushed.
        for (const auto& [key, flushed_value] : result.pending_data_that_was_flushed) {
          auto current_it = pending_immutable_data.find(key);
          if (current_it == pending_immutable_data.end()) {
            // This key was removed from the pending immutable data since this flush, meaning it
            // was placed in the in memory cache. We can therefore leave this key as not present.
            continue;
          }

          if (flushed_value != current_it->second) {
            // The value has been updated since we started this merge. Leave the value.
            continue;
          } else {
            // This key-value was merged into this block. Remove from the pending immutable data.
            pending_immutable_data.erase(current_it);
          }
        }

        // Find the level which this merged block should go in.
        for (std::size_t level_index = 0; level_index < immutable_levels.size(); level_index++) {
          std::uint64_t level_num_elements_lower_bound = first_level_size << level_index;
          std::uint64_t level_num_elements_upper_bound = first_level_size << (level_index + 1);
          // This level should definitely be free.
          RELEASE_ASSERT(!immutable_levels[level_index].immutable_block);

          if (result.merged_block.NumElements() >= level_num_elements_lower_bound &&
              result.merged_block.NumElements() < level_num_elements_upper_bound) {
            // This merged block fits into this level.
            immutable_levels[level_index].immutable_block = std::move(result.merged_block);
            return;
          }
        }

        // No existing level was big enough to fit this block. Add a new one.
        while (result.merged_block.NumElements() >= (first_level_size << immutable_levels.size())) {
          immutable_levels.emplace_back();
        }
        RELEASE_ASSERT(!immutable_levels.back().immutable_block);
        immutable_levels.back().immutable_block = std::move(result.merged_block);
      });
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::SetVersionedParameters(
    StorageDatabase& storage_database, const IceVersionedParameters& versioned_parameters) {
  IceVersionedParameters old_versioned_parameters = current_versioned_parameters;
  current_versioned_parameters = versioned_parameters;

  if (old_versioned_parameters.enable_predictable_cache_miss_gas !=
      current_versioned_parameters.enable_predictable_cache_miss_gas) {
    // We are changing the gas model on a cache miss to the newer predictable gas model. This
    // changes how we load the bloom filters on each immutable block, so we must reload these
    // blocks.
    for (auto& level : immutable_levels) {
      if (level.immutable_block) {
        // Destroy the current block.
        std::lock_guard guard{immutable_levels_lock};
        Hash block_hash = level.immutable_block->GetBlockHash();
        level.immutable_block.reset();

        // Reload the new immutable block.
        level.immutable_block = ImmutableBlock::LoadBlock(parameters, current_versioned_parameters,
                                                          storage_database, block_hash);
      }
    }
  }
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::UpdateMetrics() {
  metrics.num_elements_in_cache.Set(in_memory_cache->NumElements());
  metrics.num_elements_in_pending_immutable_data.Set(pending_immutable_data.size());

  std::uint64_t num_elements_in_immutable_blocks = 0;
  for (const auto& level : immutable_levels) {
    if (level.immutable_block) {
      num_elements_in_immutable_blocks += level.immutable_block->NumElements();
    }
  }
  metrics.num_elements_in_immutable_blocks.Set(num_elements_in_immutable_blocks);
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::DebugPrint() {
  spdlog::info("{} elements in memory cache", in_memory_cache->NumElements());
  spdlog::info("{} elements in pending immutable data", pending_immutable_data.size());
  for (std::size_t level_index = 0; level_index < immutable_levels.size(); level_index++) {
    spdlog::info("Level {} has block: {} with {} elements", level_index,
                 immutable_levels[level_index].immutable_block.has_value(),
                 immutable_levels[level_index].immutable_block
                     ? immutable_levels[level_index].immutable_block->NumElements()
                     : 0);
  }
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::AssertIsEquivalent(
    const IceDatabaseState<Key, Value>& other) const {
  in_memory_cache->AssertCachesAreEquivalent(*other.in_memory_cache);
  RELEASE_ASSERT(current_operation_sequence_hash == other.current_operation_sequence_hash);
  RELEASE_ASSERT(pending_immutable_data == other.pending_immutable_data);
  RELEASE_ASSERT(immutable_levels.size() == other.immutable_levels.size());
  RELEASE_ASSERT(flush_in_progress == other.flush_in_progress);
  RELEASE_ASSERT(reference_iteration_id == other.reference_iteration_id);

  for (std::size_t i = 0; i < immutable_levels.size(); i++) {
    RELEASE_ASSERT(immutable_levels[i].immutable_block.has_value() ==
                   other.immutable_levels[i].immutable_block.has_value());
    if (immutable_levels[i].immutable_block) {
      immutable_levels[i].immutable_block->AssertBlocksAreEquivalent(
          *other.immutable_levels[i].immutable_block);
    }
  }
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::ForEachKey(FunctionView<void(const Key&)> callback) const {
  // Iterate through the cache keys.
  in_memory_cache->ForEachKey(callback);

  // Iterate through the pending immutable data.
  for (const auto& [key, _] : pending_immutable_data) {
    callback(key);
  }

  // Iterate through each immutable block.
  for (const auto& level : immutable_levels) {
    if (level.immutable_block) {
      level.immutable_block->ForEachKey([&](ByteSpanConst serialised_key) {
        // Keys are directly interpreted from memory.
        static_assert(traits::IsDefinitelyTriviallyComparable<Key>);
        RELEASE_ASSERT(sizeof(Key) == serialised_key.size());
        Key key;
        memcpy(&key, serialised_key.data(), sizeof(Key));
        callback(key);
      });
    }
  }
}

template <typename Key, typename Value>
template <typename ResourceManager>
Result<Value&>
IceDatabaseState<Key, Value>::AddKeyToInMemoryCache(const Key& key, const Value& value,
                                                    IceReferenceIterationId& reference_iteration_id,
                                                    ResourceManager& resource_manager) {
  DEBUG_ASSERT(!in_memory_cache->TryGetValueWithoutMarking(key));

  // Try and charge the user for a cache insertion.
  TRY(resource_manager.ConsumeCacheInsertion(1));

  // Insert it into the cache, which will potentially evict another value.
  Optional<std::pair<Key, Value>> evicted_value;
  Value& added_value = in_memory_cache->InsertIntoCache(key, value, evicted_value);

  // Remove this key from the pending immutable data, if it exists.
  pending_immutable_data.erase(key);

  if (evicted_value) {
    // Store the evicted value into the pending immutable data.
    pending_immutable_data[evicted_value->first] = evicted_value->second;
  }

  // Adding a value into the cache will invalidate all existing cache references.
  reference_iteration_id++;

  return added_value;
}

// The pre-sink contract value cache miss overrides have been embedded into the binary as a smash
// serialised map, loaded in IcePreSinkCacheMissManager.
SOMNIA_DEFINE_EMBEDDED_BINARY_FILE(ice_pre_sink_cache_miss_results,
                                   kEmbeddedPreSinkContractStorageOverrides)

// Before we fixed the async file reader bug, disk reads would get executed, and their results
// applied on the next call to `GetOutOfCacheKey`, if there was an out of gas error mid-way
// through the read. This meant that `serialised_key` pointed to undefined memory, as the
// `key` that it was created from is not necessarily behind that memory anymore.
//
// This meant we were unfortunately at the mercy of the optimising compiler as to when the
// immutable block would make its own copies of that (const) memory. In order to retain this part of
// our history, we therefore explicitly include the (incorrect) result of the cache miss read for
// all reads immediately after a read which ran out of gas. We store this in a data file whose
// overrides are applied (keyed by the current operation sequence hash) at the end of
// `GetOutOfCacheKey`. Note that these overrides are not applied after the sink hard fork (which was
// early in our testnet).
//
// This is obviously horrible, and we will delete it as soon as we can remove the pre-sink
// code paths and the `enable_async_file_reader_fix` flag.
template <typename Value>
struct IcePreSinkCacheMissManager {
  Optional<Optional<Value>>
  GetResultOverride(const IceParameters& parameters,
                    IceOperationSequenceHash current_operation_sequence_hash) {
    if (parameters.local_parameters.name != "contract_storage") {
      // We only apply overrides to the contract storage database.
      return std::nullopt;
    }

    if (!loaded_cache_miss_overrides) {
      // Load the result overrides from the embedded binary file.
      loaded_cache_miss_overrides = smash::DeserialiseFromBufferChecked<
          UnorderedMap<IceOperationSequenceHash, Optional<Value>>>(
          kEmbeddedPreSinkContractStorageOverrides);
    }

    if (!loaded_cache_miss_overrides->contains(current_operation_sequence_hash)) {
      // We do not have an override for this sequence hash.
      return std::nullopt;
    }

    return loaded_cache_miss_overrides->at(current_operation_sequence_hash);
  }

private:
  Optional<UnorderedMap<IceOperationSequenceHash, Optional<Value>>> loaded_cache_miss_overrides;
};

template <typename Key, typename Value>
template <typename ResourceManager>
Result<Optional<Value>>
IceDatabaseState<Key, Value>::GetOutOfCacheKey(bool use_local_block_cache, const Key& key,
                                               ResourceManager& resource_manager) const {
  DEBUG_ASSERT(!in_memory_cache->TryGetValueWithoutMarking(key));

  // Look in the pending immutable data.
  auto in_memory_it = pending_immutable_data.find(key);
  if (in_memory_it != pending_immutable_data.end()) {
    // The value is in the pending immutable data.
    return in_memory_it->second;
  }

  // The value is not in the pending immutable data either. Look in all of the immutable levels in
  // order until we find the key.
  //
  // The immutable blocks operate on opaque byte strings. The keys are just interpreted as bytes
  // directly (while the values are smash serialised).
  static_assert(traits::IsDefinitelyTriviallyComparable<Key>);
  ByteSpanConst serialised_key = StaticTypeToByteSpan(key);
  if (!current_versioned_parameters.enable_predictable_cache_miss_gas) {
    // Before we enabled predictable gas for cache misses, we would charge a disk-read gas for
    // every level whose bloom filter passed the key, no matter which level actually had the key.
    // This made the gas depend on the bloom filter's false positive-ness for the lookup key,
    // which led to unpredictable gas.
    //
    // Note that this made the bloom filters themselves part of the enshrined protocol, which was
    // removed after the predictable cache miss change.
    for (const auto& level : immutable_levels) {
      if (level.immutable_block && level.immutable_block->CouldContain(serialised_key)) {
        // Charge for one disk read.
        if (!resource_manager.ConsumeDiskRead(1)) {
          // We do not have enough resources to run this disk read. Return a failure.
          return ResultError();
        }
      }
    }
  } else {
    // After we enabled predictable gas for cache misses, we require the caller to always have
    // enough gas for one disk read, and then charge for that disk read only if the key actually
    // exists in any level.
    //
    // This is because the node cannot actually locally know if the key exists without running a
    // disk read, because the bloom filters have a (very low) false positive rate. Given this, we
    // broadly have three gas pricing options:
    //
    // 1. If we charged the disk read gas after we did the disk read (based on if the key exists),
    //    an attacker could trigger a "free" disk read by repeatedly SLOADing the same existing but
    //    out of cache key with close to zero gas remaining (repeating the read in new call frames).
    //
    // 2. If we charged the disk read for each (deterministic) positive bloom match, then for
    //    non-existent keys, most of the time the gas would be 0, but very occasionally the gas
    //    would be >= 1 disk read (which is expensive). This level of unpredictability makes it
    //    difficult for developers to predict gas usage.
    //
    // 3. If we required a "deposit" of one disk read, and then only charged the gas if the key
    //    exists, then the gas is completely predictable for all keys, but it requires a large
    //    deposit even for non-existent keys. Note that in this case the bloom filters need to be
    //    unknown and unpredictable to an attacker (i.e. locally salted), as it statistically relies
    //    on the performance of the bloom filters.
    //
    // We go with option (3), favouring predictability over a lower average case gas requirement.
    // Note that before this change (when `enable_predictable_cache_miss_gas` is false) we went with
    // option (2).
    //
    if (!resource_manager.CouldConsumeDiskRead(1)) {
      // The caller does not have enough gas to run a single disk read, so we cannot proceed. We
      // must consume all remaining gas as this is effectively an out of gas error.
      EXPECT(resource_manager.ConsumeGas(resource_manager.GetGasRemaining()));
      return ResultError{};
    }
  }

  // Find the first immutable block which has this key.
  Optional<Value> result;
  for (const auto& level : immutable_levels) {
    if (!level.immutable_block) {
      // This level does not have a block.
      continue;
    }

    metrics.num_immutable_block_bloom_reads.Increment();
    if (!level.immutable_block->CouldContain(serialised_key)) {
      // This immutable block could not contain this key, so no need to look it up.
      continue;
    }

    if (use_local_block_cache) {
      // See if this key is in the immutable block cache. This cache is fully thread-safe.
      Optional<Optional<Value>> cached_lookup =
          local_immutable_block_cache->TryLookupKey(level.immutable_block->GetBlockHash(), key);
      if (cached_lookup) {
        // This lookup is cached, so no need to hit disk.
        result = *cached_lookup;
        if (result) {
          // We found the key. Stop looking.
          metrics.num_immutable_block_bloom_true_positives.Increment();
          break;
        } else {
          // We did not find the key. Keep looking.
          metrics.num_immutable_block_bloom_false_positives.Increment();
          continue;
        }
      }
    }

    // Look for the key in this block.
    auto serialised_value = level.immutable_block->Get(serialised_key);
    metrics.num_immutable_block_reads.Increment();
    if (serialised_value) {
      // The key existed in this block. Deserialise the value.
      result = smash::DeserialiseFromBufferChecked<Value>(*serialised_value);
    }

    if (use_local_block_cache) {
      // This lookup is using the local block cache, add the lookup result to that cache.
      local_immutable_block_cache->AddLookupToCache(level.immutable_block->GetBlockHash(), key,
                                                    result);
    }

    if (result) {
      // We have the result. Stop looking.
      metrics.num_immutable_block_bloom_true_positives.Increment();
      break;
    } else {
      // We do not have the result. Keep looking.
      metrics.num_immutable_block_bloom_false_positives.Increment();
    }
  }

  if (result && current_versioned_parameters.enable_predictable_cache_miss_gas) {
    // We found the key, which means that we should actually charge for the disk read whose
    // remaining gas we checked for above.
    EXPECT(resource_manager.ConsumeDiskRead(1));
  }

  if (!current_versioned_parameters.enable_async_file_reader_fix) {
    // Before the sink hard fork, we had a bug causing non-determistic cache miss results in certain
    // situations. See the comment on `IcePreSinkCacheMissManager` for details.
    static thread_local IcePreSinkCacheMissManager<Value> pre_sink_cache_miss_manager;
    Optional<Optional<Value>> pre_sink_override =
        pre_sink_cache_miss_manager.GetResultOverride(parameters, current_operation_sequence_hash);
    if (pre_sink_override) {
      // We have an override for this cache lookup. Use this override.
      result = *pre_sink_override;
    }
  }

  return result;
}

template <typename Key, typename Value>
Hash IceDatabaseState<Key, Value>::CreatePendingImmutableDataSnapshot(
    StorageDatabase& storage_database, const IceVersionedParameters versioned_parameters) const {
  // Create an encoder. We create the snapshot in memory as the `pending_immutable_data` is not too
  // large (compared to the LRU cache).

  Hash snapshot_hash = IceEncoder<Value>::RunFunctionWithEncoder(
      versioned_parameters, [&]<typename Encoder>(Encoder& encoder) -> Hash {
        // Write the number of elements.
        encoder.template Write<std::uint64_t>(pending_immutable_data.size());

        // Write the sorted elements, as smash encoded keys then values.
        for (const auto& [key, value] : pending_immutable_data) {
          encoder.Write(key);
          encoder.Write(value);
        }

        // Then snapshot the encoded data.
        Hash snapshot = BLAKE3::HashData(encoder.GetBuffer());

        // And save it to the storage database.
        if (parameters.local_parameters.save_snapshots_to_storage_database) {
          storage_database.SetData(StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot),
                                   encoder.GetBuffer());
        }
        return snapshot;
      });

  return snapshot_hash;
}

template <typename Key, typename Value>
void IceDatabaseState<Key, Value>::LoadPendingImmutableDataSnapshot(
    StorageDatabase& storage_database, const Hash& snapshot_hash) {
  // Load the snapshot data, which must exist.
  std::string snapshot_data;
  storage_database.GetDataChecked(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), snapshot_data);

  // Read the number of elements, which must succeed.
  smash::SmashDecoder decoder{snapshot_data};
  std::uint64_t num_elements;
  RELEASE_ASSERT(decoder.TryRead(num_elements));

  // Then read each key and value, which must also succeed.
  pending_immutable_data.clear();
  for (std::size_t i = 0; i < num_elements; i++) {
    Key key;
    Value value;
    RELEASE_ASSERT(decoder.TryRead(key));
    RELEASE_ASSERT(decoder.TryRead(value));
    pending_immutable_data.emplace(key, value);
  }
}

}  // namespace somnia::ice::internal