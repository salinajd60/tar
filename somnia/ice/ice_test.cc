#include "somnia/ice/ice.h"

#include "ice_historical_reader.h"
#include "ice_modifier.h"
#include "ice_simulator.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice_handle.h"
#include "somnia/ice/ice_implementation.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/test/common.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <vector>

using namespace somnia;
using namespace somnia::ice;

IceParameters TestIceParameters() {
  IceParameters parameters;
  parameters.local_parameters.name = "test";
  parameters.protocol_parameters.initial_in_memory_cache_size_elements = 4;
  parameters.protocol_parameters.first_level_size_before_dynamic = 4;
  // Use a horribly innefficient bloom filter in order to exercise the false positive code path.
  parameters.protocol_parameters.bloom_filter_bits_per_key = 1;
  parameters.protocol_parameters.bloom_filter_bits_per_key = 1;
  parameters.local_parameters.index_cache_slot_positions = true;
  // Delete immutable blocks within a smaller time frame to test this path during the tests.
  parameters.local_parameters.old_immutable_block_time_to_live = std::chrono::seconds(10);
  return parameters;
}

IceVersionedParameters TestIceVersionedParameters() {
  IceVersionedParameters parameters;
  parameters.num_elements_to_merge_per_second = 4;
  return parameters;
}

struct IceTest : ::testing::Test {
  using Key = std::size_t;
  using Value = std::size_t;

  IceParameters parameters = TestIceParameters();
  IceVersionedParameters versioned_parameters = TestIceVersionedParameters();
  StorageDatabase storage_database{NewTestWorkDir("ice"), {}};
  IceDb<Key, Value> database{parameters};
  IceModifier<Key, Value> modifier{database};
  UnixTimestampMillis next_tick_timestamp = 0;

  IceTest() {
    database.SetVersionedParameters(storage_database, versioned_parameters);
  }

  void TickDatabase(std::size_t num_times = 1,
                    Optional<IceDb<Key, Value>&> database_override = std::nullopt) {
    for (std::size_t i = 0; i < num_times; i++) {
      database_override.value_or(database).Tick(storage_database, next_tick_timestamp,
                                                HashFromInt(next_tick_timestamp));
      next_tick_timestamp += 1000;
    }
  }

  void ResetDatabaseTickTimestamp() {
    next_tick_timestamp = 0;
  }

  void CreateKeys(IceModifier<Key, Value>& used_modifier, std::size_t num_keys,
                  bool tick_database = true) {
    for (std::size_t i = 0; i < num_keys; i++) {
      *EXPECT(used_modifier.CreateValue(i)) = Value{i};
      if (tick_database) {
        TickDatabase();
      }
    }
  }

  void CheckAccesses(IceModifier<Key, Value>& used_modifier, std::size_t num_keys) {
    for (std::size_t i = 0; i < num_keys; i++) {
      auto value = used_modifier.GetReference(i);
      ASSERT_TRUE(value);
      ASSERT_TRUE(*value);
      ASSERT_EQ(**value, i);
    }

    for (std::size_t i = 0; i < num_keys; i++) {
      auto value = used_modifier.GetReference(i);
      ASSERT_TRUE(value);
      ASSERT_TRUE(*value);
      ASSERT_EQ(**value, i);
    }

    for (std::size_t i = 0; i < num_keys; i++) {
      auto handle = used_modifier.GetHandleView(i);
      ASSERT_EQ(***handle, i);
    }
  }
};

TEST_F(IceTest, Ice) {
  // Add the keys.
  std::size_t num_keys = 500;
  CreateKeys(modifier, num_keys);

  // Check the accesses to the database.
  CheckAccesses(modifier, num_keys);
}

TEST_F(IceTest, Simulation) {
  // Take a snapshot of the database before we start.
  IceSnapshot start_snapshot = database.TakeBlockingSnapshot(storage_database);
  IceOperationSequenceHash start_operation_hash = database.GetOperationSequenceHash();

  // Start the modifier in simulation mode.
  modifier.Reset(true);

  // Add the keys, without ticking the underlying database.
  std::size_t num_keys = 500;
  CreateKeys(modifier, num_keys, false);

  // Check the accesses to the simulator.
  CheckAccesses(modifier, num_keys);

  // Verify the database has not been modified.
  ASSERT_EQ(start_operation_hash, database.GetOperationSequenceHash());

  // The snapshots should be identical besides the operation sequence hash (which will be different
  // in the new database due to taking the new snapshot being a modifying operation).
  IceSnapshot new_snapshot = database.TakeBlockingSnapshot(storage_database);
  new_snapshot.operation_sequence_hash = start_snapshot.operation_sequence_hash;
  ASSERT_EQ(start_snapshot, new_snapshot);
}

TEST_F(IceTest, IceSimulatorNonSimulated) {
  // Take a snapshot of the database before we start.
  IceSnapshot start_snapshot = database.TakeBlockingSnapshot(storage_database);
  IceOperationSequenceHash start_operation_hash = database.GetOperationSequenceHash();

  // Start the modifier without simulating.
  modifier.Reset(false);

  // Add the keys.
  std::size_t num_keys = 500;
  CreateKeys(modifier, num_keys);

  // Check the accesses.
  CheckAccesses(modifier, num_keys);

  // Verify the database has been modified.
  ASSERT_NE(start_operation_hash, database.GetOperationSequenceHash());
  ASSERT_NE(start_snapshot, database.TakeBlockingSnapshot(storage_database));
}

TEST_F(IceTest, ModifierCheckpoints) {
  // Start the modifier without simulating.
  modifier.Reset(false);

  // Add the keys, checkpointing the modifier along the way.
  std::size_t num_keys = 500;
  std::vector<IceModifierCheckpoint> checkpoint_before_writes;
  for (std::size_t i = 0; i < num_keys; i++) {
    checkpoint_before_writes.emplace_back(modifier.CreateCheckpoint());

    // Create the value.
    modifier.CreateValue(i).value();

    // And set it to the correct value.
    **modifier.GetReference(i) = i;
  }

  // Check the accesses.
  CheckAccesses(modifier, num_keys);

  // Revert the access log to before the 11th write.
  modifier.RevertToCheckpoint(checkpoint_before_writes[10]);

  // Verify the values have been reverted.
  for (std::size_t i = 0; i < num_keys; i++) {
    auto value = *modifier.GetReference(i);
    if (i < 10) {
      ASSERT_TRUE(value);
      ASSERT_EQ(*value, i);
    } else {
      ASSERT_FALSE(value);
    }
  }

  // Remake the values that were reverted.
  for (std::size_t i = 10; i < num_keys; i++) {
    // Create the value.
    modifier.CreateValue(i).value();

    // And set it to the correct value.
    **modifier.GetReference(i) = i;
  }

  // Check the accesses.
  CheckAccesses(modifier, num_keys);

  // Check the recording from the modifier. This should show that all accessed keys did not exist
  // before the access log started.
  IceRecording<Key, Value> recording;
  modifier.CreateRecording(recording);
  ASSERT_EQ(recording.values_before_recording.size(), num_keys);
  for (std::size_t i = 0; i < num_keys; i++) {
    ASSERT_FALSE(recording.values_before_recording.at(i));
  }

  // Reset the modifier.
  modifier.Reset(false);

  // Make another write to 5 keys.
  for (std::size_t i = 0; i < 5; i++) {
    **modifier.GetReference(i) = 1000 + i;
  }

  // Get the recording again. This time it should show the previous value of these 5 keys.
  modifier.CreateRecording(recording);
  ASSERT_EQ(recording.values_before_recording.size(), 5);
  for (std::size_t i = 0; i < 5; i++) {
    ASSERT_EQ(recording.values_before_recording.at(i), Optional(i));
  }
}

TEST_F(IceTest, HandleModificationAfterIceModifierCheckpoint) {
  // Start the modifier without simulating.
  modifier.Reset(false);

  // Add some keys.
  for (std::size_t i = 0; i < 10; i++) {
    *EXPECT(modifier.CreateValue(i)) = i;
  }

  // Create a checkpoint before we start changing the keys.
  IceModifierCheckpoint starting_checkpoint = modifier.CreateCheckpoint();

  // Get a handle to one of the keys.
  Key key = 5;
  auto handle = EXPECT(modifier.GetHandleView(key)).value_checked();

  // Make a change to the value.
  *handle = 100;

  // Take a checkpoint.
  IceModifierCheckpoint checkpoint = modifier.CreateCheckpoint();

  // Change the value using a handle retrieved before the checkpoint was taken.
  *handle = 200;

  // Make sure the value is correct.
  ASSERT_EQ(database.GetWithoutModifyingDatabase(5).value_checked(), 200);

  // Create another handle within this checkpoint frame.
  Key inner_key = 8;
  auto inner_handle = EXPECT(modifier.GetHandleView(inner_key)).value_checked();

  // And use this to change this value.
  *inner_handle = 500;

  // Revert to the checkpoint.
  modifier.RevertToCheckpoint(checkpoint);

  // The values should have been reverted to before the checkpoint.
  ASSERT_EQ(database.GetWithoutModifyingDatabase(5).value_checked(), 100);
  ASSERT_EQ(database.GetWithoutModifyingDatabase(8).value_checked(), 8);

  // Then use the handle from the inner checkpoint frame to change the value again.
  *inner_handle = 1000;
  ASSERT_EQ(database.GetWithoutModifyingDatabase(8).value_checked(), 1000);

  // Then revert to the starting checkpoint.
  modifier.RevertToCheckpoint(starting_checkpoint);

  // The inner value should have its write reverted.
  ASSERT_EQ(database.GetWithoutModifyingDatabase(8).value_checked(), 8);
}

TEST_F(IceTest, OperationSequenceHash) {
  // Keep track of the operation sequence hash between each operation.
  IceOperationSequenceHash current_hash = database.GetOperationSequenceHash();

  // Add a value.
  Key key = 0;
  **modifier.CreateValue(key) = 0;

  // The operation hash should be different.
  ASSERT_NE(current_hash, database.GetOperationSequenceHash());
  current_hash = database.GetOperationSequenceHash();

  // Read an existing value without modifying the cache.
  ALLOW_UNUSED(database.GetWithoutModifyingDatabase(0));

  // The operation hash should be the same.
  ASSERT_EQ(current_hash, database.GetOperationSequenceHash());

  // Read a non-existent value without modifying the cache.
  ALLOW_UNUSED(database.GetWithoutModifyingDatabase(1));

  // The operation hash should be the same.
  ASSERT_EQ(current_hash, database.GetOperationSequenceHash());

  // Pump the snapshot logic.
  database.PumpSnapshot(storage_database);

  // The operation hash should be the same.
  ASSERT_EQ(current_hash, database.GetOperationSequenceHash());

  // Prefetch a key.
  modifier.PrefetchKey(0);

  // The operation hash should be the same.
  ASSERT_EQ(current_hash, database.GetOperationSequenceHash());

  // Read an existing value, modifying the cache.
  EXPECT(modifier.GetReference(0));

  // The operation hash should be different.
  ASSERT_NE(current_hash, database.GetOperationSequenceHash());
  current_hash = database.GetOperationSequenceHash();

  // Add another value.
  Key other_key = 1;
  **modifier.CreateValue(other_key) = 1;

  // The operation hash should be different.
  ASSERT_NE(current_hash, database.GetOperationSequenceHash());
  current_hash = database.GetOperationSequenceHash();

  // Tick the database.
  database.Tick(storage_database, 1, HashFromInt(2));

  // The operation hash should be different.
  ASSERT_NE(current_hash, database.GetOperationSequenceHash());
  current_hash = database.GetOperationSequenceHash();

  // Take a snapshot.
  auto snapshot = database.TakeBlockingSnapshot(storage_database);

  // The operation hash should be different.
  ASSERT_NE(current_hash, database.GetOperationSequenceHash());
  current_hash = database.GetOperationSequenceHash();

  // Load the snapshot.
  database.LoadSnapshot(storage_database, snapshot);

  // The operation hash should be the same.
  ASSERT_EQ(current_hash, database.GetOperationSequenceHash());
}

TEST_F(IceTest, Snapshot) {
  std::size_t num_values = 500;

  // Write some values.
  CreateKeys(modifier, num_values);

  // Create a snapshot.
  IceSnapshot snapshot = database.TakeBlockingSnapshot(storage_database);

  // Create another database with the same blob store.
  IceDb<Key, Value> other_database{parameters};
  IceModifier other_modifier{other_database};
  other_database.SetVersionedParameters(storage_database, versioned_parameters);

  // And load the snapshot.
  other_database.LoadSnapshot(storage_database, snapshot);

  database.DebugPrint();
  other_database.DebugPrint();
  database.AssertDatabasesAreEquivalent(other_database);

  for (std::size_t i = 0; i < num_values / 2; i++) {
    auto value = database.GetWithoutModifyingDatabase(i);
    auto other_value = database.GetWithoutModifyingDatabase(i);
    ASSERT_TRUE(value);
    ASSERT_TRUE(other_value);
    ASSERT_EQ(*value, i);
    ASSERT_EQ(*other_value, i);
  }

  database.AssertDatabasesAreEquivalent(other_database);

  // Then snapshot both databases, the result should be identical.
  ASSERT_EQ(database.TakeBlockingSnapshot(storage_database),
            other_database.TakeBlockingSnapshot(storage_database));

  // Add some more values to both databases.
  for (std::size_t i = 0; i < num_values; i++) {
    Key key = num_values + i;
    **modifier.CreateValue(key) = num_values + i;
    database.Tick(storage_database, i * 1000, HashFromInt(i));
    **other_modifier.CreateValue(key) = num_values + i;
    other_database.Tick(storage_database, i * 1000, HashFromInt(i));
  }

  // Ensure they have the same snapshot.
  ASSERT_EQ(database.TakeBlockingSnapshot(storage_database),
            other_database.TakeBlockingSnapshot(storage_database));
}

TEST_F(IceTest, PumpedSnapshot) {
  std::size_t num_values = 500;

  // Create two databases.
  IceDb<Key, Value> database_a{parameters};
  IceModifier modifier_a{database_a};
  IceDb<Key, Value> database_b{parameters};
  IceModifier modifier_b{database_b};
  database_a.SetVersionedParameters(storage_database, versioned_parameters);
  database_b.SetVersionedParameters(storage_database, versioned_parameters);

  // Write some values into both.
  CreateKeys(modifier_a, num_values);
  CreateKeys(modifier_b, num_values);

  // Pump the snapshot only on database a.
  for (std::size_t i = 0; i < 500; i++) {
    database_a.PumpSnapshot(storage_database);
  }

  // Snapshot both databases.
  IceSnapshot snapshot_a = database_a.TakeBlockingSnapshot(storage_database);
  IceSnapshot snapshot_b = database_b.TakeBlockingSnapshot(storage_database);

  // These must be equal.
  ASSERT_EQ(snapshot_a, snapshot_b);
}

TEST_F(IceTest, LocalImmutableBlockCache) {
  // Write keys to the database way past the cache size.
  CreateKeys(modifier, parameters.protocol_parameters.initial_in_memory_cache_size_elements * 10);

  // Tick a number of times to make sure the immutable block has time to be created.
  for (std::size_t i = 0; i < 100; i++) {
    TickDatabase();
  }

  // Reset the block read metric to just measure the reads below.
  database.GetMetrics().num_immutable_block_reads.SetUnsafe(0);

  // The first key should be out of the LRU cache. Look it up 100 times.
  for (std::size_t i = 0; i < 100; i++) {
    auto value = database.GetWithoutModifyingDatabase(0);
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, 0);
  }

  // All but the first read should be cached using the `IceLocalImmutableBlockCache`. The number of
  // immutable block reads should be < 10 to reflect its a single read which may hit multiple
  // blocks.
  ASSERT_LT(database.GetMetrics().num_immutable_block_reads.Get(), 10);

  // All values should return the correct value.
  for (std::size_t i = 0;
       i < parameters.protocol_parameters.initial_in_memory_cache_size_elements * 10; i++) {
    auto value = database.GetWithoutModifyingDatabase(i);
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }
}
TEST_F(IceTest, ReadAfterOutOfGas) {
  // This test is a repro of a bug in the ice cache miss logic, which occured in the following
  // situation:
  //
  // * Key A results in a cache miss and calls `GetOutOfCacheKey`.
  // * This goes through the levels, and does a disk read on say level 2. It then gets to a next
  //   level, say 4, and runs out of gas.
  // * This causes this early out to be hit:
  //   https://github.com/improbable/somnia/blob/1e56db7a9252d61a1694e58be7544072944d7c62/somnia/ice/ice_database_state.impl.h#L372
  // * BUT the disk read from the previous level is still scheduled into ` async_file_reader` .
  // * Key B later has a cache miss. It goes through the levels, and doesn't make any disk reads.
  // * It then hits Execute in
  //   https://github.com/improbable/somnia/blob/1e56db7a9252d61a1694e58be7544072944d7c62/somnia/ice/ice_database_state.impl.h#L410
  // * This runs the disk read from Key A, firing that callback.
  // * This causes Ice to return the value of Key A for Key B. An error.

  // Create a database with very good bloom filters, so that we are only hitting disk for levels
  // containing each key. This is required for this test.
  IceParameters parameters = TestIceParameters();
  parameters.protocol_parameters.bloom_filter_bits_per_key = 50;
  IceDb<Key, Value> test_database{parameters};
  IceModifier test_modifier{test_database};
  test_database.SetVersionedParameters(storage_database, versioned_parameters);

  // Add 500 keys, so that most are out of cache. We tick the database many times each iteration to
  // make sure the immutable level flushes finish before we move on to the next key. This results in
  // multiple different immutable levels, which is required by this test.
  std::size_t num_keys = 500;
  for (std::size_t i = 0; i < num_keys; i++) {
    **test_modifier.CreateValue(i) = i;
    TickDatabase(1000, test_database);
  }

  // Then create new values for the same keys, so that versions of each key live in multiple
  // different levels.
  for (std::size_t i = 0; i < num_keys; i++) {
    **test_modifier.GetReference(i) = 10000 + i;
    TickDatabase(1000, test_database);
  }

  // Then run a read of a key which is now in multiple immutable block levels, but with only enough
  // gas to run one disk read. This should schedule a read on one level, and then run out of gas.
  TestGasResourceManager resource_manager{TestGasResourceManager::kGasPerDiskRead};
  auto read_result = test_modifier.GetReference(490, resource_manager);

  // This must have ran out of gas.
  ASSERT_FALSE(read_result);

  // We then run a read for a value which does not exist, expecting this to be the case. We have to
  // use a `TestGasResourceManager` to call the same templated GetReference instance, so the async
  // file reader is re-used.
  resource_manager = TestGasResourceManager{kMaxPossibleGas};
  ASSERT_FALSE(EXPECT(test_modifier.GetReference(num_keys + 1, resource_manager)));
}

TEST_F(IceTest, ImmutableBlockMerge) {
  // Create a block from a large number of in-memory items.
  IceOrderedMap<Key, Value> first_items;
  for (std::size_t i = 0; i < 16 * 1024; i++) {
    first_items[i] = i;
  }
  auto first_block = internal::ImmutableBlockMerger<Key, Value>::MergeBlocks(
      parameters, versioned_parameters, storage_database, first_items, {}, ZeroHash());

  // Make sure all values are correct.
  for (auto [key, value] : first_items) {
    Optional<Value> result;
    auto serialised_result = first_block.Get(StaticTypeToByteSpan(key));
    if (serialised_result) {
      result = smash::DeserialiseFromBufferChecked<Value>(*serialised_result);
    }
    ASSERT_TRUE(result);
    ASSERT_EQ(*result, value);
  }

  // Create another block with the same keys but different values, and merge with the first block.
  IceOrderedMap<Key, Value> second_items;
  for (std::size_t i = 0; i < 16 * 1024; i++) {
    second_items[i] = 10000 + i;
  }
  auto second_block = internal::ImmutableBlockMerger<Key, Value>::MergeBlocks(
      parameters, versioned_parameters, storage_database, second_items, {&first_block}, ZeroHash());

  // Make sure all values are correct.
  for (auto [key, value] : second_items) {
    Optional<Value> result;
    auto serialised_result = second_block.Get(StaticTypeToByteSpan(key));
    if (serialised_result) {
      result = smash::DeserialiseFromBufferChecked<Value>(*serialised_result);
    }
    ASSERT_TRUE(result);
    ASSERT_EQ(*result, value);
  }

  // Make sure non-existent keys are correct.
  for (std::size_t i = 0; i < 100; i++) {
    Optional<Value> result;
    Key key = (1ull << 30) + i;
    auto serialised_result = second_block.Get(StaticTypeToByteSpan(key));
    if (serialised_result) {
      result = smash::DeserialiseFromBufferChecked<Value>(*serialised_result);
    }
    ASSERT_FALSE(result);
  }
}

TEST_F(IceTest, BackwardsAndForwardsCompatible) {
  // This represents the old type of a value, before it has been "upgraded".
  struct OldValue {
    std::uint64_t a;

    auto CollectProperties() const {
      return smash::Properties(a);
    }

    bool operator==(const OldValue&) const = default;
  };

  // This represents the upgraded type of the value, say after an updated protocol version.
  struct NewValue {
    std::uint64_t a;
    std::uint64_t b = 5;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }

    bool operator==(const NewValue&) const = default;
  };

  // Create a database with the old type.
  IceDb<Key, OldValue> old_database{parameters};
  IceModifier old_modifier{old_database};

  // Create the old values.
  for (std::size_t i = 0; i < 500; i++) {
    **old_modifier.CreateValue(i) = OldValue{i};
    TickDatabase();
  }

  // Then take a snapshot.
  auto snapshot = old_database.TakeBlockingSnapshot(storage_database);

  // Then create the new database, with the upgraded value type.
  IceDb<Key, NewValue> new_database{parameters};
  IceModifier new_modifier{new_database};

  // And load the snapshot.
  new_database.LoadSnapshot(storage_database, snapshot);

  // The values should have been upgraded correctly.
  for (std::size_t i = 0; i < 500; i++) {
    Optional<NewValue&> value = EXPECT(new_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(value->a, i);
    ASSERT_EQ(value->b, 5);
  }

  // Then change the values in the new database.
  for (std::size_t i = 0; i < 500; i++) {
    Optional<NewValue&> value = EXPECT(new_modifier.GetReference(i));
    value->a = 1000 + i;
    value->b = 1000000 + i;
  }

  // Then take a snapshot on the new database.
  auto new_snapshot = new_database.TakeBlockingSnapshot(storage_database);

  // Then load this snapshot onto the old database.
  old_database.LoadSnapshot(storage_database, new_snapshot);

  // Then make sure the values were updated in the old database (i.e. the snapshot is backwards
  // compatible).
  for (std::size_t i = 0; i < 500; i++) {
    Optional<OldValue&> value = EXPECT(old_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(value->a, 1000 + i);
  }
}

TEST_F(IceTest, GrowingCacheSize) {
  // Create a database with 512 elements in the cache.
  IceParameters small_parameters = parameters;
  small_parameters.protocol_parameters.initial_in_memory_cache_size_elements = 512;
  IceDb<Key, Value> small_database{small_parameters};
  IceModifier small_modifier{small_database};
  small_database.SetVersionedParameters(storage_database, versioned_parameters);

  // Create 2000 elements, which will be split across the cache and the disk.
  for (std::size_t i = 0; i < 2000; i++) {
    **small_modifier.CreateValue(i) = i;
    TickDatabase();
  }

  // Then take a snapshot.
  auto snapshot = small_database.TakeBlockingSnapshot(storage_database);

  // Then create another database with a cache size of 1024.
  IceParameters large_parameters = parameters;
  large_parameters.protocol_parameters.initial_in_memory_cache_size_elements = 1024;
  IceDb<Key, Value> large_database{large_parameters};
  IceModifier large_modifier{large_database};
  large_database.SetVersionedParameters(storage_database, versioned_parameters);

  // And load the snapshot.
  large_database.LoadSnapshot(storage_database, snapshot);

  // And expect all the values to be present.
  for (std::size_t i = 0; i < 2000; i++) {
    Optional<Value&> value = EXPECT(large_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }

  // Change the original database cache size dynamically.
  small_database.ChangeCacheSize(storage_database, 1024);

  // And expect all the values to still be present.
  for (std::size_t i = 0; i < 2000; i++) {
    Optional<Value&> value = EXPECT(small_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }
}

TEST_F(IceTest, ShrinkingCacheSize) {
  // Create a database with 1024 elements in the cache.
  IceParameters large_parameters = parameters;
  large_parameters.protocol_parameters.initial_in_memory_cache_size_elements = 1024;
  IceDb<Key, Value> large_database{large_parameters};
  IceModifier large_modifier{large_database};
  large_database.SetVersionedParameters(storage_database, versioned_parameters);

  // Create 2000 elements, which will be split across the cache and the disk.
  for (std::size_t i = 0; i < 2000; i++) {
    **large_modifier.CreateValue(i) = i;
    TickDatabase();
  }

  // Then take a snapshot.
  auto snapshot = large_database.TakeBlockingSnapshot(storage_database);

  // Then create another database with a cache size of 512.
  IceParameters small_parameters = parameters;
  small_parameters.protocol_parameters.initial_in_memory_cache_size_elements = 512;
  IceDb<Key, Value> small_database{small_parameters};
  IceModifier small_modifier{small_database};
  small_database.SetVersionedParameters(storage_database, versioned_parameters);

  // And load the snapshot.
  small_database.LoadSnapshot(storage_database, snapshot);

  // And expect all the values to be present.
  for (std::size_t i = 0; i < 2000; i++) {
    Optional<Value&> value = EXPECT(small_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }

  // Change the original database cache size dynamically.
  large_database.ChangeCacheSize(storage_database, 512);

  // And expect all the values to still be present.
  for (std::size_t i = 0; i < 2000; i++) {
    Optional<Value&> value = EXPECT(large_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }
}

TEST_F(IceTest, Recording) {
  // Create the keys, which will place most into the LSM tree.
  std::size_t num_keys = 500;
  for (std::size_t i = 0; i < num_keys; i++) {
    TestGasResourceManager resource_manager;
    *EXPECT(modifier.CreateValue(i, resource_manager)) = i;

    // This must consume the gas for exactly one cache insertion. The IceSimulator assumes this is
    // always the case when creating a value.
    ASSERT_EQ(TestGasResourceManager::kGasPerCacheInsertion, resource_manager.GetGasConsumed());

    // Tick the database to send the values out of cache.
    TickDatabase();
  }

  // Start the modifier without simulating.
  modifier.Reset(false);

  // Read all keys using the modifier, remembering the gas consumed by each read.
  std::vector<std::uint64_t> gas_per_key;
  for (std::size_t i = 0; i < num_keys; i++) {
    TestGasResourceManager resource_manager;
    auto value = modifier.GetReference(i, resource_manager);
    ASSERT_TRUE(value);
    ASSERT_TRUE(*value);
    ASSERT_EQ(**value, i);

    // This should have consumed non-zero gas for all keys, as none will be in cache as we scan
    // through.
    ASSERT_GT(resource_manager.GetGasConsumed(), 0);
    gas_per_key.emplace_back(resource_manager.GetGasConsumed());
  }

  // Then read 100 different non-existent keys, each 10 times. Most of these will end up hitting
  // disk because these tests use a very innefficient bloom filter setup.
  //
  // This tests the fact that the 10 repeated reads will all consume disk read gas, and the replay
  // should simulate all of them.
  for (std::size_t i = 0; i < 100; i++) {
    for (std::size_t j = 0; j < 10; j++) {
      TestGasResourceManager resource_manager;
      auto value = EXPECT(modifier.GetReference(10000 + i, resource_manager));
      ASSERT_FALSE(value);
      gas_per_key.emplace_back(resource_manager.GetGasConsumed());
    }
  }

  // Then create a recording from the modifier.
  IceRecording<Key, Value> recording;
  modifier.CreateRecording(recording);

  // Then change all of the values.
  for (std::size_t i = 0; i < num_keys; i++) {
    *EXPECT(modifier.GetReference(i)) = 10000 + i;
  }

  // Then create all of the non-existent keys which we accessed.
  for (std::size_t i = 0; i < 100; i++) {
    std::uint64_t key = 10000 + i;
    *EXPECT(modifier.CreateValue(key)) = i;
  }

  // Then read some random keys in order to change the cache layout before the replay. This tests
  // that the replayed gas matches the cache layout when the recording was created.
  EXPECT(modifier.GetReference(100));
  EXPECT(modifier.GetReference(200));
  EXPECT(modifier.GetReference(300));
  EXPECT(modifier.GetReference(400));

  // Then create a new "replay" modifier.
  IceModifier replay_modifier{database};
  replay_modifier.Reset(true);

  // And install the recording.
  replay_modifier.InstallRecording(recording);

  // Then read all keys again. The values and the gas consumed must match exactly what was there
  // before.
  for (std::size_t i = 0; i < num_keys; i++) {
    TestGasResourceManager resource_manager;
    auto value = replay_modifier.GetReference(i, resource_manager);
    ASSERT_TRUE(value);
    ASSERT_TRUE(*value);
    ASSERT_EQ(**value, i);
    ASSERT_EQ(resource_manager.GetGasConsumed(), gas_per_key[i]);
  }

  // Then read all of the original non-existent keys, expecting them to not be present and the gas
  // to also match.
  std::size_t next_gas_index = num_keys;
  for (std::size_t i = 0; i < 100; i++) {
    for (std::size_t j = 0; j < 10; j++) {
      TestGasResourceManager resource_manager;
      auto value = EXPECT(replay_modifier.GetReference(10000 + i, resource_manager));
      ASSERT_FALSE(value);
      ASSERT_EQ(resource_manager.GetGasConsumed(), gas_per_key[next_gas_index++]);
    }
  }
}

TEST_F(IceTest, IceHistoricalReader) {
  // Add keys to the database, such that they fall out of the cache.
  std::uint64_t num_keys = 500;
  for (std::size_t i = 0; i < num_keys; i++) {
    // Create the value.
    *EXPECT(modifier.CreateValue(i)) = i;

    // Tick the database to send the values out of cache.
    TickDatabase();
  }

  // Then take a snapshot.
  IceSnapshot first_snapshot = database.TakeBlockingSnapshot(storage_database);

  // Then add more keys.
  for (std::size_t i = 0; i < num_keys; i++) {
    // Create the value.
    *EXPECT(modifier.GetReference(i)) = 10000 + i;

    // Tick the database to send the values out of cache.
    TickDatabase();
  }

  // Then take another snapshot.
  IceSnapshot second_snapshot = database.TakeBlockingSnapshot(storage_database);

  // Create a historical reader.
  IceHistoricalReader<Key, Value> historical_reader{storage_database};

  // Load the first snapshot.
  EXPECT(historical_reader.ResetToSnapshot(first_snapshot));

  // And read the values.
  for (std::size_t i = 0; i < num_keys; i++) {
    Optional<Value> value = EXPECT(historical_reader.GetValue(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }

  // Load the second snapshot.
  EXPECT(historical_reader.ResetToSnapshot(second_snapshot));

  // And read the values.
  for (std::size_t i = 0; i < num_keys; i++) {
    Optional<Value> value = EXPECT(historical_reader.GetValue(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, 10000 + i);
  }

  // Then use the live database to optimise the reads for this historical reader.
  historical_reader.OptimiseUsingLiveDatabase(database);

  // And make sure we get the same results.
  for (std::size_t i = 0; i < num_keys; i++) {
    Optional<Value> value = EXPECT(historical_reader.GetValue(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, 10000 + i);
  }

  // Then load the first snapshot. Although we are optimising reads with the live database, reading
  // these values should not hit the optimised path for most reads as the immutable blocks will have
  // changed in the live database.
  EXPECT(historical_reader.ResetToSnapshot(first_snapshot));
  for (std::size_t i = 0; i < num_keys; i++) {
    Optional<Value> value = EXPECT(historical_reader.GetValue(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }

  // Replay some writes on top of the historical reader, taking a checkpoint before we apply it.
  IceWrites<Key, Value> replayed_writes;
  replayed_writes.writes.emplace_back(50, 100000);
  auto replay_checkpoint = historical_reader.CreateReplayCheckpoint();
  historical_reader.ReplayWrites(replayed_writes);

  // And expect this to be applied.
  ASSERT_EQ(EXPECT(historical_reader.GetValue(50)).value_checked(), 100000);

  // Then unwind the replay.
  historical_reader.UnwindToReplayCheckpoint(replay_checkpoint);

  // And expect the key to be back to what it was before.
  ASSERT_EQ(EXPECT(historical_reader.GetValue(50)).value_checked(), 50);

  // Create a modifier using this historical reader.
  IceModifier historical_modifier{historical_reader};
  historical_modifier.Reset(true);

  // And read the values.
  for (std::size_t i = 0; i < num_keys; i++) {
    Optional<Value&> value = EXPECT(historical_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, i);
  }
  ASSERT_FALSE(historical_modifier.AnyReadFailedHistoricalReader());

  // Create another database to take a different snapshot, into a different storage database.
  StorageDatabase other_storage_database{NewTestWorkDir("ice"), {}};
  IceDb<Key, Value> other_database{parameters};
  IceModifier other_modifier{other_database};
  std::size_t key = 1;
  *EXPECT(other_modifier.CreateValue(key)) = 100;
  IceSnapshot different_snapshot = other_database.TakeBlockingSnapshot(other_storage_database);

  // Then attempt to load this snapshot into the historical reader, which is using the first storage
  // database. This should fail.
  ASSERT_FALSE(historical_reader.ResetToSnapshot(different_snapshot));

  // Manually add the snapshot's page hashes so that we can test the snapshot reset succeeding but
  // then the simulator missing state when it goes to simulate a transaction.
  StorageKey storage_key = StorageKey::KeyFromHash(
      StorageKeyType::SNAPSHOT_BLOB, different_snapshot.cache_snapshot.slot_pages_hash);
  storage_database.SetData(storage_key, other_storage_database.GetDataChecked(storage_key));

  // Then load the snapshot again, this should now succeed despite most of the snapshot still
  // missing from the storage database.
  ASSERT_TRUE(historical_reader.ResetToSnapshot(different_snapshot));

  // Then try and read the simulated values. These should return the default value as the snapshot
  // cannot be read, but set the `AnyReadFailedHistoricalReader` flag.
  historical_modifier.Reset(true);
  for (std::size_t i = 0; i < num_keys; i++) {
    Optional<Value&> value = EXPECT(historical_modifier.GetReference(i));
    ASSERT_TRUE(value);
    ASSERT_EQ(*value, Value());
  }

  // And the failure to read from the snapshot should be marked.
  ASSERT_TRUE(historical_modifier.AnyReadFailedHistoricalReader());
}

TEST_F(IceTest, IceLayoutRecording) {
  // Make a layout recording containing a set of operations.
  internal::IceLayoutRecorder recorder;

  {
    TestGasResourceManager resource_manager{kMaxPossibleGas};
    EXPECT(recorder.RecordOperation(modifier, resource_manager, [&] -> Result<void> {
      // Charge 100 gas.
      EXPECT(resource_manager.ConsumeGas(100));
      return ResultOk{};
    }));

    EXPECT(recorder.RecordOperation(modifier, resource_manager, [&] -> Result<void> {
      // Charge 200 gas.
      EXPECT(resource_manager.ConsumeGas(200));

      // And take a checkpoint, which will bump the reference iteration ID.
      modifier.CreateCheckpoint();

      return ResultOk{};
    }));

    auto op_result = recorder.RecordOperation(modifier, resource_manager, [&] -> Result<void> {
      // Attempt to charge too much gas.
      auto result = resource_manager.ConsumeGas(resource_manager.GetGasRemaining() + 10);
      RELEASE_ASSERT(!result);
      return result;
    });
    ASSERT_FALSE(op_result);
  }

  // Then replay the operations on a new resource manager.
  internal::IceLayoutReplayer replayer{recorder.GetRecording()};

  {
    TestGasResourceManager resource_manager{kMaxPossibleGas};
    std::uint64_t reference_iteration_id = 0;

    EXPECT(replayer.ReplayOperation(resource_manager, reference_iteration_id));
    ASSERT_EQ(resource_manager.GetGasConsumed(), 100);
    ASSERT_EQ(reference_iteration_id, 0);

    EXPECT(replayer.ReplayOperation(resource_manager, reference_iteration_id));
    ASSERT_EQ(resource_manager.GetGasConsumed(), 300);
    ASSERT_EQ(reference_iteration_id, 1);

    ASSERT_FALSE(replayer.ReplayOperation(resource_manager, reference_iteration_id));
    ASSERT_EQ(resource_manager.GetGasConsumed(), kMaxPossibleGas);
    ASSERT_EQ(reference_iteration_id, 1);

    ASSERT_FALSE(replayer.FinishedReplayHasDiverged());

    // Run another unexpected op.
    EXPECT(replayer.ReplayOperation(resource_manager, reference_iteration_id));
    ASSERT_TRUE(replayer.FinishedReplayHasDiverged());
  }
}

struct PreVersionedValue {
  std::uint64_t value1;

  auto CollectProperties() const {
    return smash::Properties(value1);
  }

  bool operator==(const PreVersionedValue&) const = default;
};

struct PostVersionedValue {
  std::uint64_t value1 = 0;
  std::uint64_t value2 = 0;

  enum class SmashVersion : uint8_t { V1 = 0, V2 = 1 };

  auto CollectProperties() const {
    return smash::Properties(value1, value2);
  }

  static consteval std::uint64_t
  GetSmashPropertySetPrefixSizeForPrefixVersion(SmashVersion version) {
    switch (version) {
    case SmashVersion::V1:
      return 1;
    case SmashVersion::V2:
      return 2;
    }
  }

  bool operator==(const PostVersionedValue&) const = default;
};

IceVersionedParameters pre_versioned_parameters = []() {
  auto versioned_parameters = TestIceVersionedParameters();
  return versioned_parameters;
}();

IceVersionedParameters post_versioned_parameters_v1 = []() {
  auto versioned_parameters = TestIceVersionedParameters();
  versioned_parameters.ice_value_smash_version =
      static_cast<std::uint64_t>(PostVersionedValue::SmashVersion::V1);
  return versioned_parameters;
}();

IceVersionedParameters post_versioned_parameters_v2 = []() {
  auto versioned_parameters = TestIceVersionedParameters();
  versioned_parameters.ice_value_smash_version =
      static_cast<std::uint64_t>(PostVersionedValue::SmashVersion::V2);
  return versioned_parameters;
}();

TEST_F(IceTest, PreAndPostVersionedSnapshotHashMatch) {
  std::size_t num_values = 500;

  // Create a database that simulates and old "pre-versioned" build, and populate it with
  // values.
  IceDb<Key, PreVersionedValue> pre_version_database{parameters};
  IceModifier pre_version_modifier{pre_version_database};
  pre_version_database.SetVersionedParameters(storage_database, pre_versioned_parameters);
  for (std::size_t i = 0; i < num_values; i++) {
    *EXPECT(pre_version_modifier.CreateValue(i)) = PreVersionedValue{i};
    pre_version_database.Tick(storage_database, 1000 * i, HashFromInt(i));
  }

  // Create a snapshot.
  IceSnapshot pre_versioned = pre_version_database.TakeBlockingSnapshot(storage_database);

  // Reset the database tick time, so we can reproduce the exact same hash
  ResetDatabaseTickTimestamp();

  // Create a database that simulates a "post-versioned" build, but set its version to match
  // the pre-versioned format.
  IceDb<Key, PostVersionedValue> post_version_database{parameters};
  IceModifier post_version_modifier{post_version_database};
  post_version_database.SetVersionedParameters(storage_database, post_versioned_parameters_v1);
  for (std::size_t i = 0; i < num_values; i++) {
    *EXPECT(post_version_modifier.CreateValue(i)) = PostVersionedValue{i};
    post_version_database.Tick(storage_database, 1000 * i, HashFromInt(i));
  }

  // And create a snapshot.
  IceSnapshot post_versioned_v1 = post_version_database.TakeBlockingSnapshot(storage_database);

  // This must produce the same hash.
  ASSERT_EQ(pre_versioned, post_versioned_v1);
}

TEST_F(IceTest, PostVersionedDatabaseCanLoadPreVersionedSnapshot) {
  std::size_t num_values = 500;

  // Create a database that simulates and old "pre-versioned" build, and populate it with
  // values.
  IceDb<Key, PreVersionedValue> pre_version_database{parameters};
  IceModifier pre_version_modifier{pre_version_database};
  pre_version_database.SetVersionedParameters(storage_database, pre_versioned_parameters);
  for (std::size_t i = 0; i < num_values; i++) {
    *EXPECT(pre_version_modifier.CreateValue(i)) = PreVersionedValue{i};
    pre_version_database.Tick(storage_database, 1000 * i, HashFromInt(i));
  }

  // Create a snapshot.
  IceSnapshot pre_versioned = pre_version_database.TakeBlockingSnapshot(storage_database);

  // Create a database that simulates a "post-versioned" build, but set its version to  match
  // the pre-versioned format.
  IceDb<Key, PostVersionedValue> post_version_database{parameters};
  IceModifier post_version_modifier{post_version_database};
  post_version_database.SetVersionedParameters(storage_database, post_versioned_parameters_v1);

  // And load the snapshot.
  post_version_database.LoadSnapshot(storage_database, pre_versioned);

  for (Key key = 0; key < num_values; key++) {
    auto pre_version_value = **pre_version_modifier.GetConstReference(key);
    auto post_version_value = **post_version_modifier.GetConstReference(key);
    ASSERT_EQ(pre_version_value.value1, post_version_value.value1);
  }
}
