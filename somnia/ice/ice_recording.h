#pragma once

#include "ice_historical_reader.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"
#include "sparse_vector.h"

namespace somnia::ice {
namespace internal {
// Although the internal layout of ice does not affect the actual values returned for each key, it
// does affect the gas fees charged, or if ice handles need to reload their values. When re-tracing
// a transaction, we must replay the exact gas charges that happened when the original transaction
// was executed, otherwise the replay could diverge.
//
// We therefore support the concept of a `IceLayoutRecording`, which includes all information
// required to replay the gas charges in a replayed transaction, assuming the caller runs the exact
// same sequence of ice operations again.
//
// We achieve this by storing the gas fees for each access, as well as which accesses resulted in
// the reference iteration ID being bumped, as that causes all open ice handles to refetch their
// values, which must match if replaying the exact same sequence of ice operations.
//
// This recording class uses `SparseVector`, heavily optimising for most operations consuming no
// extra gas, and not changing the reference iteration ID.
struct IceLayoutRecording {
  // This is the gas fee charged for each operation.
  SparseVector<std::uint64_t> gas_fees_per_access;

  // This is whether or not each operation bumped the database's reference iteration ID.
  SparseVector<bool> reference_iteration_id_bumps;

  auto CollectProperties() const {
    return smash::Properties(gas_fees_per_access, reference_iteration_id_bumps);
  }
};

// The `IceLayoutRecorder` is used by the `IceSimulator` to record the "operations" which we want to
// replay the gas fees for.
struct IceLayoutRecorder {
  FLATTEN FORCE_INLINE void Reset() {
    // Reset the recording.
    recording.gas_fees_per_access.clear();
    recording.reference_iteration_id_bumps.clear();
  }

  template <typename Database, typename ResourceManager, typename Func>
  FLATTEN FORCE_INLINE auto RecordOperation(const Database& database,
                                            ResourceManager& resource_manager, Func&& func) {
    // Remember the gas remaining before this access.
    std::uint64_t gas_remaining_before_access = resource_manager.GetGasRemaining();

    // Remember the reference iteration ID before this access.
    std::uint64_t reference_iteration_id_before_access = database.GetCurrentReferenceIterationId();

    // Then run the operation.
    auto result = func();

    // Record the gas consumed by this operation.
    std::uint64_t consumed_gas = gas_remaining_before_access - resource_manager.GetGasRemaining();
    if (!result.is_ok()) {
      // Reading this value caused the caller to run out of gas, and therefore set the gas
      // remaining to zero. If the replayer replays this gas usage, it will therefore not cause the
      // operation to fail (but it will consume all remaining gas). We cause the replay to run out
      // of gas by adding one to the consume gas, so that the replay will run out of gas and fail
      // the read.
      consumed_gas += 1;
    }
    recording.gas_fees_per_access.emplace_back(consumed_gas);

    // Record whether or not the reference iteration ID changed.
    recording.reference_iteration_id_bumps.emplace_back(reference_iteration_id_before_access !=
                                                        database.GetCurrentReferenceIterationId());

    // And return the result.
    return result;
  }

  const IceLayoutRecording& GetRecording() const {
    return recording;
  }

private:
  IceLayoutRecording recording;
};

// The `IceLayoutReplayer` can then be used to replay the recording from the `IceLayoutRecorder`.
// The caller must call `ReplayOperation` the exact same number of times as `RecordOperation`,
// otherwise `FinishedReplayHasDiverged` will return true at the end of the replay.
struct IceLayoutReplayer {
  IceLayoutReplayer(const IceLayoutRecording& recording)
  : gas_fees_per_access_iterator{recording.gas_fees_per_access.begin()}
  , gas_fees_per_access_end_iterator{recording.gas_fees_per_access.end()}
  , reference_iteration_id_bumps_iterator{recording.reference_iteration_id_bumps.begin()}
  , reference_iteration_id_bumps_end_iterator{recording.reference_iteration_id_bumps.end()} {}

  bool FinishedReplayHasDiverged() const {
    return replay_has_moved_past_end ||
        gas_fees_per_access_iterator != gas_fees_per_access_end_iterator ||
        reference_iteration_id_bumps_iterator != reference_iteration_id_bumps_end_iterator;
  }

  template <typename ResourceManager>
  Result<void> ReplayOperation(ResourceManager& resource_manager,
                               std::uint64_t& reference_iteration_id) {
    if (gas_fees_per_access_iterator == gas_fees_per_access_end_iterator ||
        reference_iteration_id_bumps_iterator == reference_iteration_id_bumps_end_iterator) {
      // We are attempting to replay an operation which was not recorded, so the replay must have
      // diverged. Return OK but mark a flag that this divergence has occurred.
      replay_has_moved_past_end = true;
      return ResultOk{};
    }

    // Charge the next gas fee.
    Result<void> gas_charge_result = resource_manager.ConsumeGas(*gas_fees_per_access_iterator);

    // Then see if we need to bump the reference ID.
    if (*reference_iteration_id_bumps_iterator) {
      reference_iteration_id++;
    }

    // Then move forwards the iterators.
    ++gas_fees_per_access_iterator;
    ++reference_iteration_id_bumps_iterator;

    // And return the result.
    return gas_charge_result;
  }

private:
  SparseVector<std::uint64_t>::Iterator gas_fees_per_access_iterator;
  SparseVector<std::uint64_t>::Iterator gas_fees_per_access_end_iterator;
  SparseVector<bool>::Iterator reference_iteration_id_bumps_iterator;
  SparseVector<bool>::Iterator reference_iteration_id_bumps_end_iterator;
  bool replay_has_moved_past_end = false;
};
}  // namespace internal

// An IceRecording can then be generated from a modifier, which includes the IceLayoutRecording
// along with all database values accessed by the transaction.
template <typename Key, typename Value>
struct IceRecording {
  // This includes the information required to replay the layout of the ice database (not just the
  // values).
  internal::IceLayoutRecording layout_recording;

  // Then this is the values of all accessed keys, _before_ the recording.
  IceHashedUnorderedMap<Key, Optional<Value>> values_before_recording;

  auto CollectProperties() const {
    return smash::Properties(layout_recording, values_before_recording);
  }
};

}  // namespace somnia::ice