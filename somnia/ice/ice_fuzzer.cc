#include "ice_modifier.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/ice_implementation.h"

#include "fuzztest/fuzztest.h"
#include "somnia/test/common.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <vector>

using namespace somnia;
using namespace somnia::ice;

// Use a standard 8-byte key with a small range to encourage overlapping keys.
using Key = std::uint64_t;
static constexpr Key kMaxKey = 10;
static inline auto KeyDomain = fuzztest::InRange<Key>(0, kMaxKey);

// Use a smash serialised value.
struct Value {
  std::uint64_t a;
  std::uint64_t b;

  auto CollectProperties() const {
    return smash::Properties(a, b);
  }

  bool operator==(const Value&) const = default;
  bool operator!=(const Value&) const = default;
};
static inline auto ValueDomain = fuzztest::StructOf<Value>(fuzztest::InRange<std::uint64_t>(0, 10),
                                                           fuzztest::InRange<std::uint64_t>(0, 10));

IMPLEMENT_ICE_DB(Key, Value);

struct IceFuzzer {
  static constexpr std::size_t kNumDatabases = 4;

  // Get the gas limit domain, which is roughly enough for a few disk reads.
  static inline auto GasLimitDomain =
      fuzztest::InRange<std::uint64_t>(0, TestGasResourceManager{}.kGasPerDiskRead * 3);

  // These are the operations that the fuzzer can run.
  struct GetOp {
    Key key;
    std::uint64_t gas_limit;
  };
  static inline auto GetOpDomain = fuzztest::StructOf<GetOp>(KeyDomain, GasLimitDomain);

  struct SetOp {
    Key key;
    Value value;
    std::uint64_t gas_limit;
  };
  static inline auto SetOpDomain =
      fuzztest::StructOf<SetOp>(KeyDomain, ValueDomain, GasLimitDomain);

  struct TickOp {
    std::uint64_t elapsed_time = 0;
  };
  static inline auto TickOpDomain =
      fuzztest::StructOf<TickOp>(fuzztest::InRange<UnixTimestampMillis>(0, 10000));

  struct ForceReloadHandlesOp {
    Key key;
  };
  static inline auto ForceReloadHandlesOpDomain =
      fuzztest::StructOf<ForceReloadHandlesOp>(KeyDomain);

  struct PumpSnapshotOp {};
  static inline auto PumpSnapshotOpDomain = fuzztest::StructOf<PumpSnapshotOp>();

  struct ChangeCacheSizeOp {
    std::uint64_t log_new_cache_size;
  };
  static inline auto ChangeCacheSizeOpDomain =
      fuzztest::StructOf<ChangeCacheSizeOp>(fuzztest::InRange<std::uint64_t>(0, 5));

  struct ResetDatabaseOp {
    std::uint64_t database_index;
  };
  static inline auto ResetDatabaseOpDomain =
      fuzztest::StructOf<ResetDatabaseOp>(fuzztest::InRange<std::uint64_t>(0, kNumDatabases - 1));

  using Op = std::variant<GetOp, SetOp, ForceReloadHandlesOp, TickOp, PumpSnapshotOp,
                          ChangeCacheSizeOp, ResetDatabaseOp>;
  static inline auto OpDomain =
      fuzztest::VariantOf<Op>(GetOpDomain, SetOpDomain, ForceReloadHandlesOpDomain, TickOpDomain,
                              PumpSnapshotOpDomain, ChangeCacheSizeOpDomain, ResetDatabaseOpDomain);

  // We share the same storage database across all runs.
  StorageDatabaseParameters storage_database_parameters = [] {
    StorageDatabaseParameters parameters;
    parameters.local_parameters.num_bulk_read_workers = 1;
    return parameters;
  }();
  StorageDatabase storage_database{NewTestWorkDir("ice"), storage_database_parameters};

  // For each database we store the underlying database and the modifier used to access it.
  struct Database {
    IceDb<Key, Value> database;
    IceModifier<Key, Value> modifier{database};

    Database(const IceParameters& parameters) : database{parameters} {}
  };

  // Create the per-run state.
  struct PerRunState {
    IceParameters ice_parameters = [] {
      IceParameters parameters;
      parameters.local_parameters.name = "fuzzer";
      parameters.protocol_parameters.initial_in_memory_cache_size_elements = 4;
      parameters.protocol_parameters.first_level_size_before_dynamic = 4;
      // Use a horribly innefficient bloom filter in order to exercise the false positive code path.
      parameters.protocol_parameters.bloom_filter_bits_per_key = 1;
      parameters.protocol_parameters.bloom_filter_bits_per_key = 1;
      parameters.local_parameters.index_cache_slot_positions = true;
      // Delete immutable blocks within a smaller time frame to test this path during the tests.
      parameters.local_parameters.old_immutable_block_time_to_live = std::chrono::seconds(10);
      parameters.local_parameters.local_immutable_block_cache_size_elements = 1;
      // Enable the debug recorder.
      parameters.local_parameters.enable_debug_recorder = true;
      return parameters;
    }();
    IceVersionedParameters versioned_parameters;
    std::vector<std::unique_ptr<Database>> databases;
    UnorderedMap<Key, Value> baseline;
    UnixTimestampMillis current_time = 0;
  };
  PerRunState state;

  IceFuzzer() {
    // Raise the log level as Ice has info logs.
    spdlog::set_level(spdlog::level::warn);
  }

  void RunOps(const std::vector<Op>& ops) {
    // Reset the per run state.
    state = {};

    // Reset the debug recorder in-memory database.
    IceDebugRecorder::ResetInMemoryDatabase();

    // Create the databases.
    for (std::size_t i = 0; i < kNumDatabases; i++) {
      state.databases.emplace_back(std::make_unique<Database>(state.ice_parameters));
      state.databases.back()->database.SetVersionedParameters(storage_database,
                                                              state.versioned_parameters);
    }

    // Run the operations.
    for (const Op& operation : ops) {
      // Run the op on all databases.
      Match(operation, [&](const auto& op) { RunOp(op); });

      // Make sure all databases have identical operation sequence hashes.
      for (auto& database : state.databases) {
        RELEASE_ASSERT(database->database.GetOperationSequenceHash() ==
                       state.databases[0]->database.GetOperationSequenceHash());
      }
    }

    // Assert all databases are equivalent to each other.
    for (auto& database : state.databases) {
      database->database.AssertDatabasesAreEquivalent(state.databases[0]->database);
    }

    // Assert that they are equivalent to the baseline.
    for (std::uint64_t key = 0; key <= kMaxKey; key++) {
      auto value = state.databases[0]->database.GetWithoutModifyingDatabase(key);
      if (value) {
        // The value exists.
        RELEASE_ASSERT(state.baseline.contains(key));
        RELEASE_ASSERT(state.baseline.at(key) == *value);
      } else {
        // The value does not exist.
        RELEASE_ASSERT(!state.baseline.contains(key));
      }
    }
  }

  void RunOp(const GetOp& op) {
    // Get the value on each database, expecting them to be identical.
    Optional<Result<Optional<Value>>> first_result;
    for (auto& database : state.databases) {
      // Run the get.
      TestGasResourceManager resource_manager{op.gas_limit};
      Result<Optional<Value>> result = database->modifier.GetValue(op.key, resource_manager);

      // This must equal the first result.
      if (!first_result) {
        first_result = result;
      } else {
        RELEASE_ASSERT(result == first_result.value());
      }
    }

    // This must match the baseline, if the read succeeded.
    if (first_result->is_ok()) {
      if (first_result->value().has_value()) {
        // The key existed.
        RELEASE_ASSERT(state.baseline.contains(op.key));
        RELEASE_ASSERT(state.baseline.at(op.key) == first_result->value().value());
      } else {
        // The key did not exist.
        RELEASE_ASSERT(!state.baseline.contains(op.key));
      }
    }
  }

  void RunOp(const SetOp& op) {
    // Set the value on each database.
    Optional<bool> first_result;
    for (auto& database : state.databases) {
      // Set or create the key.
      auto try_set_value = [&] {
        if (database->database.GetWithoutModifyingDatabase(op.key)) {
          // This value exists. Set it.
          TestGasResourceManager resource_manager{op.gas_limit};
          Result<Optional<Value&>> result =
              database->modifier.GetReference(op.key, resource_manager);
          if (result.is_ok()) {
            **result = op.value;
            return true;
          }
        } else {
          // This value does not exist. Create it.
          TestGasResourceManager resource_manager{op.gas_limit};
          auto result = database->modifier.CreateValue(op.key, resource_manager);
          if (result.is_ok()) {
            **result = op.value;
            return true;
          }
        }

        return false;
      };

      // Expect all sets or creates to match.
      bool success = try_set_value();
      if (!first_result) {
        first_result = success;
      } else {
        RELEASE_ASSERT(success == *first_result);
      }
    }

    // Set or create the value in the baseline, if the above sets succeeded.
    if (*first_result) {
      state.baseline[op.key] = op.value;
    }
  }

  void RunOp(const TickOp& op) {
    // Bump the elapsed time.
    state.current_time += op.elapsed_time;

    // Then tick every database on the new elapsed time.
    for (auto& database : state.databases) {
      database->database.Tick(storage_database, state.current_time,
                              HashFromInt(state.current_time));
    }
  }

  void RunOp(const ForceReloadHandlesOp& op) {
    // Get a handle view on each database, and then reload all open handles, and expect the value
    // not to change.
    for (auto& database : state.databases) {
      auto handle = EXPECT(database->modifier.GetHandleView(op.key));
      if (!handle) {
        // The key does not exist. Skip.
        RELEASE_ASSERT(!state.baseline.contains(op.key));
        continue;
      }

      // The key exists. Load the current value.
      Value value_before = **handle;
      RELEASE_ASSERT(state.baseline.at(op.key) == value_before);

      // Then create a checkpoint, which forces all handles to reload, and expect the value to
      // match.
      database->modifier.CreateCheckpoint();
      Value value_after = **handle;
      RELEASE_ASSERT(value_before == value_after);
    }
  }

  void RunOp(const PumpSnapshotOp&) {
    // Pump the snapshotting logic on each database.
    for (auto& database : state.databases) {
      database->database.PumpSnapshot(storage_database);
    }
  }

  void RunOp(const ChangeCacheSizeOp& op) {
    // Change the cache size on each database.
    std::uint64_t new_cache_size = 1ull << op.log_new_cache_size;
    for (auto& database : state.databases) {
      database->database.ChangeCacheSize(storage_database, new_cache_size);

      // Update the parameters to match the new cache size for when we reset the database.
      state.ice_parameters.protocol_parameters.initial_in_memory_cache_size_elements =
          new_cache_size;
    }
  }

  void RunOp(const ResetDatabaseOp& op) {
    // Take a snapshot on every database, as that is a modifying operation.
    Optional<IceSnapshot> first_snapshot;
    for (auto& database : state.databases) {
      // Take the snapshot.
      IceSnapshot snapshot = database->database.TakeBlockingSnapshot(storage_database);

      // Make sure all snapshots are identical.
      if (!first_snapshot) {
        first_snapshot = snapshot;
      } else {
        RELEASE_ASSERT(snapshot == *first_snapshot);
      }
    }

    // Then reset the one database from this snapshot.
    auto& database = state.databases[op.database_index];
    database = std::make_unique<Database>(state.ice_parameters);
    database->database.SetVersionedParameters(storage_database, state.versioned_parameters);
    database->database.LoadSnapshot(storage_database, *first_snapshot);
  }
};

FUZZ_TEST_F(IceFuzzer, RunOps)
    .WithDomains(fuzztest::VectorOf(IceFuzzer::OpDomain).WithMinSize(1000));