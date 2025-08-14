#pragma once

#include "ice_recording.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice_background_worker.h"
#include "somnia/ice/ice_database_state.h"
#include "somnia/ice/ice_debug_recorder.h"
#include "somnia/ice/ice_handle.h"
#include "somnia/ice/immutable_block.h"
#include "somnia/ice/immutable_block_merger.h"
#include "somnia/ice/lru_cache.h"
#include "somnia/ice/parameters.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/checkpointed_map.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include "somnia/storage/storage_database.h"
#include <optional>

namespace somnia::ice {

// An `IceHistoricalReader` is able to read values directly from an ice snapshot, without needing to
// load the full snapshot into memory. It can also have "writes" applied to it, to replay state
// since a snapshot.
//
// It requires `index_cache_slot_positions` to have been set to true, and the given snapshot to have
// been loaded on this node while using the given storage database.
template <typename Key, typename Value>
struct IceHistoricalReader {
  IceHistoricalReader(StorageDatabase& storage_database) : storage_database{storage_database} {}

  // The `IceHistoricalReader` can optionally be passed a live `IceDb`, which will be used to speed
  // up the reads if that live database so happens to have the appropriate data loaded, otherwise
  // the `IceHistoricalReader` automatically falls back to loading the correct data from the storage
  // database.
  //
  // The `IceHistoricalReader` is itself single threaded, but it can be used by a different thread
  // to the thread running this live database. The passed in database must outlive this historical
  // reader.
  void OptimiseUsingLiveDatabase(const IceDb<Key, Value>& database) {
    live_database = database;
  }

  Result<void> ResetToSnapshot(const IceSnapshot& in_snapshot) {
    // Set the snapshot.
    snapshot = in_snapshot;

    // Clear the cached pending data.
    pending_immutable_data.reset();

    // Clear the replay overlay.
    replayed_overlay.Reset();

    // Load the slot page hashes from the cache.
    {
      StorageValue raw_slot_page_hashes;
      TRY(storage_database.TryGetData(
          StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB,
                                  snapshot->cache_snapshot.slot_pages_hash),
          raw_slot_page_hashes));
      RELEASE_ASSERT(raw_slot_page_hashes.size() % sizeof(Hash) == 0);
      cache_slot_page_hashes.assign(reinterpret_cast<const Hash*>(raw_slot_page_hashes.data()),
                                    reinterpret_cast<const Hash*>(raw_slot_page_hashes.data()) +
                                        (raw_slot_page_hashes.size() / sizeof(Hash)));
    }
    return ResultOk();
  }

  // This applies a set of writes to the historical reader, which will be applied over the used
  // snapshot.
  void ReplayWrites(const IceWrites<Key, Value>& writes) {
    // Write the values into the replayed overlay.
    for (const auto& [key, value] : writes.writes) {
      replayed_overlay.Set(key, value);
    }
  }

  CheckpointedMapCheckpoint CreateReplayCheckpoint() const {
    return replayed_overlay.CreateCheckpoint();
  }

  void UnwindToReplayCheckpoint(const CheckpointedMapCheckpoint& checkpoint) {
    replayed_overlay.RevertToCheckpoint(checkpoint);
  }

  Result<Optional<Value>> GetValue(const Key& key) {
    // First look in the replayed overlay, to determine if a write has been replayed over the
    // snapshot.
    Optional<const Optional<Value>&> replay_result = replayed_overlay.Get(key);
    if (replay_result) {
      return *replay_result;
    }

    if (!snapshot) {
      // No snapshot has been loaded, and this key was not in the overlay, so we consider the world
      // to be empty.
      return std::nullopt;
    }

    // Then look for the value in the cache.
    Optional<Value> value = TRY((internal::ApproximateLRUCache<Key, Value>::GetKeyFromSnapshot(
        storage_database, snapshot->cache_snapshot, cache_slot_page_hashes, key)));
    if (value) {
      // We found the key in the cache, so the cached value is the correct result.
      return value;
    }

    // The value is not in the cache. Look in the pending immutable data.
    value = TRY(GetValueFromPendingImmutableData(key));
    if (value) {
      // We found the key in the pending immutable data.
      return value;
    }

    // The value is not in the cache or the pending immutable data. Look in each immutable block,
    // from first to last.
    for (const auto& level : snapshot->immutable_level_blocks) {
      if (!level) {
        // There is no block at this level.
        continue;
      }

      // Look for the value in this block.
      value = TRY(GetValueFromImmutableBlock(key, *level));
      if (value) {
        // We found the key in this block.
        return value;
      }
    }

    // The value does not exist.
    return std::nullopt;
  }

private:
  StorageDatabase& storage_database;
  Optional<const IceDb<Key, Value>&> live_database;
  Optional<IceSnapshot> snapshot;
  std::vector<Hash> cache_slot_page_hashes;
  Optional<IceHashedUnorderedMap<Key, Value>> pending_immutable_data;
  IceCheckpointedMap<Key, Optional<Value>> replayed_overlay;

  Result<Optional<Value>> GetValueFromPendingImmutableData(const Key& key) {
    // First ensure the pending immutable data is loaded.
    if (!pending_immutable_data) {
      // Load the snapshot data, which must exist.
      std::string snapshot_data;
      TRY(storage_database.TryGetData(
          StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB,
                                  snapshot->pending_immutable_data_snapshot_hash),
          snapshot_data));

      // Read the number of elements, which must succeed.
      smash::SmashDecoder decoder{snapshot_data};
      std::uint64_t num_elements;
      RELEASE_ASSERT(decoder.TryRead(num_elements));

      // Then read each key and value, which must also succeed.
      pending_immutable_data.emplace();
      for (std::size_t i = 0; i < num_elements; i++) {
        Key loaded_key;
        Value value;
        RELEASE_ASSERT(decoder.TryRead(loaded_key));
        RELEASE_ASSERT(decoder.TryRead(value));
        pending_immutable_data->emplace(loaded_key, value);
      }
    }

    // Then look in the cached pending immutable data for this snapshot.
    auto it = pending_immutable_data->find(key);
    if (it != pending_immutable_data->end()) {
      return it->second;
    } else {
      return std::nullopt;
    }
  }

  Result<Optional<Value>> GetValueFromImmutableBlock(const Key& key, const Hash& block_hash) const {
    if (live_database) {
      // This reader has been given a live database to optimise its immutable block reads from. Try
      // and read this key using the live immutable block for this exact block hash, if the live
      // database still has that block loaded.
      bool block_present;
      Optional<Value> value =
          live_database->TryGetValueFromImmutableBlock(block_hash, key, block_present);
      if (block_present) {
        // The live database had this block hash loaded, and `value` was read from that loaded
        // block, so no need to load from the storage database.
        return value;
      }
    }

    // The key is serialised directly.
    static_assert(traits::IsDefinitelyTriviallyComparable<Key>);
    ByteSpanConst serialised_key = StaticTypeToByteSpan(key);

    // Use this to look in this immutable block.
    Optional<std::vector<std::uint8_t>> serialised_value = TRY(
        internal::ImmutableBlock::GetValueFromBlock(storage_database, block_hash, serialised_key));
    if (serialised_value) {
      return smash::DeserialiseFromBufferChecked<Value>(*serialised_value);
    } else {
      return std::nullopt;
    }
  }
};

}  // namespace somnia::ice