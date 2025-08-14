#pragma once

#include "somnia/test/transaction_generator.h"

namespace somnia {

// This transaction generator transfers ERC-20 token between random accounts.
struct ERC20TransactionGenerator : TransactionGenerator {
  static inline const Address kTestTokenContractAddress =
      HexToArray<Address>("0xa86b188689B2754Eab101817CC3014d55DC8cCE8");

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

    // Deploy the test token using the first test account.
    Contract test_token_contract = ContractLoader::LoadContract("TestToken");
    if (!genesis_block_generator.HasAccount(kTestTokenContractAddress)) {
      genesis_block_generator.DeployEnshrinedContract(
          user_set[0].address, kTestTokenContractAddress, test_token_contract.GetDeploymentCode());
    }

    // Distribute ERC-20 balance to each genesis user.
    for (const auto& user : user_set) {
      TransactionOwned transaction;
      transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
      transaction.nonce = 0;
      transaction.value = 0;
      transaction.from = user_set[0].address;
      transaction.to = kTestTokenContractAddress;
      transaction.execution_gas_limit = kMaxPossibleGas;
      test_token_contract.EncodeFunctionCall(transaction.data, "transfer", user.address,
                                             uint256(1) << uint256(100));
      genesis_block_generator.ExecuteTransaction(transaction);
    }
  }

  virtual TransactionOwned CreateRandomTransaction(const TestUserSet& receiver_user_set,
                                                   const TestUserSet& sender_user_set) override {
    const auto& from = sender_user_set.GetRandomTestUser();
    const auto& to = receiver_user_set.GetRandomTestUser();

    static Contract kTestTokenContract = ContractLoader::LoadContract("TestToken");
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 0;
    transaction.from = from.address;
    transaction.to = kTestTokenContractAddress;
    transaction.execution_gas_limit = 500000;
    kTestTokenContract.EncodeFunctionCall(transaction.data, "transfer", to.address, uint256(1));
    return transaction;
  }
};

}  // namespace somnia