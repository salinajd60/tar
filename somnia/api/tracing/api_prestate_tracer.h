#pragma once

#include "somnia/api/api_common.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/lib/logging.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/contract_storage.impl.h"

namespace somnia::api {

// This is the `prestateTracer` Ethereum tracer. Geth's implementation is in
// eth/tracers/prestate.go.
//
// Geth's implementation of this tracer actually inspects the stack of each state reading operation
// in order to know what is being read. We instead use the WorldStateRecording as that
// already has all accessed data, however we still need to inspect the stack for storage operations,
// as the WorldStateRecording contains the ContractStorage keys whos actual EVM keys are
// not directly recoverable.
//
struct APIPrestateTracer : public ExecutionTracer {
  // This struct represents the `account` struct in Geth's prestate.go.
  struct JSONAccount {
    json::Quantity<uint256> balance = uint256{0};
    std::optional<json::HexEncodedBytes> code;
    std::uint64_t nonce = 0;
    std::map<json::FixedData<Hash>, Hash> storage;
  };

  // This type represents the `stateMap` type in Geth's prestate.go.
  using JSONStateMap = std::map<json::FixedData<Address>, JSONAccount>;

  // This is the accessed state before the transaction is applied.
  JSONStateMap pre_state;

  // This is the accessed state after the transaction is applied.
  JSONStateMap post_state;

  // The pre-state tracer gets given the actual executed pre-state, as it uses this to know which
  // accounts get accessed.
  APIPrestateTracer(const WorldStateRecording& execution_recording)
  : execution_recording{execution_recording} {}

  virtual void PreTransaction(const TransactionView& transaction,
                              const WorldStateModifier& in_world_state) override {
    RELEASE_ASSERT(!world_state);
    world_state = &in_world_state;

    // Add all accessed accounts to the pre-state. This will include all accounts accessed or
    // created during the transaction. We can only add accounts that are included in the recording,
    // as when tracing that is the only data available in the database.
    for (const auto& [address, _] : execution_recording.account_state.values_before_recording) {
      if (LIKELY(pre_state.contains(address))) {
        // This account is already in the pre-state.
        return;
      }

      auto account_value = world_state->account_state.GetWithoutModifyingDatabase(address);
      if (!account_value) {
        pre_state[address] = JSONAccount{};
      } else {
        pre_state[address] = GetJSONAccountData(address, account_value.value());
      }
    }
  }

  virtual void StorageSlotAccessed(const Address& execution_address, const uint256& key,
                                   const uint256& value_before_access) override {
    // Load the account being used for storage.
    Optional<ExecutionAccountState> execution_account =
        world_state->account_state.GetWithoutModifyingDatabase(execution_address);
    // This account must exist if it is the execution account.
    RELEASE_ASSERT(execution_account);

    if (!pre_state.contains(execution_address)) {
      // This account is not in the pre-state. This should not happen as the pre-state should have
      // been filled in with all accessed accounts, but we load the account regardless.
      pre_state[execution_address] = GetJSONAccountData(execution_address, *execution_account);
    }

    JSONAccount& pre_account_state = pre_state[execution_address];
    if (pre_account_state.storage.contains(HashFromInt(key))) {
      // This storage value has already been added to the pre-state.
      return;
    }

    // And add it to the pre-state.
    pre_account_state.storage[HashFromInt(key)] = HashFromInt(value_before_access);
  }

  virtual void PostTransaction(const TransactionReceipt& receipt, WorldStateModifier&) override {
    // For each account in the pre-state, load the post-state after the transaction has finished.
    for (const auto& [address, pre_account_state] : pre_state) {
      // Load the account from the world state.
      Optional<ExecutionAccountState> account =
          world_state->account_state.GetWithoutModifyingDatabase(address.value);
      if (!account) {
        // This account has been deleted, so we skip from the post-state.
        continue;
      }

      // Load the JSON post state.
      JSONAccount& post_account_state = post_state[address];
      post_account_state = GetJSONAccountData(address.value, *account);

      // And load the post value of all storage in the pre-state.
      for (const auto& [key, value] : pre_account_state.storage) {
        // Load the current value.
        Optional<uint256> new_value = ContractStorage::LookupIntegerKey(
            Uint256FromHash(key.value), account->account_id, *world_state);

        // Set it into the post-state.
        post_account_state.storage[key] = HashFromInt(new_value.value_or(0));
      }
    }
  }

private:
  const WorldStateRecording& execution_recording;
  const WorldStateModifier* world_state = nullptr;

  JSONAccount GetJSONAccountData(const Address& address, const ExecutionAccountState& account) {
    JSONAccount json_account;
    json_account.balance = account.GetBalance();
    json_account.nonce = account.account_transaction_nonce;

    if (account.IsContract()) {
      // Load the contract code.
      json_account.code.emplace();
      world_state->GetContractWithoutModifyingCache(address, account, json_account.code->data);
    }

    return json_account;
  }
};

}  // namespace somnia::api