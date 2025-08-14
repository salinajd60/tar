# Ice Database

Ice is a key-value store database designed to be fully deterministic in performance used to store Somnia's various world states. The Ice database mandates a fixed size `Key` and `Value` type, which can vary for each state database.

## Format Specification

The Ice Database State consists of three components:
- An in-memory Database Cache
- An in-memory Pending Immutable Data Cache
- A set of Immutable Blocks in disk.

The state snapshot has the following format:
- `uint64_t reference_iteration_id`

    A deterministic running epoch of the Ice in-memory Database Cache state. This ID is updated each time a new entry is added to the Database Cache. Any Ice value queried on an old value of `reference_iteration_id` is considered stale and must be reloaded from Ice before it can be used.

- `Hash in_memory_snapshot_hash`

    A hash of the in-memory [Database Cache](#database-cache) snapshot. 

- `Hash pending_immutable_data_snapshot_hash`
    
    A hash of the [Pending Immutable Data](#pending-immutable-data-cache) snapshot. 

- `vector<Optional<Hash>> immutable_level_blocks`
    
    A list of hashes of the [Immutable Block](#immutable-blocks) snapshots. An empty optional indicates that the Immutable Block level does not exist for this state. 

- `IceDebugRecorderSnapshot ice_debug_recorder_snapshot`

    A snapshot of the Ice Database recorder, refer [to this section](#ice-debug-recorder).

Where `Hash` is a 32-byte array. 

Each of the above `Hash` are keys which can be used to look up the Somnia blob store, which will return a byte array corresponding to the snapshot of the respective Ice Database State component. The following sections detail the format of each component's snapshot.


### Database Cache

The Ice in-memory cache implements the Second Change algorithm to approximate an LRU cache. Each key-value entry makes up a slot in the cache, and the order of slot eviction is deterministic across all Somnia nodes.

The database cache snapshot has the following format:
  - A Snapshot Header consisting of:
    - `uint64_t num_slots`
    
      The number of slots in the LRU cache. We must load this number of entries of `SnapshotPackedSlot` from this snapshot following the header. 

    - `uint64_t last_slot_index_considered_for_eviction`
    
      The next run of the second chance algorithm must begin its replacement check from this `SlotIndex` + 1.

    - `uint64_t max_capacity`
      
      The maximum number of slots in the LRU cache. Ice must not evict any entries from the cache as long as the number of slots is below `max_capacity`. It is always the case that `num_slots <= max_capacity`.

  - `num_slots` ordered entries of cache slots. Each slot entry is assigned a unique `SlotIndex` incrementing from 0. Each entry data consists of the following:
    - `Key key`

      The key data of the entry.

    - `Value value`

      The value data of the entry.

    - `uint8_t status`

      A single byte corresponding to the Second Chance algorithm flag of the slot. It can contain only the following values:
        - `0 (UNREFERENCED)`: This slot is unreferenced. It's free to be evicted on the next visit for replacement.
        - `1 (REFERENCED)`: This slot is referenced. It can be set to `UNREFERENCED` on the next visit for replacement.
        - `2 (TOMBSTONE)`: The entry that once occupied this slot has since been removed from the cache. It's free to be evicted on the next visit for replacement.

### Pending Immutable Data Cache

Database entries which are evicted from the in-memory cache are not immediately written to disk. Instead, they are staged in an in-memory storage we call Pending Immutable Data which is flushed whenever it exceeds a given size limit.

This data snapshot is formatted as a sorted list of key-value pairs containing:

- `uint64_t num_elements`

  The number of elements in Pending Immutable Data state. 

- `num_elements` entries of key-value pairs:
    - `Key key`

      The key data of the entry.

    - `Value value`

      The value data of the entry.

### Immutable Blocks

Cold database entries of Ice are stored as slot entries in immutable blocks on the disk. Each immutable block implements a bloom filter to probabilistically predict the existence of Ice key entries, parameterised by the block header.

A single immutable block snapshot has the following format:

-  A Block Header consisting of:
    - `uint64_t capacity`

        The maximum number of slots in this block level.

    - `uint64_t num_elements`

        The number of slot entries in this block following the header.

    - `array<uint8_t, 16> bloom_hash_salt_bytes`

        A deterministic hash salt used to hash a given Ice Key in the bloom filter.

    - `uint64_t bloom_bits_per_element`

        The number of bits taken up by each hash element of the bloom filter (note: this is likely to be removed in the future as it's included in the chain parameter).

- `num_elements` entries of immutable block slots, each consisting of:

    - `Key key`

      The key data of the entry.

    - `Value value`

      The value data of the entry.

    - `bool is_full`

        A boolean indicating whether the slot holds an active value. If `false`, the key stored in this slot must be considered non-existent/invalid.

### Ice Debug Recorder

Ice provides a recorder capability which records all read and write operations to the database. While this is not part of the Ice Database State in production, it is always included in Ice snapshots.

The `IceDebugRecorderSnapshot` has the following format:
- `uint64_t next_operation_index`
  
  An incrementing number denoting the index of the next recorded operation.

- `Hash current_hash`
  
  A combined running hash of all historically recorded operations. The next iteration yields a hash of `{current_hash, operation_hash}`.
