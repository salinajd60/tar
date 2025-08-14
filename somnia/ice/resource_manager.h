#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/result.h"
#include <limits>

namespace somnia::ice {

// All read/write requests to the Ice database requires a ResourceManager
// to be passed in by reference.
//
// Ice attempts to consume a set amount of resource from the manager before running each I/O
// operations, and will abort the request if it fails to do so.
//
// A ResourceManager object is templated to all query functions of Ice, and must conform to
// the following public APIs:
//
// struct ResourceManager {
//   Result<void> ConsumeCacheInsertion(std::size_t n);
//   Result<void> ConsumeDiskRead(std::size_t n);
// };

// A default resource manager with unlimited resources.
struct NoOpResourceManager {
  Result<void> ConsumeCacheInsertion(std::size_t n) {
    return ResultOk();
  }

  Result<void> ConsumeDiskRead(std::size_t n) {
    return ResultOk();
  }

  bool CouldConsumeDiskRead(std::size_t n) {
    return true;
  }

  Result<void> ConsumeStorageSlotCreation(std::size_t n) {
    return ResultOk();
  }

  Result<void> ConsumeAccountCreation(std::size_t n) {
    return ResultOk();
  }

  Result<void> ConsumeGas(std::uint64_t gas_amount) {
    return ResultOk();
  }

  std::uint64_t GetGasRemaining() const {
    return kMaxPossibleGas;
  }
};
inline static NoOpResourceManager kDefaultNoOpResourceManager;

// A resource manager which consumes some non zero gas for each cache insertion and disk read. This
// is used during testing.
struct TestGasResourceManager {
  static constexpr std::uint64_t kGasPerCacheInsertion = 100;
  static constexpr std::uint64_t kGasPerDiskRead = 200;
  static constexpr std::uint64_t kGasPerStorageSlotCreation = 300;
  static constexpr std::uint64_t kGasPerAccountCreation = 400;

  // The IceOperationBudget allows to apply explicit limitations to this resource manager for
  // testing behaviours around insufficient resources.
  struct IceOperationBudget {
    static constexpr std::uint64_t kUnlimitedBudget = std::numeric_limits<std::uint64_t>::max();

    std::uint64_t cache_insertion_budget = kUnlimitedBudget;
    std::uint64_t disk_read_budget = kUnlimitedBudget;
    std::uint64_t storage_slot_creation_budget = kUnlimitedBudget;
    std::uint64_t account_creation_budget = kUnlimitedBudget;
  };

  TestGasResourceManager() {}
  TestGasResourceManager(std::uint64_t initial_gas) : gas_remaining{initial_gas} {}
  TestGasResourceManager(IceOperationBudget ice_op_budget) : ice_op_budget{ice_op_budget} {}

  Result<void> ConsumeCacheInsertion(std::size_t n) {
    if (ice_op_budget.cache_insertion_budget < n) {
      return ResultError();
    }
    ice_op_budget.cache_insertion_budget -= n;
    return ConsumeGas(kGasPerCacheInsertion * n);
  }

  Result<void> ConsumeDiskRead(std::size_t n) {
    if (ice_op_budget.disk_read_budget < n) {
      return ResultError();
    }
    ice_op_budget.disk_read_budget -= n;
    return ConsumeGas(kGasPerDiskRead * n);
  }

  bool CouldConsumeDiskRead(std::size_t n) {
    return ice_op_budget.disk_read_budget >= n && GetGasRemaining() >= (kGasPerDiskRead * n);
  }

  Result<void> ConsumeStorageSlotCreation(std::size_t n) {
    if (ice_op_budget.storage_slot_creation_budget < n) {
      return ResultError();
    }
    ice_op_budget.storage_slot_creation_budget -= n;
    return ConsumeGas(kGasPerStorageSlotCreation * n);
  }

  Result<void> ConsumeAccountCreation(std::size_t n) {
    if (ice_op_budget.account_creation_budget < n) {
      return ResultError();
    }
    ice_op_budget.account_creation_budget -= n;
    return ConsumeGas(kGasPerAccountCreation * n);
  }

  Result<void> ConsumeGas(std::uint64_t gas_amount) {
    if (gas_remaining < gas_amount) {
      EXPECT(ConsumeGas(gas_remaining));
      return ResultError();
    }

    gas_remaining -= gas_amount;
    return ResultOk();
  }

  std::uint64_t GetGasRemaining() const {
    return gas_remaining;
  }

  std::uint64_t GetGasConsumed() const {
    return kMaxPossibleGas - gas_remaining;
  }

  void SetGasRemaining(std::uint64_t in_gas_remaining) {
    gas_remaining = in_gas_remaining;
  }

private:
  std::uint64_t gas_remaining = kMaxPossibleGas;
  IceOperationBudget ice_op_budget;
};

}  // namespace somnia::ice