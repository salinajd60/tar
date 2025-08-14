#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/result.h"
#include "somnia/parameters/parameters.h"
#include "somnia/parameters/protocol_parameters.h"

#include <limits>

namespace somnia {

// An Ice resource manager for the execution which converts Ice I/O accesses to gas consumption.
struct ExecutionResourceManager {
  explicit ExecutionResourceManager(std::uint64_t gas_limit,
                                    const VersionedProtocolParameters& versioned_parameters)
  : original_gas_limit{gas_limit}, versioned_parameters{versioned_parameters} {
    SetGasRemaining(gas_limit);
  }

  Result<void> ConsumeCacheInsertion(std::size_t n) {
    std::uint64_t gas_required = n * versioned_parameters.execution_gas_per_cache_insertion;
    return ConsumeGas(gas_required);
  }

  Result<void> ConsumeDiskRead(std::size_t n) {
    std::uint64_t gas_required = n * versioned_parameters.execution_gas_per_disk_read;
    return ConsumeGas(gas_required);
  }

  bool CouldConsumeDiskRead(std::size_t n) {
    std::uint64_t gas_required = n * versioned_parameters.execution_gas_per_disk_read;
    return GetGasRemaining() >= gas_required;
  }

  Result<void> ConsumeStorageSlotCreation(std::size_t n) {
    std::uint64_t gas_required = n * versioned_parameters.execution_gas_per_storage_slot_creation;
    return ConsumeGas(gas_required);
  }

  Result<void> ConsumeAccountCreation(std::size_t n) {
    std::uint64_t gas_required = n * versioned_parameters.execution_gas_per_account_creation;
    return ConsumeGas(gas_required);
  }

  Result<void> ConsumeGas(std::uint64_t gas_amount) {
    if (UNLIKELY(gas_remaining < gas_amount)) {
      // We do not have enough gas. Consume everything that we can, and return false.
      ConsumeGasUnchecked(gas_remaining);
      return ResultError();
    }

    ConsumeGasUnchecked(gas_amount);
    return ResultOk();
  }

  void ConsumeGasUnchecked(std::uint64_t gas_amount) {
    DEBUG_ASSERT(gas_amount <= gas_remaining);
    gas_remaining -= gas_amount;
  }

  void ConsumeAllRemainingGas() {
    ConsumeGasUnchecked(gas_remaining);
    DEBUG_ASSERT(gas_remaining == 0);
  }

  void RefundGas(std::uint64_t gas) {
    gas_remaining += static_cast<std::int64_t>(gas);

    // You cannot refund up to more than the original limit.
    RELEASE_ASSERT(gas_remaining <= static_cast<std::int64_t>(original_gas_limit));
  }

  std::uint64_t GetGasRemaining() const {
    return gas_remaining;
  }

  std::uint64_t GetTotalGasConsumed() const {
    RELEASE_ASSERT(original_gas_limit >= gas_remaining);
    return original_gas_limit - gas_remaining;
  }

  std::uint64_t GetOriginalGasLimit() const {
    return original_gas_limit;
  }

  std::uint64_t GetAllButOne64th() const {
    return gas_remaining > 0 ? gas_remaining - (gas_remaining / 64) : 0;
  }

  void SetGasRemaining(std::uint64_t gas_limit) {
    gas_remaining = gas_limit;
  }

private:
  std::uint64_t gas_remaining;
  std::uint64_t original_gas_limit;
  const VersionedProtocolParameters& versioned_parameters;
};

}  // namespace somnia