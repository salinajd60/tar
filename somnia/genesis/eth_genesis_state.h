#pragma once

#include "genesis_state.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/json.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/common_state.h"

namespace somnia {

// We support the `geth` schema for the genesis block, which is passed in as a JSON file. The schema
// is found in https://github.com/ethereum/go-ethereum/blob/master/core/genesis.go#L57.
struct ETHGenesisState {
  struct GenesisAccountData {
    std::optional<std::map<std::string, json::Quantity<uint256>>> storage;
    std::optional<json::Quantity<uint256>> balance;
    std::optional<json::Quantity<std::uint64_t>> nonce;
    std::optional<json::HexEncodedBytes> code;
  };

  std::map<std::string, GenesisAccountData> alloc;

  GenesisState GetGenesisState() const {
    GenesisState genesis_state;

    // Add the account data.
    for (const auto& [address_hex, json_account_data] : alloc) {
      GenesisState::GenesisAccountState account_data;
      account_data.balance = json_account_data.balance ? json_account_data.balance->val() : 0;
      account_data.account_nonce = json_account_data.nonce ? json_account_data.nonce->val() : 0;
      if (json_account_data.code) {
        account_data.contract_code.emplace(json_account_data.code->data.begin(),
                                           json_account_data.code->data.end());
      }
      if (json_account_data.storage) {
        for (const auto& [key, value] : *json_account_data.storage) {
          account_data.storage_slots.emplace(HexToArray<Hash>(key), value);
        }
      }
      genesis_state.accounts.emplace(HexToArray<Address>(address_hex), std::move(account_data));
    }

    return genesis_state;
  }

  static ETHGenesisState LoadETHGenesisState(const std::string& json_path);
};

}  // namespace somnia