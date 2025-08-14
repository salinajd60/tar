#pragma once

#include "somnia/test/transaction_generator.h"

namespace somnia {

// This transaction generator just transfers native token between random accounts.
struct NativeBalanceTransactionGenerator : TransactionGenerator {
  virtual void ApplyGenesisState(const TestUserSet& user_set,
                                 GenesisBlockGenerator& genesis_block_generator) override {
    // Add all accounts as genesis accounts.
    for (const auto& account : user_set) {
      if (genesis_block_generator.HasAccount(account.address)) {
        continue;
      }
      genesis_block_generator.AddAccount(account.address, uint256(1) << uint256(200), 0,
                                         std::nullopt);
    }
  }

  virtual TransactionOwned CreateRandomTransaction(const TestUserSet& receiver_user_set,
                                                   const TestUserSet& sender_user_set) override {
    const auto& from = sender_user_set.GetRandomTestUser();
    const auto& to = receiver_user_set.GetRandomTestUser();

    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 1;
    transaction.from = from.address;
    transaction.to = to.address;
    transaction.execution_gas_limit = 21000;
    return transaction;
  }
};

}  // namespace somnia