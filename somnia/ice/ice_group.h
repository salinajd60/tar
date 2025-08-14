#pragma once

#include "somnia/ice/ice_background_worker.h"
#include "somnia/ice/ice_database_state.h"
#include "somnia/ice/immutable_block.h"
#include "somnia/ice/immutable_block_merger.h"
#include "somnia/ice/lru_cache.h"
#include "somnia/ice/parameters.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include "somnia/storage/storage_database.h"

namespace somnia::ice {

struct IceGroup {
  struct Snapshot {
    std::vector<IceSnapshot> database_snapshots;

    auto CollectProperties() const {
      return smash::Properties(database_snapshots);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "Snapshot(database_snapshots {})", database_snapshots);
    }
  };

  IceGroup() = default;

  NON_COPYABLE_OR_MOVABLE(IceGroup)

  void RegisterIceDb(IceDbBase& ice_db) {
    ice_dbs.emplace_back(&ice_db);
  }

  void Tick(StorageDatabase& storage_database, UnixTimestampMillis current_time,
            const Hash& random_seed) {
    // Tick the databases.
    for (auto* db : ice_dbs) {
      db->Tick(storage_database, current_time, random_seed);
    }
  }

  Hash TakeBlockingSnapshot(StorageDatabase& storage_database) {
    Snapshot snapshot;
    for (auto* db : ice_dbs) {
      snapshot.database_snapshots.emplace_back(db->TakeBlockingSnapshot(storage_database));
    }

    // Then serialise the snapshot data.
    ByteSpanConst serialised_snapshot = smash::SerialiseToBuffer(snapshot);

    // And save the snapshot data to storage.
    Hash snapshot_hash = BLAKE3::HashData(serialised_snapshot);
    storage_database.SetData(StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash),
                             serialised_snapshot);
    return snapshot_hash;
  }

  static bool EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                                    std::vector<Hash>& accessed_snapshot_blobs,
                                    StorageKeyType storage_key_type, bool disable_peer_requesting) {
    accessed_snapshot_blobs.emplace_back(snapshot_hash);
    std::string snapshot_data;
    if (!storage_database.GetOrRequestProtocolData(
            StorageKey::KeyFromHash(storage_key_type, snapshot_hash), snapshot_data,
            disable_peer_requesting)) {
      // We could not load the snapshot data.
      return false;
    }

    Snapshot snapshot;
    if (!smash::DeserialiseFromBuffer(snapshot_data, snapshot)) {
      // This is an invalid snapshot.
      spdlog::fatal("Invalid ice group snapshot: {}", StringViewToByteSpan(snapshot_data));
    }

    // Ensure data for each of the databases in this snapshot, in parallel.
    std::atomic_bool has_all_data = true;
    std::vector<std::vector<Hash>> accessed_snapshot_blobs_per_database;
    accessed_snapshot_blobs_per_database.resize(snapshot.database_snapshots.size());
    ParallelForEachOnNewThreads(
        snapshot.database_snapshots.size(), [&](std::size_t database_index) {
          if (!snapshot.database_snapshots[database_index].EnsureAllDataIsLoaded(
                  storage_database, accessed_snapshot_blobs_per_database[database_index],
                  storage_key_type, disable_peer_requesting)) {
            has_all_data = false;
          }
        });

    // And add the accessed blobs from each database.
    for (auto& accessed_blobs : accessed_snapshot_blobs_per_database) {
      accessed_snapshot_blobs.insert(accessed_snapshot_blobs.end(), accessed_blobs.begin(),
                                     accessed_blobs.end());
    }

    return has_all_data;
  }

  void LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash) {
    std::string snapshot_data;
    storage_database.GetDataChecked(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), snapshot_data);

    Snapshot snapshot;
    if (!smash::DeserialiseFromBuffer(snapshot_data, snapshot)) {
      // This is an invalid snapshot.
      spdlog::fatal("Invalid ice group snapshot: {}", StringViewToByteSpan(snapshot_data));
      return;
    }

    // Load each snapshot in parallel.
    RELEASE_ASSERT(ice_dbs.size() == snapshot.database_snapshots.size());
    ParallelForEachOnNewThreads(
        snapshot.database_snapshots.size(), [&](std::size_t database_index) {
          ice_dbs[database_index]->LoadSnapshot(storage_database,
                                                snapshot.database_snapshots[database_index]);
        });
  }

  // This combines the operation sequence hash for each database in the group.
  IceOperationSequenceHash GetOperationSequenceHash() const {
    std::vector<IceOperationSequenceHash> database_sequence_hashes;
    for (auto* db : ice_dbs) {
      database_sequence_hashes.emplace_back(db->GetOperationSequenceHash());
    }

    // We use the lower 8 bytes of the BLAKE3 hash of the operation sequence hashes, as a way to
    // combine them. The operation sequence hashes are not cryptographically safe so there is no
    // requirement to be un-forgeable here (just best effort unique).
    Hash combined_hash = smash::HashValue(database_sequence_hashes);
    IceOperationSequenceHash int_hash;
    static_assert(sizeof(int_hash) <= sizeof(combined_hash));
    memcpy(&int_hash, &combined_hash, sizeof(int_hash));
    return int_hash;
  }

private:
  std::vector<IceDbBase*> ice_dbs;
};

}  // namespace somnia::ice