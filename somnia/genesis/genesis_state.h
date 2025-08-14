#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/parameters/parameters.h"

namespace somnia {

struct GenesisState {
  struct GenesisAccountState {
    uint256 balance = 0;
    Optional<std::vector<std::uint8_t>> contract_code;
    std::uint64_t account_nonce = 0;
    OrderedMap<Hash, uint256> storage_slots;

    auto CollectProperties() const {
      return smash::Properties(balance, contract_code, account_nonce, storage_slots);
    }
  };

  OrderedMap<Address, GenesisAccountState> accounts;

  void AddAccount(const std::string& ecdsa_private_key, const std::string& bls_private_key);
  void AddHardcodedAccounts();
};

}  // namespace somnia