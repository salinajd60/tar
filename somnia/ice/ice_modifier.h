#pragma once

#include "ice_simulator.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"

namespace somnia::ice {

struct IceModifierCheckpoint {
  std::uint64_t num_accesses;
};

// The IceModifier is the only way to write or make cache-promoting reads to an Ice database. You
// can create an IceModifier from a live database, or from a historical reader (in order to read
// state from a snapshot).
//
// # Simulation mode
//
// An IceModifier can be set to a simulation mode, in which case all database modifications will be
// simulated, and the underlying ice database will not be modified at all. This can be used for all
// state reads or execution outside of the committed chain.
//
// # Checkpoints
//
// An IceModifier can take and restore checkpoints. This is used by the EVM execution to be able to
// revert failed call frames. We use a write-through journal to implement this, optimising for the
// fact that most call frames are not reverted.
//
// # Recordings
//
// An IceModifier can also generate a "recording", which includes all information necessary to
// replay the exact same sequence of operations since the last reset, and have the exact same
// results returned (including gas fees) during the replay.
//
template <typename Key, typename Value>
struct IceModifier {
  using ValueType = Value;

  // An IceModifier can be created from a live database.
  IceModifier(IceDb<Key, Value>& database)
  : database_state{database.database_state}, simulator{database.database_state} {
    Reset(false);
  }

  // Or it can be created from a historical reader, in which case it will read from old snapshot
  // values and modify values using a simulator.
  IceModifier(IceHistoricalReader<Key, Value>& historical_reader) : simulator{historical_reader} {
    Reset(true);
  }

  FLATTEN FORCE_INLINE void Reset(bool in_is_simulating) {
    is_simulating = in_is_simulating;
    simulator.Reset();
    access_metadata.clear();
    accesses.clear();
    layout_recorder.Reset();
    layout_replayer.reset();
    if (!is_simulating) {
      // We can only not simulate if this modifier was created with the live database state.
      RELEASE_ASSERT(database_state);
    }
  }

  FLATTEN FORCE_INLINE Optional<Value> GetWithoutModifyingDatabase(const Key& key) const {
    if (UNLIKELY(is_simulating)) {
      return simulator.GetSimulatedValue(key);
    } else {
      return EXPECT_DEBUG(database_state->GetWithoutModifyingDatabase(key));
    }
  }

  // This will prefetch the first two slots that `key` hashes to in the in memory cache.
  FLATTEN FORCE_INLINE void PrefetchKey(const Key& key) const {
    if (LIKELY(!is_simulating)) {
      database_state->PrefetchKey(key);
    }
  }

  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<Value>>
  GetValue(const Key& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    return GetReferenceInternal<AccessType::READ, Value, ResourceManager>(key, resource_manager);
  }

  // This reference is only valid until the next call to any method on this modifier. Use a
  // IceHandleView for persistent access.
  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<const Value&>>
  GetConstReference(const Key& key,
                    ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    return GetReferenceInternal<AccessType::READ, const Value&, ResourceManager>(key,
                                                                                 resource_manager);
  }

  // This reference is only valid until the next call to any method on this modifier. Use a
  // IceHandleView for persistent access.
  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<Value&>>
  GetReference(const Key& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    return GetReferenceInternal<AccessType::WRITE, Value&, ResourceManager>(key, resource_manager);
  }

  // This handle is valid for as long as the `key` memory (it takes a pointer to this key). We force
  // an lvalue reference key to avoid temporaries being used.
  template <typename K, typename ResourceManager = NoOpResourceManager>
    requires std::is_lvalue_reference_v<K&&>
  FLATTEN FORCE_INLINE Result<Optional<IceHandleView<Key, Value>>>
  GetHandleView(K&& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    Optional<Value&> result = TRY(GetReference(std::forward<K>(key), resource_manager));
    if (LIKELY(result)) {
      return IceHandleView<Key, Value>(*this, key, *result);
    } else {
      return std::nullopt;
    }
  }

  // The given key must not exist. This handle is valid for as long as the `key` memory (it takes a
  // pointer to this key). We force an lvalue reference key to avoid temporaries being used.
  template <typename K, typename ResourceManager = NoOpResourceManager>
    requires std::is_lvalue_reference_v<K&&>
  Result<IceHandleView<Key, Value>>
  CreateValue(K&& key, ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    DEBUG_ASSERT(!GetWithoutModifyingDatabase(key));

    // Create the key.
    Value& create_result = TRY(RunModifyingOperation(resource_manager, [&] {
      if (UNLIKELY(is_simulating)) {
        // Create the value in the simulator.
        return simulator.CreateSimulatedValue(key, resource_manager);
      } else {
        // Create the value in the database state.
        return database_state->CreateValue(key, resource_manager);
      }
    }));

    // The create was successful. Add this as a create access.
    AccessMetadata metadata;
    metadata.access_type = AccessType::CREATE;
    metadata.had_value_before_access = false;
    metadata.has_been_reverted = false;
    access_metadata.emplace_back(metadata);

    // And add a new access pair.
    AccessPair& access_pair = accesses.push_back_and_get_cached();
    access_pair.key = key;

    // Return a handle view from the value reference.
    return IceHandleView<Key, Value>(*this, key, create_result);
  }

  IceModifierCheckpoint CreateCheckpoint() {
    // When we create a checkpoint, we are marking the start of a number of operations, so that we
    // can roll back the future changes if we need to revert. If a IceHandleView has already been
    // fetched before taking this checkpoint, and it is then used to change its value after the
    // checkpoint, the modification would not be recorded after this checkpoint (as it is only
    // recorded when GetHandleView is called).
    //
    // To fix this problem, we "invalidate" all open handles every time we take a checkpoint. This
    // means that if they are dereferenced again, they will call back into `GetReference` and we
    // will mark it as a post-checkpoint modification.
    if (UNLIKELY(is_simulating)) {
      simulator.ForceAllOpenHandlesToReloadValues();
    } else {
      database_state->ForceAllOpenHandlesToReloadValues();
    }
    return IceModifierCheckpoint{accesses.size()};
  }

  void RevertToCheckpoint(IceModifierCheckpoint checkpoint) {
    // Invalidate all open handles for the same reason as when we create a checkpoint (in this case
    // if a handle is taken during the checkpointed-region, this is then reverted, but the value is
    // modified afterwards, it will not be recorded as a modification to the checkpoint frame
    // below).
    if (UNLIKELY(is_simulating)) {
      simulator.ForceAllOpenHandlesToReloadValues();
    } else {
      database_state->ForceAllOpenHandlesToReloadValues();
    }

    // Then revert the accesses.
    RELEASE_ASSERT(accesses.size() >= checkpoint.num_accesses);
    for (std::int64_t i = static_cast<int64_t>(accesses.size()) - 1;
         i >= static_cast<std::int64_t>(checkpoint.num_accesses); i--) {
      AccessMetadata& access_to_revert = access_metadata[i];
      if (access_to_revert.has_been_reverted) {
        // This access has already been reverted. Nothing to revert.
        continue;
      }

      // Undo the access.
      UndoAccess(i);

      // And mark this access as reverted.
      access_to_revert.has_been_reverted = true;
    }
  }

  template <typename Func>
  void ForEachAccessedKey(Func&& func) const {
    for (std::size_t i = 0; i < accesses.size(); i++) {
      func(accesses[i].key);
    }
  }

  // This recording can be installed into a different access log via `InstallRecording`, and if the
  // caller calls the modifying operations in exactly the same order, they will get exactly the same
  // result as in this run.
  void CreateRecording(IceRecording<Key, Value>& recording) const {
    // Go through all accesses, adding the value before the access if it is the first time the key
    // is accessed.
    recording.values_before_recording.clear();
    for (std::size_t i = 0; i < accesses.size(); i++) {
      const auto& access_pair = accesses[i];
      const auto& metadata = access_metadata[i];

      // Lookup the key in our result.
      auto it = recording.values_before_recording.find(access_pair.key);
      if (it != recording.values_before_recording.end()) {
        // We have already added this key.
        continue;
      }

      // Find the value before the access.
      Optional<Value> value_before_access;
      if (metadata.had_value_before_access) {
        value_before_access = access_pair.value_before_access;
      }

      // And add this element.
      recording.values_before_recording.emplace_hint(it, access_pair.key, value_before_access);
    }

    // Set the layout recording.
    recording.layout_recording = layout_recorder.GetRecording();
  }

  // See comment on `CreateRecording`.
  void InstallRecording(const IceRecording<Key, Value>& recording) {
    RELEASE_ASSERT(is_simulating);

    // Install the layout replayer in order to replay the Ice layout when this recording was made.
    RELEASE_ASSERT(!layout_replayer);
    layout_replayer.emplace(recording.layout_recording);

    // Then stop the simulator charging gas fees, as we are simulating them all ourselves using the
    // layout replayer.
    simulator.DisableGasFeeSimulation();

    // Then write all accessed values into the simulator.
    for (const auto& [key, value] : recording.values_before_recording) {
      simulator.SetSimulatedValue(key, value);
    }
  }

  // This will find the key and value of all non-reverted writes made during this access log.
  void AddToWrites(IceWrites<Key, Value>& writes) const {
    // Go through all accesses, and for each write access that was not reverted, add the current
    // value in the database (i.e. the value written).
    for (std::size_t i = 0; i < accesses.size(); i++) {
      const auto& access_pair = accesses[i];
      const auto& metadata = access_metadata[i];
      if (metadata.has_been_reverted || metadata.access_type == AccessType::READ) {
        // This access did not result in a write.
        continue;
      }

      // Load the current value of this key.
      Optional<Value> current_value = GetWithoutModifyingDatabase(access_pair.key);

      // Add this into the writes.
      writes.writes.emplace_back(access_pair.key, current_value);
    }
  }

  // This can be used to mark a key as accessed for the purposes of collecting the recording. This
  // is a non-modifying operation.
  void MarkKeyAsAccessed(const Key& key) {
    // We mark the key as read, which is never reverted so this is a non-modifying operation. Lookup
    // the current value.
    Optional<Value> value = GetWithoutModifyingDatabase(key);

    // Mark this as a read so that it is included in the recording.
    AccessMetadata metadata;
    metadata.access_type = AccessType::READ;
    metadata.has_been_reverted = true;
    metadata.had_value_before_access = value.has_value();
    access_metadata.emplace_back(metadata);
    AccessPair& access_pair = accesses.push_back_and_get_cached();
    access_pair.key = key;
    if (value) {
      access_pair.value_before_access = *value;
    }
  }

  // This is set to true if any read during the simulation read a key which was not able to be read
  // from the historical reader as a result of snapshot pruning. If this is the case, the simulator
  // will have terminated execution early but the execution should be considered invalid.
  bool AnyReadFailedHistoricalReader() const {
    RELEASE_ASSERT(is_simulating);
    return simulator.AnyReadFailedHistoricalReader();
  }

  IceReferenceIterationId GetCurrentReferenceIterationId() const {
    if (UNLIKELY(is_simulating)) {
      return simulator.GetSimulatedReferenceIterationId();
    } else {
      return database_state->GetCurrentReferenceIterationId();
    }
  }

  // This is used to directly set a value, or the non-existence of a value, into the simulated
  // overlay.
  void SetSimulatedValue(const Key& key, const Optional<Value>& value) {
    RELEASE_ASSERT(is_simulating);
    simulator.SetSimulatedValue(key, value);
  }

private:
  enum class AccessType : std::uint8_t { READ = 0, WRITE = 1, CREATE = 2 };

  // We bit-pack the access metadata, so that it only takes one byte. We are generally only ever
  // setting this metadata (rarely reading it), and the sets just compile to a single constant.
  struct AccessMetadata {
    // Place a bit for if there was a value present before the access, in the case of a read or
    // a write.
    bool had_value_before_access : 1;

    // Then place the access type in the next two bits.
    AccessType access_type : 2;

    // Then place a bit for if the access has been reverted.
    bool has_been_reverted : 1;
  };

  // We align the access pair to 32 bytes, as our most hot ice database, the contract state, has a
  // 32-byte key and a 32-byte value, so this lets the compiler do aligned SIMD reads and writes.
  struct alignas(32) AccessPair {
    Key key;
    // When AccessMetadata::had_value_before_access is false, this is left uninitialised.
    Value value_before_access;
  };

  // We also track the gas usage of all accesses which consumed a non-zero gas (i.e. hit disk or
  // evicted an entry). This is for the purposes of tracing historical transactions.
  struct ChargedAccess {
    Key key;
    std::uint64_t charged_gas;
  };

  // This gives access to the real live database state.
  Optional<internal::IceDatabaseState<Key, Value>&> database_state;
  // This is used in simulation mode to simulate modifications instead of modifying the database
  // state.
  bool is_simulating = false;
  internal::IceSimulator<Key, Value> simulator;
  // We store the accesses and access metadata in separate structs, so that the key value pairs can
  // be aligned.
  CachedVector<AccessPair> accesses;
  CachedVector<AccessMetadata> access_metadata;
  // The access log records the "layout modifications" from each operation applied to it, so we can
  // generate a IceReplay.
  internal::IceLayoutRecorder layout_recorder;
  // A different access log can then be used to replay the "layout modifications" from a recording.
  Optional<internal::IceLayoutReplayer> layout_replayer;

  template <AccessType kAccessType, typename ReturnRefType,
            typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<ReturnRefType>>
  GetReferenceInternal(const Key& key,
                       ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    // Lookup the key as a modifying operation.
    Optional<Value&> value = TRY(RunModifyingOperation(resource_manager, [&] {
      if (UNLIKELY(is_simulating)) {
        return simulator.GetSimulatedReference(key, resource_manager);
      } else {
        return database_state->GetReference(key, resource_manager);
      }
    }));

    if (LIKELY(value)) {
      // The key exists. Add an access including the key and value.
      AccessMetadata metadata;
      metadata.access_type = kAccessType;
      metadata.has_been_reverted = false;
      metadata.had_value_before_access = true;
      access_metadata.emplace_back(metadata);

      AccessPair& access_pair = accesses.push_back_and_get_cached();
      access_pair.key = key;
      access_pair.value_before_access = *value;
      return *value;
    } else {
      // The key does not exist. Add an access that we attempted to access to this value.
      AccessMetadata metadata;
      metadata.access_type = kAccessType;
      metadata.has_been_reverted = false;
      metadata.had_value_before_access = false;
      access_metadata.emplace_back(metadata);

      AccessPair& access_pair = accesses.push_back_and_get_cached();
      access_pair.key = key;
      return std::nullopt;
    }
  }

  void UndoAccess(std::size_t access_index) {
    const AccessPair& access_pair = accesses[access_index];
    const AccessMetadata& metadata = access_metadata[access_index];

    if (metadata.has_been_reverted) {
      // This access has been reverted. Nothing to undo.
      return;
    }

    switch (metadata.access_type) {
    case AccessType::READ: {
      // This was a read, nothing to revert.
      break;
    }
    case AccessType::WRITE: {
      // This was a write. If the value existed, set the database back to the value before the
      // write. This is a modifying operation that needs to be recorded.
      if (metadata.had_value_before_access) {
        EXPECT_DEBUG(RunModifyingOperation(kDefaultNoOpResourceManager, [&] -> Result<void> {
          if (UNLIKELY(is_simulating)) {
            **simulator.GetSimulatedReference(access_pair.key) = access_pair.value_before_access;
          } else {
            **database_state->GetReference(access_pair.key) = access_pair.value_before_access;
          }
          return ResultOk();
        }));
      } else {
        // The value did not exist, and this error was given back to the caller, so nothing to
        // revert.
      }
      break;
    }
    case AccessType::CREATE: {
      // This value was created. Remove it from the database.
      EXPECT_DEBUG(RunModifyingOperation(kDefaultNoOpResourceManager, [&] -> Result<void> {
        if (UNLIKELY(is_simulating)) {
          simulator.RemoveSimulatedKeyAddedThisTick(access_pair.key);
        } else {
          database_state->RemoveKeyAddedThisTick(access_pair.key);
        }
        return ResultOk();
      }));
      break;
    }
    default: {
      UNREACHABLE
    }
    }
  }

  // This should be used to run any operation which can "modify" the underlying database. It makes
  // sure the operation is recorded and replayed in the layout recording.
  template <typename ResourceManager, typename Func>
  FLATTEN FORCE_INLINE auto RunModifyingOperation(ResourceManager& resource_manager, Func&& func) {
    // Run the entire operation through the layout recorder, which will record any gas fees or
    // database layout modifications.
    return layout_recorder.RecordOperation(
        *this, resource_manager, [&] FLATTEN FORCE_INLINE_LAMBDA -> std::invoke_result_t<Func> {
          if (UNLIKELY(is_simulating) && layout_replayer) {
            // We are simulating a replay. Replay the next operation.
            TRY(layout_replayer->ReplayOperation(resource_manager,
                                                 simulator.GetSimulatedReferenceIterationId()));
          }

          // And run the callback.
          return func();
        });
  }
};

}  // namespace somnia::ice