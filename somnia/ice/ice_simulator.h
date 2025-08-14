#pragma once

#include "ice_historical_reader.h"
#include "ice_recording.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"

namespace somnia::ice::internal {

// The IceSimulator is able to read and write values without making any modifications to the
// underlying database state. Any writes are added to an overlay map that sits above the database.
// This is not a user-facing struct, the `IceModifier` owns an instance of an `IceSimulator`.
template <typename Key, typename Value>
struct IceSimulator {
  // An IceSimulator can be setup with the underlying database state from which it will read values.
  IceSimulator(const IceDatabaseState<Key, Value>& database_state)
  : database_state{database_state} {}

  // Or it can be setup with a historical reader, in which case it will read from old snapshot
  // values.
  IceSimulator(IceHistoricalReader<Key, Value>& historical_reader)
  : historical_reader{historical_reader} {}

  FLATTEN FORCE_INLINE void Reset() {
    overlay.clear();
    simulate_gas_fees = true;
    any_read_failed_historical_reader = false;
    RELEASE_ASSERT(database_state || historical_reader);
  }

  FLATTEN FORCE_INLINE Optional<Value> GetSimulatedValue(const Key& key) const {
    // Check in the overlay.
    auto overlay_it = overlay.find(key);
    if (overlay_it != overlay.end()) {
      // We have already placed this key in our overlay. We don't need to consume any gas because
      // if we were not simulating this value would be in the ice cache already anyway, so it
      // would not run any disk reads or cache insertions.
      return *overlay_it->second;
    }

    // This value is not in our overlay. Look in the database or historical reader.
    return EXPECT_DEBUG(GetValueFromUnderlyingDatabase(key, kDefaultNoOpResourceManager));
  }

  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Optional<Value&>>
  GetSimulatedReference(const Key& key,
                        ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    return GetSimulatedValueReference(key, resource_manager);
  }

  template <typename ResourceManager = NoOpResourceManager>
  FLATTEN FORCE_INLINE Result<Value&>
  CreateSimulatedValue(const Key& key,
                       ResourceManager& resource_manager = kDefaultNoOpResourceManager) {
    if (simulate_gas_fees) {
      // Simulate the gas for the cache insertion.
      TRY(resource_manager.ConsumeCacheInsertion(1));
    }

    // Then create the value.
    RELEASE_ASSERT(!overlay.contains(key) || !*overlay.at(key));
    auto new_value = std::make_unique<Optional<Value>>(Value());
    return overlay.emplace(key, std::move(new_value)).first->second->emplace();
  }

  void RemoveSimulatedKeyAddedThisTick(const Key& key) {
    auto overlay_it = overlay.find(key);
    RELEASE_ASSERT(overlay_it != overlay.end());
    // Mark the value as deleted in the overlay. We don't delete from the map in-case the deletion
    // of this key was previously simulated.
    overlay_it->second->reset();
  }

  const IceReferenceIterationId& GetSimulatedReferenceIterationId() const {
    return simulated_overlay_reference_iteration_id;
  }

  IceReferenceIterationId& GetSimulatedReferenceIterationId() {
    return simulated_overlay_reference_iteration_id;
  }

  // This is called by the IceAccessLog when it needs to invalidate all open handles.
  void ForceAllOpenHandlesToReloadValues() {
    simulated_overlay_reference_iteration_id++;
  }

  bool AnyReadFailedHistoricalReader() const {
    return any_read_failed_historical_reader;
  }

  void DisableGasFeeSimulation() {
    simulate_gas_fees = false;
  }

  // This is used to directly set a value, or the non-existence of a value, into the simulated
  // overlay.
  void SetSimulatedValue(const Key& key, const Optional<Value>& value) {
    overlay[key] = std::make_unique<Optional<Value>>(value);
  }

private:
  // Values are stored in unique pointers to maintain reference stability even when we add new
  // values to the overlay.
  IceHashedUnorderedMap<Key, std::unique_ptr<Optional<Value>>> overlay;
  std::uint64_t simulated_overlay_reference_iteration_id = 0;
  // The simulator can optionally use a historical reader, which lets the simulator read from
  // snapshots that are not loaded instead of the underlying database.
  Optional<IceHistoricalReader<Key, Value>&> historical_reader;
  // Otherwise the simulator must have an underlying database installed, from which it will read
  // values.
  Optional<const IceDatabaseState<Key, Value>&> database_state;
  mutable bool any_read_failed_historical_reader = false;
  bool simulate_gas_fees = true;

  template <typename ResourceManager>
  Result<Optional<Value&>> GetSimulatedValueReference(const Key& key,
                                                      ResourceManager& resource_manager) {
    auto overlay_it = overlay.find(key);
    if (overlay_it != overlay.end()) {
      // Return a reference to the value in the overlay.
      if (overlay_it->second) {
        // This is a present value in the overlay.
        return *overlay_it->second;
      } else {
        // This is a simulated removal of the value.
        return std::nullopt;
      }
    }

    // We do not have this key in the overlay yet. Get it from the underlying database without
    // modifying it, or the historical reader if installed.
    Optional<Value> database_result;
    if (simulate_gas_fees) {
      // We want to simulate what would happen if this key was read on the current underlying
      // database.
      //
      // If this results in a cache miss with a present value, the resource manager will be charged
      // for the disk read, and then all future simulated accesses will hit the overlay, charging no
      // extra gas. This matches what would happen when not simulating as the key would have been
      // brought into cache.
      //
      // If this results in a non-existent value, but checking the non-existence consumed disk gas,
      // the resource manager will be charged for that, and future reads for this key will also be
      // charged for that (as we do not add to the overlay in this case). This also matches what
      // would happen when not simulating as Ice does not cache the result of the failed lookup.
      //
      database_result = TRY(GetValueFromUnderlyingDatabase(key, resource_manager));
    } else {
      // Run the read with no resource manager as we are not simulating gas fees.
      database_result = TRY(GetValueFromUnderlyingDatabase(key, kDefaultNoOpResourceManager));
    }

    if (database_result) {
      // The value existed in the database. Add it to our overlay and return a reference to that.
      return *overlay.emplace(key, std::make_unique<Optional<Value>>(*database_result))
                  .first->second;
    } else {
      // The value does not exist.
      return std::nullopt;
    }
  }

  template <typename ResourceManager>
  Result<Optional<Value>> GetValueFromUnderlyingDatabase(const Key& key,
                                                         ResourceManager& resource_manager) const {
    if (LIKELY(database_state)) {
      // Get the value from the underlying database, without modifying it.
      return database_state->GetWithoutModifyingDatabase(key, resource_manager);
    } else {
      // Try and get the value from the historical reader. If this fails, it's due to the node
      // locally missing required snapshot data. In this case we set a flag so that the transaction
      // executor can fail the entire transaction, and we return the default value. We do this
      // instead of returning a result error, as parts of the execution code does reads assuming
      // they succeed and are present (e.g. the singleton state), and the result of the execution is
      // already unused anyway (due to this flag).
      auto historical_result = historical_reader->GetValue(key);
      if (!historical_result.is_ok()) {
        any_read_failed_historical_reader = true;
        return Value{};
      } else {
        return historical_result;
      }
    }
  }
};

}  // namespace somnia::ice::internal