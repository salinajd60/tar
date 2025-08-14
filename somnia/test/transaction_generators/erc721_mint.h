#pragma once

#include "somnia/lib/logging.h"
#include "somnia/test/transaction_generator.h"

namespace somnia {

// This transaction generator mints ERC-732 tokens to a random account.
struct ERC721TransactionGenerator : TransactionGenerator {
  static inline const Address kTestERC721ContractAddress = NonRandomAddress(200);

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

    // Deploy the test ERC-721 using the first test account.
    static Contract kTestERC721Contract = ContractLoader::LoadContract("TestERC721");
    if (!genesis_block_generator.HasAccount(kTestERC721ContractAddress)) {
      genesis_block_generator.DeployEnshrinedContract(
          user_set[0].address, kTestERC721ContractAddress, kTestERC721Contract.GetDeploymentCode());
    }
  }

  virtual TransactionOwned CreateRandomTransaction(const TestUserSet& receiver_user_set,
                                                   const TestUserSet& sender_user_set) override {
    // Choose a recipient for the NFT.
    const auto& to = receiver_user_set.GetRandomTestUser();

    static Contract kTestERC721Contract = ContractLoader::LoadContract("TestERC721");
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 0;
    transaction.from = receiver_user_set[0].address;
    transaction.to = kTestERC721ContractAddress;
    transaction.execution_gas_limit = 500000;
    kTestERC721Contract.EncodeFunctionCall(transaction.data, "mint", to.address);
    return transaction;
  }
};

}  // namespace somnia