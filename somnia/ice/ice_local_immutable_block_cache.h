#pragma once

#include "somnia/ice/common.h"

namespace somnia::ice::internal {

// Ice contains an LRU cache for all reads and writes _during execution_. This requires all nodes to
// run the exact same database requests, which is the case while executing committed transactions.
//
// Ice also, however, exposes a read method `GetWithoutModifyingDatabase` which can be called
// arbitrarily on the node, not needing to match other nodes. This is used when simulating
// transactions, or reading state via RPCs or any non-committed source. The implementation of
// `GetWithoutModifyingDatabase` will use the values cached in the main LRU cache, but will not
// promote a key into that cache if it was a miss (as that would diverge this node's cache with
// other nodes).
//
// To support this type of promotion outside of committed execution, we keep a separate local-only
// cache of immutable block lookups, only used during `GetWithoutModifyingDatabase`. This will
// effectively locally cache any non-execution reads which fall outside of the node's current LRU
// cache. We cache the lookups of immutable blocks instead of the latest values, to make the cache
// implementation simpler (as we don't need to handle key invalidation).
//
// We don't use this cache for standard Ice calls during committed transaction execution, as we want
// that performance to be predictable across all nodes (and a local best-effort cache would remove
// this predictability).
//
// This class is fully thread-safe (via a coarse lock). This allows `GetWithoutModifyingDatabase` to
// remain thread-safe with other calls to `GetWithoutModifyingDatabase`.
template <typename Key, typename Value>
struct IceLocalImmutableBlockCache {
  IceLocalImmutableBlockCache(const IceParameters& parameters)
  : parameters{parameters}, cache{GetLocalRandomisedSalt(), 2} {
    // This guarantees that the cache map never re-allocates. This will also force an OOM on startup
    // if this is over-allocated.
    cache.reserve(parameters.local_parameters.local_immutable_block_cache_size_elements);

    // Make sure this is the case.
    cache.set_allow_resizing(false);
  }

  Optional<Optional<Value>> TryLookupKey(const Hash& immutable_block_hash, const Key& key) {
    // Acquire the lock.
    std::lock_guard guard{cache_lock};

    // Get or assign the local block ID.
    LocalImmutableBlockId local_block_id = GetLocalImmutableBlockId(immutable_block_hash);

    // Then see if we have this lookup cached.
    auto cache_it = cache.find(CacheKey{local_block_id, key});

    if (cache_it == cache.end()) {
      // We do not have this lookup in our cache.
      return std::nullopt;
    } else {
      // We have this lookup cached. We know the value is still valid as it is scoped to an
      // immutable block (so it never changes).
      return cache_it->value;
    }
  }

  void AddLookupToCache(const Hash& immutable_block_hash, const Key& key,
                        const Optional<Value>& lookup_result) {
    // Acquire the lock.
    std::lock_guard guard{cache_lock};

    if (cache.size() >= parameters.local_parameters.local_immutable_block_cache_size_elements) {
      // The cache is at capacity. When this happens we simply clear the entire cache and start
      // again.
      ResetCache();
    }

    // Get or assign the local block ID.
    LocalImmutableBlockId local_block_id = GetLocalImmutableBlockId(immutable_block_hash);

    // Add the lookup result into our cache.
    cache.insert(CacheKey{local_block_id, key}, lookup_result);
  }

private:
  // We scope our cache to the immutable blocks which the lookups are for, but instead of storing a
  // 32-byte immutable block hash, we assign each immutable block a 2-byte incrementing index, to
  // save RAM.
  //
  // If this cache over time adds more than 2^16 unique blocks, it will reset itself (but Ice only
  // contains log(N) blocks at any given point and has a fairly slow "rollover" so this would be a
  // long time).
  using LocalImmutableBlockId = std::uint16_t;

  PACKED_STRUCT_START
  struct CacheKey {
    LocalImmutableBlockId local_block_id;
    Key key;

    bool operator==(const CacheKey&) const = default;
  };
  PACKED_STRUCT_END

  // Use the `IceDeterministicHasher` hasher for `CacheKey`.
  struct CacheMapTraits {
    static constexpr bool kRequiresOnIteratorSetCallback = false;
    using HashSalt = IceLocalSalt;
    template <typename K>
    using Hasher = IceDeterministicHasher<K>;
  };

  IceParameters parameters;
  UnorderedMap<HashableHash, LocalImmutableBlockId> immutable_block_mapping;
  MassiveHashMap<CacheKey, Optional<Value>, CacheMapTraits> cache;
  LocalImmutableBlockId next_immutable_block_id = 0;
  FastLock cache_lock;

  LocalImmutableBlockId GetLocalImmutableBlockId(const Hash& immutable_block_hash) {
    auto block_it = immutable_block_mapping.find(immutable_block_hash);
    if (block_it != immutable_block_mapping.end()) {
      // This is an existing block.
      return block_it->second;
    }

    // This is a new block.
    if (next_immutable_block_id == std::numeric_limits<LocalImmutableBlockId>::max()) {
      // We have added too many unique immutable blocks. Fully reset the cache and start again.
      ResetCache();
    }

    // Then allocate a new block ID.
    LocalImmutableBlockId local_block_id = next_immutable_block_id++;

    // And remember this mapping.
    immutable_block_mapping.emplace(immutable_block_hash, local_block_id);
    return local_block_id;
  }

  void ResetCache() {
    spdlog::info("Resetting Ice immutable block cache for {}", parameters.local_parameters.name);
    immutable_block_mapping.clear();
    cache.clear();
    next_immutable_block_id = 0;
  }
};

}  // namespace somnia::ice::internal