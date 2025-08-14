#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/json.h"
#include "somnia/state/balance_manager.h"
#include "somnia/state/contract_storage.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/state/execution_state.h"

namespace somnia {

// This is the JSON format for a Thinkpol test.
struct JSONTestFile {
  std::string name;
  // Can be one of "standard" or "simulated".
  std::string executionMode;
  json::Quantity<std::uint64_t> gasUsed;

  struct AccessListEntry {
    Address address;
    std::vector<json::Quantity<uint256>> storageKeys;
  };
  struct Transaction {
    Address from;
    std::optional<Address> to;
    json::Quantity<std::uint64_t> gas;
    std::optional<json::Quantity<uint256>> gasPrice;
    std::optional<json::Quantity<uint256>> maxFeePerGas;
    std::optional<json::Quantity<uint256>> maxPriorityFeePerGas;
    json::HexEncodedBytes data;
    json::Quantity<std::uint64_t> nonce;
    json::Quantity<uint256> value;
    std::optional<std::vector<AccessListEntry>> accessList;
    std::optional<std::vector<Hash>> blobVersionedHashes;
  };
  Transaction transaction;

  struct Block {
    json::Quantity<LedgerBlockNumber> number;
    Address miner;
    json::Quantity<std::uint64_t> timestamp;
    json::Quantity<std::uint64_t> gasLimit;
    json::Quantity<uint256> baseFeePerGas;
    std::optional<json::Quantity<std::uint64_t>> excessBlobGas;
    Hash mixHash;
    std::optional<Hash> hash;
  };
  Block block;
  std::optional<std::vector<Hash>> previousBlockHashes;

  struct AccountState {
    json::Quantity<uint256> balance = uint256{0};
    std::optional<json::HexEncodedBytes> code;
    json::Quantity<std::uint64_t> nonce = 0;
    std::optional<std::map<json::Quantity<uint256>, json::Quantity<uint256>>> storage;
  };
  std::map<json::FixedData<Address>, AccountState> preState;
  std::map<json::FixedData<Address>, AccountState> postState;

  struct TraceOp {
    std::uint64_t pc;
    std::string op;
    std::uint64_t gas;
    std::uint64_t gasCost;
    std::uint64_t depth;
    std::vector<json::Quantity<uint256>> stack;
    std::optional<std::string> error;
  };
  std::optional<std::vector<TraceOp>> trace;

  void LoadPrestate(WorldState& world_state) const {
    // Create a modifier, which is required to use the contract storage class.
    WorldStateModifier world_state_modifier{world_state};

    // Add the accounts from the pre-state.
    for (const auto& [address, account_state] : preState) {
      // Create the account.
      ExecutionAccountHandleView account =
          EXPECT(world_state_modifier.GetOrCreateAccountHandleView(address.value));

      // Set the balance.
      TestBalanceManager::SetBalance(*account, account_state.balance);

      // Set this account as a contract if it has code or any non-zero storage keys.
      bool is_contract = account_state.code.has_value();
      if (account_state.storage) {
        for (const auto& [_, value] : *account_state.storage) {
          if (value.value != 0) {
            is_contract = true;
            break;
          }
        }
      }
      if (is_contract) {
        cabinet::Cabinet::ContractKey contract_key =
            world_state.cabinet.AddContract(*account_state.code);
        account->contract_key = contract_key;
        account->SetAsContractAccount();
      }

      // Set the account nonce.
      account->account_transaction_nonce = account_state.nonce;

      // Add the storage values.
      if (account_state.storage) {
        for (const auto& [key, value] : *account_state.storage) {
          EXPECT(ContractStorage::WriteIntegerKey(VersionedProtocolParameters{}, key,
                                                  account->account_id, world_state_modifier,
                                                  value));
        }
      }
    }
  }

  bool CheckPostState(WorldStateModifier& world_state_modifier) const {
    // Collect all addresses that we should consider. This includes any address from the pre-state
    // or the post-state.
    OrderedSet<Address> addresses_to_check;
    for (const auto& [address, _] : preState) {
      addresses_to_check.emplace(address.value);
    }
    for (const auto& [address, _] : postState) {
      addresses_to_check.emplace(address.value);
    }

    // Then check each account.
    bool had_any_failure = false;
    for (const auto& address : addresses_to_check) {
      // Find the expected account state by first loading the pre-state, and then potentially
      // overwriting with the post-state.
      JSONTestFile::AccountState expected_account_state;
      if (preState.contains(address)) {
        expected_account_state = preState.at(address);
      }
      if (postState.contains(address)) {
        expected_account_state = postState.at(address);
      }

      // Get or create the account in the world state.
      ExecutionAccountHandleView account =
          EXPECT(world_state_modifier.GetOrCreateAccountHandleView(address));

      // Check the balance.
      if (expected_account_state.balance.value != account->GetBalance()) {
        spdlog::error("Account {} had incorrect balance. Expected {} got {}. Delta {}.", address,
                      expected_account_state.balance.value, account->GetBalance(),
                      static_cast<int256>(expected_account_state.balance.value) -
                          static_cast<int256>(account->GetBalance()));
        had_any_failure = true;
      }

      // Check the nonce.
      if (expected_account_state.nonce.value != account->account_transaction_nonce) {
        spdlog::error("Account {} had incorrect nonce. Expected {} got {}", address,
                      expected_account_state.nonce.value, account->account_transaction_nonce);
        had_any_failure = true;
      }

      // Load the contract code.
      Optional<std::vector<std::uint8_t>> account_contract_code;
      if (account->GetContractKey()) {
        ByteSpanConst code = *world_state_modifier.GetContractHandle(account.GetKey(), account);
        account_contract_code.emplace();
        account_contract_code->assign(code.begin(), code.end());
      }
      Optional<std::vector<std::uint8_t>> expected_contract_code;
      if (expected_account_state.code) {
        expected_contract_code = expected_account_state.code->data;
      }

      // Treat empty code as no code.
      if (account_contract_code && account_contract_code->empty()) {
        account_contract_code.reset();
      }
      if (expected_contract_code && expected_contract_code->empty()) {
        expected_contract_code.reset();
      }

      // Check the contract code.
      if (account_contract_code != expected_contract_code) {
        spdlog::error("Account {} had incorrect code. Expected {} got {}", address,
                      expected_contract_code, account_contract_code);
        had_any_failure = true;
      }

      // Check the storage.
      if (expected_account_state.storage) {
        for (const auto& [key, expected_value] : *expected_account_state.storage) {
          // Lookup the value in the world state.
          Optional<uint256> value =
              ContractStorage::LookupIntegerKey(key, account->account_id, world_state_modifier);
          if (value.value_or(0) != expected_value.value) {
            spdlog::error("Account {} had incorrect storage key {}. Expected {} got {}", address,
                          key.value, expected_value.value, value);
            had_any_failure = true;
          }
        }
      }
    }

    return !had_any_failure;
  }
};

};  // namespace somnia