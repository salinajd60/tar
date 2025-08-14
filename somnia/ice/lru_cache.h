#pragma once

#include "somnia/ice/common.h"
#include "somnia/ice/parameters.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/massive_hash_map.h"
#include "somnia/storage/storage_database.h"
#include <optional>
#include <shared_mutex>

namespace somnia::ice::internal {

// This uses the LRU clock second chance algorithm.
template <typename Key, typename Value>
struct ApproximateLRUCache {
  static_assert(std::is_trivially_copyable_v<Key>);
  static_assert(std::is_trivially_copyable_v<Value>);

  // This is a deterministic index for each key in the cache.
  using SlotIndex = std::uint32_t;

  ApproximateLRUCache(const IceParameters& parameters, std::uint64_t cache_size_elements);

  // Not copyable or movable, as we are internally storing iterators to the slots map.
  ApproximateLRUCache(const ApproximateLRUCache&) = delete;
  ApproximateLRUCache& operator=(const ApproximateLRUCache&) = delete;
  ApproximateLRUCache(ApproximateLRUCache&&) = delete;
  ApproximateLRUCache& operator=(ApproximateLRUCache&&) = delete;

  static constexpr std::uint64_t EstimateBytesUsedForNumElements(std::uint64_t num_elements) {
    return MassiveHashMap<Key, Value>::EstimateBytesUsedForNumElements(kSlotsMapLoadFactor,
                                                                       num_elements) +
        sizeof(typename MassiveHashMap<Key, Value>::Iterator) * num_elements;
  }

  FLATTEN FORCE_INLINE void PrefetchKey(const Key& key) const {
    slots.prefetch(key);
  }

  FLATTEN FORCE_INLINE Optional<const Value&> TryGetValueWithoutMarking(const Key& key) const {
    auto slot_it = slots.find(key);
    if (LIKELY(slot_it != slots.end())) {
      // This key is already in the cache.
      const Slot& slot = slot_it->value;
      if (UNLIKELY(slot.status == SlotStatus::TOMBSTONE)) {
        // This slot is a tombstone, so the value does not exist.
        return std::nullopt;
      }
      return slot.value;
    } else {
      return std::nullopt;
    }
  }

  FLATTEN FORCE_INLINE Optional<Value&> TryGetValue(const Key& key) {
    auto slot_it = slots.find(key);
    if (LIKELY(slot_it != slots.end())) {
      // This key is in the cache.
      Slot& slot = slot_it->value;
      if (UNLIKELY(slot.status == SlotStatus::TOMBSTONE)) {
        // This slot is a tombstone, so the value does not exist.
        return std::nullopt;
      }

      // Mark this slot as referenced.
      slot.status = SlotStatus::REFERENCED;

      // Mark the slot page as modified.
      MarkSlotAsModified(slot.slot_index);

      // And return the value.
      return slot.value;
    } else {
      // This value is not in the cache.
      return std::nullopt;
    }
  }

  Value& InsertIntoCache(const Key& key, const Value& value,
                         Optional<std::pair<Key, Value>>& evicted_value);
  void RemoveElementFromCache(const Key& key);

  std::size_t MaxCapacity() const {
    return max_capacity_mask + 1;
  }

  std::size_t NumElements() const {
    return slots.size();
  }

  void AssertCachesAreEquivalent(const ApproximateLRUCache<Key, Value>& other) const;
  LRUCacheSnapshot CreateSnapshot(StorageDatabase& storage_database,
                                  const IceVersionedParameters& versioned_parameters,
                                  bool force_full_flush_to_storage_database = false);
  void LoadSnapshot(StorageDatabase& storage_database, const LRUCacheSnapshot& snapshot,
                    IceOrderedMap<Key, Value>& overflow_data);
  bool PumpSnapshot(StorageDatabase& storage_database,
                    const IceVersionedParameters& versioned_parameters);
  static Result<Optional<Value>> GetKeyFromSnapshot(StorageDatabase& storage_database,
                                                    const LRUCacheSnapshot& snapshot,
                                                    Span<const Hash> slot_page_hashes,
                                                    const Key& key);
  void ForEachKey(FunctionView<void(const Key&)> callback) const;

private:
  enum class SlotStatus : std::uint8_t { UNREFERENCED = 0, REFERENCED = 1, TOMBSTONE = 2 };

  PACKED_STRUCT_START
  struct Slot {
    SlotStatus status = SlotStatus::UNREFERENCED;
    Value value;
    // This is deterministic and common across all nodes.
    SlotIndex slot_index;
  };
  PACKED_STRUCT_END

  struct SlotMapTraits {
    // We require iterator updates in order to update `deterministic_slot_order`.
    static constexpr bool kRequiresOnIteratorSetCallback = true;
    using HashSalt = IceLocalSalt;
    template <typename K>
    using Hasher = IceDeterministicHasher<K>;
  };

  using SlotMap = MassiveHashMap<Key, Slot, SlotMapTraits>;
  static constexpr std::size_t kSlotsMapLoadFactor = 2;
  static constexpr std::size_t kNumSlotsPerPage = 256;

  IceParameters parameters;
  // This is always 2^n - 1.
  std::size_t max_capacity_mask;
  // This is always 2^n - 1.
  std::size_t num_slot_pages_mask;
  // The actual slots are stored in a hash map.
  SlotMap slots;
  // The hash map has a non-deterministic iteration order, so we store a deterministic array of the
  // slots, as our FIFO queue.
  //
  // Instead of storing the keys, we store the actual map iterators. We guarantee these stay valid
  // because the iterators are updated when any modification to the `slots` map happens.
  std::vector<typename SlotMap::Iterator> deterministic_slot_order;
  // We split each section of `deterministic_slot_order` into "pages", each including
  // `kNumSlotsPerPage` slots. Whenever a slot is modified we set the modified bit in
  // `modified_pages`, and then the snapshotting logic knows to rehash that slot page.
  //
  // We interpret this integer as a boolean, but we keep it as a byte array to avoid the bitset
  // specialisation requiring a read-modify-write in the hot path.
  std::vector<std::uint8_t> modified_pages;
  std::vector<Hash> last_snapshot_page_hashes;
  std::size_t last_slot_index_considered_for_eviction = 0;
  std::size_t next_slot_page_index_to_pump_snapshot = 0;
  // If `index_cache_slot_positions` is set to true, we store the slot indices of all added keys
  // since the last snapshot, and flush those into an index when we take the next snapshot. This
  // allows the node to lookup a key in a previous snapshot, by loading all slot indices which this
  // key ever resided in.
  std::vector<std::pair<Key, std::size_t>> pending_inserted_slot_indices_for_index;

  void OnMapIteratorUpdated(typename SlotMap::Iterator new_iterator) {
    const Slot& slot_being_changed = new_iterator->value;
    DEBUG_ASSERT(slot_being_changed.slot_index < deterministic_slot_order.size());
    deterministic_slot_order[slot_being_changed.slot_index] = new_iterator;
  }

  void MarkSlotAsModified(std::uint64_t slot_index) {
    std::size_t slot_page_index = slot_index / kNumSlotsPerPage;
    DEBUG_ASSERT(slot_page_index < modified_pages.size());
    modified_pages[slot_page_index] = true;
  }

  // This will update `last_snapshot_page_hashes` with the hash of this page, and persist the data
  // to the storage database.
  void SnapshotSlotPage(StorageDatabase& storage_database,
                        const IceVersionedParameters& versioned_parameters,
                        std::size_t slot_page_index, bool force_full_flush_to_storage_database);
};

}  // namespace somnia::ice::internal
