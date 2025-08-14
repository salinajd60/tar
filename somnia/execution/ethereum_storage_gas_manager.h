#pragma once

#include "somnia/execution/evm_common.h"
#include "somnia/state/transaction.h"

namespace somnia {

// This is a compile time constant that can be configured to enable exact Ethereum gas semantics.
// This is used for testing against Ethereum. `SOMNIA_TESTING_WITH_ETHEREUM_GAS_MODEL` is set in the
// BUILD file for this module.
#ifdef SOMNIA_TESTING_WITH_ETHEREUM_GAS_MODEL
static constexpr bool kTestingWithEthereumGasModel = true;
#else
static constexpr bool kTestingWithEthereumGasModel = false;
#endif

// Ethereum differentiates its storage gas based on if the data being accessed has already been
// accessed in this transaction. Somnia instead uses the Ice latency to charge gas (i.e. charging
// more for disk reads). When we are testing using the Etheruem gas model, this class tracks what
// data has been accessed, and charges the Ethereum specification gas for each storage operation.
//
// This struct is only used during testing. When we are not testing with the Ethereum gas model,
// this is filled in with a dummy class which does nothing.
#ifdef SOMNIA_TESTING_WITH_ETHEREUM_GAS_MODEL

struct EthereumStorageGasManager {
  struct State {
    UnorderedMap<std::pair<Address, uint256>, uint256> storage_values_before_transaction;
    UnorderedSet<std::pair<Address, uint256>> warm_storage_slots;
    UnorderedSet<HashableAddress> warm_accounts;
    std::vector<std::int64_t> gas_refund_deltas_to_apply;
  };

  // This class is only used during testing so we just checkpoint the entire state to avoid
  // journaling.
  struct Checkpoint {
    State state;
  };

  Result<void> ConsumeAccountAccessGas(ExecutionResourceManager& resource_manager,
                                       Address address) {
    if (state.warm_accounts.contains(address)) {
      TRY(resource_manager.ConsumeGas(100));
    } else {
      TRY(resource_manager.ConsumeGas(2600));
      state.warm_accounts.emplace(address);
    }
    return ResultOk();
  }

  void MarkAddressAsWarm(Address address) {
    state.warm_accounts.emplace(address);
  }

  bool AddressIsWarm(Address address) const {
    return state.warm_accounts.contains(address);
  }

  Result<void> ConsumeAccessListGas(ExecutionResourceManager& resource_manager,
                                    const EthereumAccessList& access_list) {
    // Consume the gas for the accounts.
    TRY(resource_manager.ConsumeGas(2400 * access_list.addresses.size()));

    // Consume the gas for the storage slots.
    TRY(resource_manager.ConsumeGas(1900 * access_list.storage_slots.size()));

    // Make all addresses warm.
    for (const Address& address : access_list.addresses) {
      MarkAddressAsWarm(address);
    }

    // Make all storage slots warm.
    for (const auto& [address, key] : access_list.storage_slots) {
      state.warm_storage_slots.emplace(address, key);
    }

    return ResultOk();
  }

  Result<void> ConsumeSLOADGas(ExecutionResourceManager& resource_manager, Address account_address,
                               uint256 key) {
    if (state.warm_storage_slots.contains({account_address, key})) {
      TRY(resource_manager.ConsumeGas(100));
    } else {
      TRY(resource_manager.ConsumeGas(2100));
      state.warm_storage_slots.emplace(account_address, key);
    }
    return ResultOk();
  }

  Result<void> ConsumeSSTOREGas(ExecutionResourceManager& resource_manager,
                                WorldStateModifier& world_state, AccountId account_id,
                                Address account_address, uint256 key, uint256 new_value) {
    if (resource_manager.GetGasRemaining() <= 2300) {
      // EIP-2200 requires this much gas to be present for an SSTORE.
      return ResultError();
    }

    // Find the original value of this key, before the transaction.
    uint256 original_value;
    if (!state.storage_values_before_transaction.contains({account_address, key})) {
      // This is the first time we are changing this value. Lookup the value in the world state.
      original_value = EXPECT(ContractStorage::ReadIntegerKey(
          world_state.GetChainState().CurrentVersionedParameters(), key, account_id, world_state));

      // And save it for next time.
      state.storage_values_before_transaction.emplace(std::pair{account_address, key},
                                                      original_value);
    } else {
      // We have already changed this value. Lookup the stored value before the transaction.
      original_value = state.storage_values_before_transaction.at({account_address, key});
    }

    // Find the current value, before this write.
    uint256 current_value = EXPECT(ContractStorage::ReadIntegerKey(
        world_state.GetChainState().CurrentVersionedParameters(), key, account_id, world_state));

    // This implements the gas logic from EIP-3529. Defined in Geth by
    // `operations_acl.go:gasSStoreEIP3529`.
    static constexpr std::int64_t kClearingRefund = 5000 - 2100 + 1900;
    std::uint64_t gas_cost = 0;

    // Check the slot presence in the warm access list.
    if (!state.warm_storage_slots.contains({account_address, key})) {
      gas_cost += 2100;
      state.warm_storage_slots.emplace(account_address, key);
    }

    if (current_value == new_value) {
      // This is a no-op.
      return resource_manager.ConsumeGas(gas_cost + 100);
    }

    if (original_value == current_value) {
      if (original_value == 0) {
        // This is creating a slot.
        return resource_manager.ConsumeGas(gas_cost + 20000);
      }

      if (new_value == 0) {
        // This is deleting a slot. Add a refund.
        state.gas_refund_deltas_to_apply.emplace_back(kClearingRefund);
      }

      return resource_manager.ConsumeGas(gas_cost + (5000 - 2100));
    }

    if (original_value != 0) {
      if (current_value == 0) {
        // This is recreating a slot. Subtract the refund.
        state.gas_refund_deltas_to_apply.emplace_back(-kClearingRefund);
      } else if (new_value == 0) {
        // This is deleting a slot. Add the refund.
        state.gas_refund_deltas_to_apply.emplace_back(kClearingRefund);
      }
    }

    if (original_value == new_value) {
      if (original_value == 0) {
        // Reset to original non-existent slot.
        state.gas_refund_deltas_to_apply.emplace_back(20000 - 100);
      } else {
        // Reset to original existing slot.
        state.gas_refund_deltas_to_apply.emplace_back((5000 - 2100) - 100);
      }
    }

    return resource_manager.ConsumeGas(gas_cost + 100);
  }

  void OnTransactionStart(const WorldStateModifier& world_state,
                          const TransactionView& transaction) {
    // Reset the state.
    state = {};

    // Mark the precompile addresses as warm.
    for (std::size_t i = 1; i <= 0xa; i++) {
      MarkAddressAsWarm(AddressFromInt(i));
    }

    // Mark the sender and receiver of the transaction as warm.
    MarkAddressAsWarm(transaction.from);
    if (transaction.transaction_type != TransactionType::CREATE_CONTRACT) {
      MarkAddressAsWarm(transaction.to);
    }

    // Mark the coinbase address as warm.
    MarkAddressAsWarm(world_state.GetChainState().CoinbaseAddress());
  }

  // This is called at the end of a transaction, and refunds the appropriate amount of gas. In Geth
  // this is processed in state_transition.go:refundGas
  void ProcessGasRefunds(ExecutionResourceManager& transaction_resource_manager) {
    // Count up the gas refund deltas to come to a total refund.
    std::int64_t total_refund = 0;
    for (std::int64_t delta : state.gas_refund_deltas_to_apply) {
      total_refund += delta;

      // The refund can never drop below zero.
      RELEASE_ASSERT(total_refund >= 0);
    }

    // Cap the total refund to one fifth of the total gas used (defined in EIP-3529).
    total_refund = std::min<std::int64_t>(total_refund,
                                          transaction_resource_manager.GetTotalGasConsumed() / 5);

    // And refund this gas to the transaction.
    transaction_resource_manager.RefundGas(total_refund);
  }

  Checkpoint CreateCheckpoint() {
    return Checkpoint{state};
  }

  void RevertToCheckpoint(const Checkpoint& checkpoint) {
    state = checkpoint.state;
  }

private:
  State state;
};

#else

// This is a dummy implementation which crashes if called. This is required as `if constexpr
// (kTestingWithEthereumGasModel)` code still needs to compile even when
// `kTestingWithEthereumGasModel` is false (if it is not itself in a templated method).
struct EthereumStorageGasManager {
  struct Checkpoint {};

  Result<void> ConsumeAccountAccessGas(ExecutionResourceManager&, Address) {
    RELEASE_ASSERT(false);
    return ResultOk();
  }

  void MarkAddressAsWarm(Address) {
    RELEASE_ASSERT(false);
  }

  bool AddressIsWarm(Address) const {
    RELEASE_ASSERT(false);
    return false;
  }

  Result<void> ConsumeAccessListGas(ExecutionResourceManager&, const EthereumAccessList&) {
    RELEASE_ASSERT(false);
    return ResultOk();
  }

  Result<void> ConsumeSLOADGas(ExecutionResourceManager&, Address, uint256) {
    RELEASE_ASSERT(false);
    return ResultOk();
  }

  Result<void> ConsumeSSTOREGas(ExecutionResourceManager&, WorldStateModifier&, AccountId, Address,
                                uint256, uint256) {
    RELEASE_ASSERT(false);
    return ResultOk();
  }

  void OnTransactionStart(const WorldStateModifier&, const TransactionView&) {
    RELEASE_ASSERT(false);
  }

  void ProcessGasRefunds(ExecutionResourceManager&) {
    RELEASE_ASSERT(false);
  }

  Checkpoint CreateCheckpoint() {
    RELEASE_ASSERT(false);
    return Checkpoint{};
  }

  void RevertToCheckpoint(const Checkpoint&) {
    RELEASE_ASSERT(false);
  }
};

#endif

}  // namespace somnia