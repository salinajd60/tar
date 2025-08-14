#pragma once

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
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/function_view.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include "somnia/smash/smash.h"
#include "somnia/storage/storage_database.h"
#include <optional>

namespace somnia::ice {

struct IceDbBase {
  virtual ~IceDbBase() = default;

  virtual void Tick(StorageDatabase& storage_database, UnixTimestampMillis current_time,
                    const Hash& random_seed) = 0;
  virtual IceSnapshot TakeBlockingSnapshot(StorageDatabase& storage_database) = 0;
  // This can only be called if `EnsureDataForSnapshot` is returning true for the given snapshot,
  // meaning the appropriate data is in the blob store.
  virtual void LoadSnapshot(StorageDatabase& storage_database, const IceSnapshot& snapshot) = 0;
  virtual void DebugPrint() = 0;
  virtual const IceParameters& GetParameters() const = 0;
  virtual IceOperationSequenceHash GetOperationSequenceHash() const = 0;
  virtual void SetVersionedParameters(StorageDatabase& storage_database,
                                      const IceVersionedParameters& versioned_parameters) = 0;
};

// A fully deterministic database optimised for an in-memory working set of data.
//
// Requests to the database consumes a deterministic amount of resource, reflecting the cost of each
// query in terms of memory reads, disk pages read, and memory cache evictions.
//
// This "performance determinism" is essential as it allows the blockchain to not have to assume
// the worst case performance profile, effectively allowing orders of magnitude "hot" state accesses
// in a fixed block gas limit.
//
// Most blockchains use a standard non-deterministic blockchain such as RocksDB. Requests in RocksDB
// can range from 100ns to 500us, and there is no way to gas the user differently based on those
// requests (as it is not deterministic). This is what forces them to assume the worst case.
//
// This class holds the database itself, but you must create an IceModifier to be able to write or
// read with cache-promotions.
template <typename Key, typename Value>
struct IceDb : public IceDbBase {
  using KeyType = Key;
  using ValueType = Value;

  // Ice keys must be trivially comparable types.
  static_assert(traits::IsDefinitelyTriviallyComparable<Key>);

  // Ice values must be Smash types with encoded size known compile time (potentially given some
  // Smash version of the type). The database is therefore backwards and forwards compatible if the
  // value changes, but not the key.
  static_assert(smash::IsValidSmashType<Value>);
  static_assert(smash::VersionedSerialisedSizeKnownAtCompileTime<Value>());

  IceDb(IceParameters parameters);

  static constexpr std::uint64_t
  GetNumInMemoryCacheElementsForByteSize(std::uint64_t max_num_bytes) {
    // The number of cache elements must be a power of two.
    std::uint64_t num_cache_elements = 1;
    while (internal::ApproximateLRUCache<Key, Value>::EstimateBytesUsedForNumElements(
               num_cache_elements * 2) <= max_num_bytes) {
      num_cache_elements *= 2;
    }
    return num_cache_elements;
  }

  // This does not modify the database at all, so can be called arbitrarily on nodes (but it will
  // not cache the key if it resulted in a cache miss). This method is fully thread-safe with other
  // calls to `GetWithoutModifyingDatabase` (but not other methods).
  //
  // Note that this method is marked const, but it does actually use a local cache
  // (IceLocalImmutableBlockCache) which is modified as part of this call. We keep this as const to
  // reflect that it does not modify the "protocol" database, and it is thread-safe under a read
  // lock. The former lets us pass const references into components which are not allowed to run
  // modifying operations (e.g. API and mempool).
  FLATTEN FORCE_INLINE Optional<Value> GetWithoutModifyingDatabase(const Key& key) const {
    return EXPECT_DEBUG(
        database_state.GetWithoutModifyingDatabase(key, kDefaultNoOpResourceManager));
  }

  // This is exposed for tests which wish to assert on metrics.
  IceMetrics& GetMetrics() {
    return database_state.GetMetrics();
  }

  // The user of this database can _optionally_ "pump" the snapshot logic. This will incrementally
  // snapshot parts of the in-memory cache, which results in a faster call to
  // `TakeBlockingSnapshot`. This is completely optional, and it does not impact the actual snapshot
  // hash, so nodes do not need to call this the same number of times.
  //
  // It returns true if any incremental snapshot was made, and false if it did not run any
  // incremental snapshotting.
  bool PumpSnapshot(StorageDatabase& storage_database) {
    return database_state.PumpSnapshot(storage_database);
  }

  // We keep track of a non-cryptographic hash that is updated with every operation that can modify
  // this database. All nodes are required to run the exact same modification operations in the
  // exact same order, so if this is the case, all nodes will always agree to this value. This then
  // lets it be included in every block, as a best-effort protection against diverging operation
  // sequences.
  //
  // This is not a cryptographic hash, so it is realistically possible to have different sequences
  // of operations end up with the same hash value, but it is unlikely. The actual snapshot taken by
  // ice _is_ cryptographically safe, so will capture any divergences in database state, but this
  // hash is very likely to catch a divergence without needing to wait for the next snapshot, which
  // is helpful for debugging divergences.
  //
  // Note that it is only the _arguments_ of the modification operations which are included here
  // (e.g. the keys). The values written to the returned references are not included. This makes it
  // a helpful check against the order of ice operations, but not the values being written
  // themselves (which again will be caught by the next snapshot).
  virtual IceOperationSequenceHash GetOperationSequenceHash() const override {
    return database_state.GetOperationSequenceHash();
  }

  // These operations are considered "modifying" operations, so they must be ran in an identical
  // order to the other modifying operations on every node.
  virtual void Tick(StorageDatabase& storage_database, UnixTimestampMillis current_time,
                    const Hash& random_seed) override;
  virtual IceSnapshot TakeBlockingSnapshot(StorageDatabase& storage_database) override;
  void ChangeCacheSize(StorageDatabase& storage_database, std::uint64_t new_num_elements);

  // This is used by the `IceHistoricalReader` to attempt to use a loaded immutable block hash in
  // order to serve a cache miss read on an old snapshot. If this IceDb has the target block loaded,
  // the value will be read directly from that block, otherwise the `IceHistoricalReader` will
  // fallback to loading the relevant block data out of the storage database.
  //
  // This can be called from any thread, fully concurrently with any other method on this database.
  // `block_present` will be set to true iff the given block_hash was currently loaded and used to
  // run the read.
  Optional<Value> TryGetValueFromImmutableBlock(const Hash& block_hash, const Key& key,
                                                bool& block_present) const;

  // These operations are not "modifying" operations, so they can be arbitrarily executed on nodes.
  // LoadSnapshot of course does modify the database itself, but it does not change the result of
  // `GetOperationSequenceHash` or `TakeBlockingSnapshot` besides making them load the values from
  // the snapshot.
  virtual void LoadSnapshot(StorageDatabase& storage_database,
                            const IceSnapshot& snapshot) override;
  virtual void DebugPrint() override;
  virtual const IceParameters& GetParameters() const override;
  virtual void SetVersionedParameters(StorageDatabase& storage_database,
                                      const IceVersionedParameters& versioned_parameters) override;
  void AssertDatabasesAreEquivalent(const IceDb<Key, Value>& other) const;
  // This will fire the callback _at least once_ for each key in the database. The same key can be
  // called multiple times.
  void ForEachKey(FunctionView<void(const Key&)> callback) const;

private:
  template <typename K, typename V>
  friend struct IceModifier;

  const IceParameters parameters;
  internal::IceDatabaseState<Key, Value> database_state{parameters};
};

}  // namespace somnia::ice