#pragma once

#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_log_storage.h"

namespace somnia {

// This uniswap generator does random swaps on a uniswap pool.
//
// It loads a transaction log which deploys uniswap v3, taken using the somnia-v3-interactions
// repository.
struct UniswapTransactionGenerator : TransactionGenerator {
  static inline const Address kOwnerAddress =
      HexToArray<Address>("0x12a76e09BaE1934265a1aeA2812E0c772F372f8d");
  static inline const Address kTokenAAddress =
      HexToArray<Address>("0xd80A4f302a0e2d613c19d82fcfdc98022F4e4D14");
  static inline const Address kTokenBAddress =
      HexToArray<Address>("0xFd245B5c9aF568e32dE50533a5F4a4E3efFd246c");
  static inline const uint256 kPoolFee = 500;
  static inline const Address kSwapRouterAddress =
      HexToArray<Address>("0xc33e8D7Fc58Ed64Eb8aaa25B72a90BDb6484a932");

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

    // Apply the transaction log that deploys uniswap.
    TransactionLogStorage::ApplyStoredTransactionLog(
        HexToArray<Hash>("0x0f590b7b4f1044a2ffff83328f94832e8ac0e131b37cfa54b21e711acf12d9eb"),
        genesis_block_generator);

    // Then distribute balance to each user on both tokens.
    constexpr std::uint32_t kTransferFunctionSelector = SwapEndian(0xa9059cbb);
    for (const auto& user : user_set) {
      for (const auto& token_address : {kTokenAAddress, kTokenBAddress}) {
        TransactionOwned transaction;
        transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
        transaction.nonce = 0;
        transaction.value = 0;
        transaction.from = kOwnerAddress;
        transaction.to = token_address;
        transaction.execution_gas_limit = kMaxPossibleGas;
        Contract::EncodeFunctionCallWithSelector(transaction.data, kTransferFunctionSelector,
                                                 user.address, Somi(1000));
        genesis_block_generator.ExecuteTransaction(transaction);
      }
    }

    // Then approve the full amount on each token to the swap router.
    constexpr std::uint32_t kApproveFunctionSelector = SwapEndian(0x095ea7b3);
    for (const auto& user : user_set) {
      for (const auto& token_address : {kTokenAAddress, kTokenBAddress}) {
        TransactionOwned transaction;
        transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
        transaction.nonce = 0;
        transaction.value = 0;
        transaction.from = user.address;
        transaction.to = token_address;
        transaction.execution_gas_limit = kMaxPossibleGas;
        Contract::EncodeFunctionCallWithSelector(transaction.data, kApproveFunctionSelector,
                                                 kSwapRouterAddress, Somi(1000));
        genesis_block_generator.ExecuteTransaction(transaction);
      }
    }
  }

  virtual TransactionOwned CreateRandomTransaction(const TestUserSet& receiver_user_set,
                                                   const TestUserSet& sender_user_set) override {
    const auto& from = sender_user_set.GetRandomTestUser();

    static Contract kTestTokenContract = ContractLoader::LoadContract("TestToken");
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 0;
    transaction.from = from.address;
    transaction.to = kSwapRouterAddress;
    transaction.execution_gas_limit = 1000000000;

    // Pick a swap direction.
    bool a_to_b = RandomDouble(0, 1) < 0.5;

    // This matches the type here, but for some reason with `deadline` ommitted:
    // https://github.com/Uniswap/v3-periphery/blob/0682387198a24c7cd63566a2c58398533860a5d1/contracts/interfaces/ISwapRouter.sol#L10
    using ExactInputSingleParams =
        std::tuple<Address, Address, uint256, Address, uint256, uint256, uint256>;
    ExactInputSingleParams parameters;
    std::get<0>(parameters) = a_to_b ? kTokenAAddress : kTokenBAddress;
    std::get<1>(parameters) = a_to_b ? kTokenBAddress : kTokenAAddress;
    std::get<2>(parameters) = kPoolFee;
    std::get<3>(parameters) = from.address;
    std::get<4>(parameters) = NanoSomi(1e5);
    std::get<5>(parameters) = 0;
    std::get<6>(parameters) = 0;

    // Encode the call data.
    constexpr std::uint32_t kExactInputSingleSelector = SwapEndian(0x04e45aaf);
    Contract::EncodeFunctionCallWithSelector(transaction.data, kExactInputSingleSelector,
                                             parameters);
    return transaction;
  }
};

}  // namespace somnia