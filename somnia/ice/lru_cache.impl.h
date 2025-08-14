#include "somnia/ice/common.h"
#include "somnia/ice/lru_cache.h"
#include "somnia/ice/parameters.h"
#include "somnia/lib/common_basic.h"
#include "somnia/smash/smash.h"
#include "somnia/smash/type_traits.h"

namespace somnia::ice::internal {

template <typename Key, typename Value>
ApproximateLRUCache<Key, Value>::ApproximateLRUCache(const IceParameters& parameters,
                                                     std::uint64_t cache_size_elements)
: parameters{parameters}
, max_capacity_mask{cache_size_elements - 1}
, slots{GetLocalRandomisedSalt(), kSlotsMapLoadFactor} {
  // `max_capacity` must be a power of two.
  RELEASE_ASSERT(((max_capacity_mask + 1) & max_capacity_mask) == 0 && "invalid capacity");

  // `max_capacity` must be <= the maximum slot index.
  RELEASE_ASSERT(MaxCapacity() <= std::numeric_limits<SlotIndex>::max());

  // This guarantees that this map never re-allocates.
  slots.reserve(cache_size_elements, [&](auto it) { OnMapIteratorUpdated(it); });

  // Make sure this is the case.
  slots.set_allow_resizing(false);

  // Reserve the full capacity of slot pages.
  std::size_t num_slot_pages = IntCeilDiv(cache_size_elements, kNumSlotsPerPage);

  // And find the num slot pages mask.
  RELEASE_ASSERT(IsPowerOfTwo(num_slot_pages));
  num_slot_pages_mask = num_slot_pages - 1;

  // Start with every slot page modified so that the next snapshot calculates the page hashes.
  modified_pages.resize(num_slot_pages, true);
  last_snapshot_page_hashes.resize(num_slot_pages);
}

template <typename Key, typename Value>
Value&
ApproximateLRUCache<Key, Value>::InsertIntoCache(const Key& key, const Value& value,
                                                 Optional<std::pair<Key, Value>>& evicted_value) {
  evicted_value.reset();
  DEBUG_ASSERT(!TryGetValueWithoutMarking(key));

  auto existing_it = slots.find(key);
  if (existing_it != slots.end()) {
    // A slot for this key already exists. It must be a tombstone as it is a precondition that
    // this is only called when the key is not in the cache.
    DEBUG_ASSERT(existing_it->value.status == SlotStatus::TOMBSTONE);

    // Mark it back as unreferenced, effectively adding it back into the cache.
    existing_it->value.status = SlotStatus::UNREFERENCED;
    DEBUG_ASSERT(deterministic_slot_order[existing_it->value.slot_index] == existing_it);

    // And set the new value.
    existing_it->value.value = value;
    MarkSlotAsModified(existing_it->value.slot_index);
    return existing_it->value.value;
  }

  // This key is not in the cache.
  if (slots.size() == MaxCapacity()) {
    // We must evict a key from the cache. We move through the slots to consider, evicting the
    // next slot which is unreferenced or a tombstone.
    //
    // The need for the reference bit to be clear means the slot must not have been accessed for
    // at least one full iteration of the slots.
    while (true) {
      // Move to the next slot index.
      DEBUG_ASSERT(deterministic_slot_order.size() == MaxCapacity());
      last_slot_index_considered_for_eviction =
          (last_slot_index_considered_for_eviction + 1) & max_capacity_mask;

      // Find the map iterator for this slot.
      SlotIndex slot_index_to_consider = last_slot_index_considered_for_eviction;
      auto considered_it = deterministic_slot_order[slot_index_to_consider];
      Slot& considered_slot = considered_it->value;
      DEBUG_ASSERT(considered_slot.slot_index == slot_index_to_consider);

      // Consider the slot for removal.
      if (considered_slot.status == SlotStatus::UNREFERENCED ||
          considered_slot.status == SlotStatus::TOMBSTONE) {
        if (considered_slot.status == SlotStatus::UNREFERENCED) {
          // This was a legitimate (non tombstoned) slot being removed.
          evicted_value.emplace(considered_it->key, considered_slot.value);
        }

        // We can evict this slot, re-using the same slot index for this key.
        slots.erase(considered_it, [&](auto new_it) { OnMapIteratorUpdated(new_it); });

        // And add the new key as a new slot.
        Slot new_slot;
        new_slot.value = value;
        // Entries are inserted with a non referenced bit. They will last one full cycle.
        new_slot.status = SlotStatus::UNREFERENCED;
        new_slot.slot_index = slot_index_to_consider;
        DEBUG_ASSERT(slots.size() < MaxCapacity());
        auto added_it =
            slots.insert(key, new_slot, [&](auto new_it) { OnMapIteratorUpdated(new_it); });
        DEBUG_ASSERT(deterministic_slot_order[slot_index_to_consider] == added_it);

        // This modifies this slot, so mark the slot page as modified.
        MarkSlotAsModified(slot_index_to_consider);

        if (parameters.local_parameters.index_cache_slot_positions) {
          // Queue up this insertion to be indexed when the next snapshot is taken.
          pending_inserted_slot_indices_for_index.emplace_back(key, new_slot.slot_index);
        }

        return added_it->value.value;
      } else {
        // We cannot evict this slot. Clear the referenced bit and move on.
        considered_slot.status = SlotStatus::UNREFERENCED;

        // This modifies this slot, so mark the slot page as modified.
        MarkSlotAsModified(considered_slot.slot_index);
      }
    }
  } else {
    // There is space in the cache to add a new element directly.
    Slot new_slot;
    new_slot.value = value;
    // Entries are inserted with a non referenced bit. They will last one full cycle.
    new_slot.status = SlotStatus::UNREFERENCED;
    new_slot.slot_index = deterministic_slot_order.size();
    deterministic_slot_order.emplace_back(slots.begin());
    auto added_it = slots.insert(key, new_slot, [&](auto new_it) { OnMapIteratorUpdated(new_it); });
    DEBUG_ASSERT(deterministic_slot_order[new_slot.slot_index] == added_it);

    // This modifies this slot, so mark the slot page as modified.
    MarkSlotAsModified(new_slot.slot_index);

    if (parameters.local_parameters.index_cache_slot_positions) {
      // Queue up this insertion to be indexed when the next snapshot is taken.
      pending_inserted_slot_indices_for_index.emplace_back(key, new_slot.slot_index);
    }

    return added_it->value.value;
  }
}

template <typename Key, typename Value>
void ApproximateLRUCache<Key, Value>::RemoveElementFromCache(const Key& key) {
  // We remove elements from the cache by marking their slot as a tombstone. It will be evicted
  // when it is next considered, and will not be returned with queries.
  auto it = slots.find(key);
  if (it == slots.end()) {
    // This key was already not in the cache.
    return;
  }

  // Set the slot to be a tombstone.
  it->value.status = SlotStatus::TOMBSTONE;
  MarkSlotAsModified(it->value.slot_index);
}

template <typename Key, typename Value>
void ApproximateLRUCache<Key, Value>::AssertCachesAreEquivalent(
    const ApproximateLRUCache<Key, Value>& other) const {
  RELEASE_ASSERT(deterministic_slot_order.size() == other.deterministic_slot_order.size());
  RELEASE_ASSERT(last_slot_index_considered_for_eviction ==
                 other.last_slot_index_considered_for_eviction);

  for (std::size_t slot_index = 0; slot_index < deterministic_slot_order.size(); slot_index++) {
    RELEASE_ASSERT(deterministic_slot_order[slot_index]->key ==
                   other.deterministic_slot_order[slot_index]->key);
    const Slot& our_slot = deterministic_slot_order[slot_index]->value;
    const Slot& other_slot = other.deterministic_slot_order[slot_index]->value;
    RELEASE_ASSERT(our_slot.value == other_slot.value);
    RELEASE_ASSERT(our_slot.status == other_slot.status);
    RELEASE_ASSERT(our_slot.slot_index == other_slot.slot_index);
  }
}

template <typename Key, typename Value>
LRUCacheSnapshot
ApproximateLRUCache<Key, Value>::CreateSnapshot(StorageDatabase& storage_database,
                                                const IceVersionedParameters& versioned_parameters,
                                                bool force_full_flush_to_storage_database) {
  auto start_time = RealClock::now();

  // The LRU cache snapshot is the combined hash of all slot pages. We first snapshot each "page" of
  // slots, for only the slots that we have locally, skipping any page which has not been modified
  // since the last snapshot.
  std::size_t num_slot_pages = last_snapshot_page_hashes.size();
  RELEASE_ASSERT(num_slot_pages == IntCeilDiv(MaxCapacity(), kNumSlotsPerPage));
  RELEASE_ASSERT(num_slot_pages == modified_pages.size());

  if (force_full_flush_to_storage_database) {
    // If we are forcing a full flush into the storage database, consider all slot pages as modified
    // so that they all get written into the storage database.
    for (auto& value : modified_pages) {
      value = true;
    }
  }

  std::vector<StorageKey> touched_storage_database_keys;
  touched_storage_database_keys.reserve(num_slot_pages);
  std::uint64_t num_slot_pages_snapshotted = 0;
  for (std::size_t page_index = 0; page_index < num_slot_pages; page_index++) {
    if (!modified_pages[page_index]) {
      // This page has not been modified since the last snapshot, so no need to update the slot
      // hash, but we do need to "touch" the slot data in the storage database, otherwise it will
      // not be considered part of a new snapshot, and will be eventually pruned.
      touched_storage_database_keys.emplace_back(StorageKey::KeyFromHash(
          StorageKeyType::SNAPSHOT_BLOB, last_snapshot_page_hashes[page_index]));
    } else {
      // This page has been modified since it was last snapshotted. Snapshot the page.
      SnapshotSlotPage(storage_database, versioned_parameters, page_index,
                       force_full_flush_to_storage_database);
      DEBUG_ASSERT(!modified_pages[page_index]);
      num_slot_pages_snapshotted++;
    }
  }

  // Touch the touched storage database keys in a batch.
  if (parameters.local_parameters.save_snapshots_to_storage_database ||
      force_full_flush_to_storage_database) {
    storage_database.TouchProtocolTemporaryKeys(touched_storage_database_keys);
  }

  // All of the slot page hashes are now up to date. Hash them all together. We have to hash the
  // bytes directly as the snapshot blobs are addressed by their byte hash.
  ByteSpanConst serialised_snapshot_page_hashes =
      StaticTypeSpanToByteSpan<Hash>(last_snapshot_page_hashes);
  Hash slot_pages_hash = BLAKE3::HashData(serialised_snapshot_page_hashes);

  // And save the slot page hahes to the storage database.
  if (parameters.local_parameters.save_snapshots_to_storage_database ||
      force_full_flush_to_storage_database) {
    storage_database.SetData(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, slot_pages_hash),
        serialised_snapshot_page_hashes);
  }

  if (parameters.local_parameters.index_cache_slot_positions) {
    // Add any keys which have been inserted since the last snapshot to the key index.
    for (auto [key, slot_index] : pending_inserted_slot_indices_for_index) {
      storage_database.SetSmashData<std::uint64_t>(
          StorageKey::KeyFromHash(StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX,
                                  BLAKE3::HashStaticType(key)),
          slot_index);
    }
    pending_inserted_slot_indices_for_index.clear();

    // We have added every new slot index into `ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX`, and we know we
    // have also done this for all other snapshots between the last loaded snapshot and this one, so
    // we can therefore mark this snapshot as indexed.
    storage_database.SetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS, slot_pages_hash),
        true);
  }

  // Then create the snapshot.
  LRUCacheSnapshot snapshot;
  snapshot.num_slots = deterministic_slot_order.size();
  snapshot.max_capacity = MaxCapacity();
  snapshot.last_slot_index_considered_for_eviction = last_slot_index_considered_for_eviction;
  snapshot.slot_pages_hash = slot_pages_hash;

  UnixTimestampMillis elapsed_millis = DurationToUnixMillis(RealClock::now() - start_time);
  elapsed_millis = std::max<UnixTimestampMillis>(elapsed_millis, 1);
  spdlog::info(
      "Created LRU snapshot on {} from {} elements with {} modified slot pages ({} bytes) in {} "
      "millis ({} bytes per second)",
      parameters.local_parameters.name, NumElements(), num_slot_pages_snapshotted,
      NumElements() * (sizeof(Key) + sizeof(Value)), elapsed_millis,
      (NumElements() * (sizeof(Key) + sizeof(Value)) * 1000) / elapsed_millis);
  return snapshot;
}

template <typename Key, typename Value>
void ApproximateLRUCache<Key, Value>::LoadSnapshot(StorageDatabase& storage_database,
                                                   const LRUCacheSnapshot& snapshot,
                                                   IceOrderedMap<Key, Value>& overflow_data) {
  // Find out how many slots we are going to load into this cache from this snapshot. We load in the
  // full capacity, even if that is more than the number of set slots.
  std::uint64_t capacity_to_load = std::min(snapshot.max_capacity, MaxCapacity());
  std::uint64_t num_slots_to_load = std::min(capacity_to_load, snapshot.num_slots);

  // Create the space for the local slots map. We load only the set slots into the slots map, not
  // the full capacity.
  deterministic_slot_order.clear();
  deterministic_slot_order.resize(num_slots_to_load, slots.begin());
  // We have to modulo the last slot index in the case that the snapshot contains more data than
  // this cache is configured for. This is deterministic so all nodes will agree (as all nodes will
  // have the same cache size).
  if (num_slots_to_load > 0) {
    last_slot_index_considered_for_eviction =
        snapshot.last_slot_index_considered_for_eviction % num_slots_to_load;
  } else {
    last_slot_index_considered_for_eviction = 0;
  }
  RELEASE_ASSERT(last_slot_index_considered_for_eviction < MaxCapacity());

  // Reset the slots map.
  slots = {GetLocalRandomisedSalt(), kSlotsMapLoadFactor};
  slots.reserve(MaxCapacity(), [&](auto it) { OnMapIteratorUpdated(it); });
  slots.set_allow_resizing(false);

  // Load the slot page hashes from the storage database.
  std::string raw_slot_pages_hash;
  storage_database.GetDataChecked(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot.slot_pages_hash),
      raw_slot_pages_hash);

  // This must be a list of hashes, one for each slot page of the snapshot data.
  std::uint64_t num_slot_pages_in_snapshot = IntCeilDiv(snapshot.max_capacity, kNumSlotsPerPage);
  RELEASE_ASSERT(raw_slot_pages_hash.size() == num_slot_pages_in_snapshot * sizeof(Hash));
  Span<const Hash> snapshot_slot_page_hashes{
      reinterpret_cast<const Hash*>(raw_slot_pages_hash.data()), num_slot_pages_in_snapshot};

  // Calculate how many slot pages we are going to load into cache. We load the slot pages even if
  // they are only full of empty slots (e.g. when the capacity exceeds the number of slots).
  std::uint64_t num_slot_pages_to_load = IntCeilDiv(capacity_to_load, kNumSlotsPerPage);

  // And add these into our in-memory snapshot page hash list.
  RELEASE_ASSERT(num_slot_pages_to_load <= snapshot_slot_page_hashes.size());
  last_snapshot_page_hashes.clear();
  last_snapshot_page_hashes.assign(snapshot_slot_page_hashes.begin(),
                                   snapshot_slot_page_hashes.begin() + num_slot_pages_to_load);

  // Then fill the rest with zeros (in the case that the snapshot contains less data than we have
  // capacity for).
  last_snapshot_page_hashes.resize(IntCeilDiv(MaxCapacity(), kNumSlotsPerPage));

  // And mark all pages as modified.
  RELEASE_ASSERT(modified_pages.size() == last_snapshot_page_hashes.size());
  modified_pages.clear();
  modified_pages.resize(last_snapshot_page_hashes.size(), true);

  // Then load each of the slot pages. We load all slot pages which are included in the snapshot,
  // placing any we don't load into the cache in the overflow.
  //
  // First create the list of storage keys which we need to load, so that we can load all values in
  // parallel.
  std::vector<StorageKey> slot_page_storage_keys;
  slot_page_storage_keys.reserve(snapshot_slot_page_hashes.size());
  for (const Hash& page_hash : snapshot_slot_page_hashes) {
    slot_page_storage_keys.emplace_back(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, page_hash));
  }

  // Then bulk load the snapshot pages.
  storage_database.GetDataBulk(
      slot_page_storage_keys,
      [&](std::size_t start_page_index, std::size_t,
          const std::vector<Optional<StorageValue>>& batch_raw_slot_page_data) {
        for (std::size_t index_in_batch = 0; index_in_batch < batch_raw_slot_page_data.size();
             index_in_batch++) {
          // The loads must succeed.
          RELEASE_ASSERT(batch_raw_slot_page_data[index_in_batch]);
          std::size_t page_index = start_page_index + index_in_batch;
          const StorageValue& raw_slot_page_data = *batch_raw_slot_page_data[index_in_batch];

          // Then decode and insert each of the slots locally.
          smash::SmashDecoder slots_decoder{StringViewToByteSpan(raw_slot_page_data)};
          for (std::size_t i = 0; i < kNumSlotsPerPage; i++) {
            // Decode the slot data, which must succeed.
            Key key;
            Value value;
            std::uint8_t status_byte;
            RELEASE_ASSERT(slots_decoder.TryRead(key));
            RELEASE_ASSERT(slots_decoder.TryRead(value));
            RELEASE_ASSERT(slots_decoder.TryRead(status_byte));

            std::size_t slot_index = page_index * kNumSlotsPerPage + i;
            if (slot_index >= snapshot.num_slots) {
              // This slot is passed the end of what the snapshot included. Stop.
              break;
            } else if (slot_index >= deterministic_slot_order.size() &&
                       slot_index < snapshot.num_slots) {
              if (status_byte == static_cast<std::uint8_t>(SlotStatus::TOMBSTONE)) {
                // This was a tombstone in the snapshot so no need to add it to the cache.
                continue;
              }

              // This was an included value in the snapshot which we cannot add to the cache, so add
              // it to the overflow.
              overflow_data.emplace(key, value);
            } else {
              // We are adding this slot to the cache.
              Slot new_slot;
              new_slot.value = value;
              new_slot.status = static_cast<SlotStatus>(status_byte);
              new_slot.slot_index = slot_index;

              // Then add it to our local slots map.
              auto added_it =
                  slots.insert(key, new_slot, [&](auto new_it) { OnMapIteratorUpdated(new_it); });
              RELEASE_ASSERT(deterministic_slot_order[new_slot.slot_index] == added_it);
            }
          }

          if (page_index < modified_pages.size()) {
            // Clear the modified pages bit, as we have just loaded the snapshot data for this page.
            modified_pages[page_index] = false;
          }
        }
      });

  if (parameters.local_parameters.index_cache_slot_positions) {
    // We are being asked to index the cache slot positions for each key. First see if this snapshot
    // has already been fully indexed.
    if (storage_database.HasData(StorageKey::KeyFromHash(
            StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS, snapshot.slot_pages_hash))) {
      // This snapshot is already fully indexed, no need to add the key to slot index mapping.
      return;
    }

    // Ensure that each key is in the slot index map, at this slot index. Do this via a bulk load to
    // hide the disk latency. Even the storage keys themselves do not fit into memory in this case,
    // so we run the bulk load in large batches.
    constexpr std::size_t kSlotIndexBatchSize = 1024 * 1024;
    std::vector<StorageKey> slot_index_storage_keys;
    for (std::size_t start_slot_index = 0; start_slot_index < deterministic_slot_order.size();
         start_slot_index += kSlotIndexBatchSize) {
      std::size_t end_slot_index =
          std::min(deterministic_slot_order.size(), start_slot_index + kSlotIndexBatchSize);
      std::size_t batch_size = end_slot_index - start_slot_index;

      // Load the storage keys.
      slot_index_storage_keys.resize(batch_size);
      for (std::size_t i = 0; i < batch_size; i++) {
        std::size_t slot_index = start_slot_index + i;
        slot_index_storage_keys[i] = StorageKey::KeyFromHash(
            StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX,
            BLAKE3::HashStaticType(deterministic_slot_order[slot_index]->key));
      }

      // Run the bulk load.
      storage_database.GetDataBulk(
          slot_index_storage_keys,
          [&](std::size_t from_index, std::size_t,
              const std::vector<Optional<StorageValue>>& serialised_slot_indices) {
            for (std::size_t i = 0; i < serialised_slot_indices.size(); i++) {
              std::size_t slot_index = start_slot_index + from_index + i;
              if (serialised_slot_indices[i]) {
                // This key has an existing entry in the slot index. Deserialise it to make sure its
                // the slot index we expect.
                if (smash::DeserialiseFromBufferChecked<std::uint64_t>(
                        StringViewToByteSpan(*serialised_slot_indices[i])) == slot_index) {
                  // The key already has an entry in the index for this slot index.
                  continue;
                }
              }

              // This key does not have an entry for this slot index. Add it.
              storage_database.SetSmashData(slot_index_storage_keys[from_index + i], slot_index);
            }
          });
    }

    // Flush the in-memory data of this index to disk, to be sure it is saved before we mark this
    // epoch indexed with `ICE_CACHE_INDEX_INDEXED_SNAPSHOTS`.
    storage_database.FlushInMemoryData({StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX});

    // Then mark that this snapshot has been indexed.
    storage_database.SetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS,
                                snapshot.slot_pages_hash),
        true);

    // And flush this marker, so that if the node restarts we don't re-index this epoch.
    storage_database.FlushInMemoryData({StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS});
  }
}

template <typename Key, typename Value>
Result<Optional<Value>>
ApproximateLRUCache<Key, Value>::GetKeyFromSnapshot(StorageDatabase& storage_database,
                                                    const LRUCacheSnapshot& snapshot,
                                                    Span<const Hash> slot_page_hashes,
                                                    const Key& key) {
  // First check to see if this snapshot has been indexed in our key to slot index mapping.
  if (!storage_database.HasData(StorageKey::KeyFromHash(
          StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS, snapshot.slot_pages_hash))) {
    // This snapshot has not been indexed, so we cannot load this key as we do not reliably know
    // which slot index it could be in in this snapshot.
    return ResultError();
  }

  // Iterate through all known slot indices which this key has ever held. If this node has loaded or
  // taken this snapshot before, this set should at least include the slot index for this key,
  // should it exist in the cache.
  Result<Optional<Value>> result;
  storage_database.ForEachVersionOfData(
      StorageKey::KeyFromHash(StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX,
                              BLAKE3::HashStaticType(key)),
      [&](const StorageValue& serialised_value) -> bool {
        // Deserialise the slot index.
        std::uint64_t slot_index = smash::DeserialiseFromBufferChecked<std::uint64_t>(
            StringViewToByteSpan(serialised_value));

        if (slot_index >= snapshot.num_slots) {
          // This slot is outside the range of this snapshot, so it cannot be this slot index. Keep
          // looking.
          return true;
        }

        // Calculate the slot page.
        std::uint64_t slot_page = slot_index / kNumSlotsPerPage;

        // This must be a hash in the serialised slot page hashes.
        RELEASE_ASSERT(slot_page < slot_page_hashes.size());
        Hash slot_page_hash = slot_page_hashes[slot_page];

        // Load the slot page data.
        StorageValue serialised_slot_page;
        if (!storage_database.GetData(
                StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, slot_page_hash),
                serialised_slot_page)) {
          // This page has been pruned from the database, so we cannot run this read.
          result = ResultError();
          return false;
        }

        // Then iterate through to find this key, up to the slot index.
        std::uint64_t slot_index_in_page = slot_index % kNumSlotsPerPage;
        smash::SmashDecoder slots_decoder{serialised_slot_page};
        for (std::size_t i = 0; i <= slot_index_in_page; i++) {
          Key slot_key;
          Value slot_value;
          std::uint8_t status_byte;
          RELEASE_ASSERT(slots_decoder.TryRead(slot_key));
          RELEASE_ASSERT(slots_decoder.TryRead(slot_value));
          RELEASE_ASSERT(slots_decoder.TryRead(status_byte));
          if (slot_key == key) {
            // This is our key.
            if (status_byte == static_cast<std::size_t>(SlotStatus::TOMBSTONE)) {
              // This is a tombstone, so leave the value as empty and stop looking.
              return false;
            } else {
              // This is the value.
              result = slot_value;
              return false;
            }
          }
        }

        // The key was not in this slot page. Keep looking.
        return true;
      });
  return result;
}

template <typename Key, typename Value>
bool ApproximateLRUCache<Key, Value>::PumpSnapshot(
    StorageDatabase& storage_database, const IceVersionedParameters& versioned_parameters) {
  // Remember the current cycles before we start.
  std::uint64_t cycles_at_start = GetCurrentTimeCycles();

  // Work through the next modified slot pages, and snapshot them, until we are over the time
  // budget.
  static constexpr std::size_t kMaxIterations = 16 * 1024;
  bool snapshotted_any_page = false;
  for (std::size_t i = 0; i < kMaxIterations; i++) {
    if (modified_pages[next_slot_page_index_to_pump_snapshot]) {
      // This next page to pump snapshot has been modified. Snapshot the page.
      SnapshotSlotPage(storage_database, versioned_parameters,
                       next_slot_page_index_to_pump_snapshot, false);
      snapshotted_any_page = true;
    }

    // And move to the next slot page to consider.
    next_slot_page_index_to_pump_snapshot =
        (next_slot_page_index_to_pump_snapshot + 1) & num_slot_pages_mask;

    if (cycles_at_start + parameters.local_parameters.target_maximum_cycles_per_snapshot_pump <
        GetCurrentTimeCycles()) {
      // We have been running for long enough, stop.
      break;
    }
  }

  return snapshotted_any_page;
}

template <typename Key, typename Value>
void ApproximateLRUCache<Key, Value>::ForEachKey(FunctionView<void(const Key&)> callback) const {
  for (const auto& [key, slot] : slots) {
    if (slot.status == SlotStatus::TOMBSTONE) {
      // Skip this slot as it is a tombstone.
      continue;
    }

    callback(key);
  }
}

template <typename Key, typename Value>
void ApproximateLRUCache<Key, Value>::SnapshotSlotPage(
    StorageDatabase& storage_database, const IceVersionedParameters& versioned_parameters,
    std::size_t page_index, bool force_full_flush_to_storage_database) {
  // This slot page must be modified.
  DEBUG_ASSERT(modified_pages[page_index]);

  // This slot page has been modified. Encode the slot page data using smash (encoded keys followed
  // by values). If we do not have enough slots for the page, we still encode the default values.

  IceEncoder<Value>::RunFunctionWithEncoder(
      versioned_parameters, [&]<typename Encoder>(Encoder& encoder) {
        for (std::size_t i = 0; i < kNumSlotsPerPage; i++) {
          std::size_t slot_index = page_index * kNumSlotsPerPage + i;
          if (slot_index < deterministic_slot_order.size()) {
            auto element_it = deterministic_slot_order[slot_index];
            DEBUG_ASSERT(element_it->value.slot_index == slot_index);

            // Encode the slot using smash. We encode the key, then the value, then the slot status.
            encoder.Write(element_it->key);
            encoder.Write(element_it->value.value);
            encoder.Write(static_cast<std::uint8_t>(element_it->value.status));
          } else {
            // We have reached the end of the slots, encode the default values.
            encoder.Write(Key{});
            encoder.Write(Value{});
            encoder.Write(std::uint8_t{});
          }
        }

        // And hash the page data.
        Hash page_hash = BLAKE3::HashData(encoder.GetBuffer());
        last_snapshot_page_hashes[page_index] = page_hash;

        // And save the encoded data to the storage database.
        if (parameters.local_parameters.save_snapshots_to_storage_database ||
            force_full_flush_to_storage_database) {
          storage_database.SetData(
              StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, page_hash),
              encoder.GetBuffer());
        }
      });

  // And clear the modified page bit.
  modified_pages[page_index] = false;
}

}  // namespace somnia::ice::internal