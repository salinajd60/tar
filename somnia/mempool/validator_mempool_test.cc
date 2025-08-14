
#include "validator_mempool.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/logging.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include "somnia/transport/peer_network.h"

#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::mempool;

struct DefaultMempoolTestPolicy final {
  static void UpdateParameters(ChainParameters&) {};
};

template <typename Policy>
struct ValidatorMempoolTestHarness : ::testing::Test {
  VersionedProtocolParameters versioned_parameters;
  ChainParameters chain_parameters = [] {
    // Use a zero block interval in order to potentially create a block after every tick.
    ChainParameters parameters;
    parameters.local_parameters.data_chain_block_creation_interval = std::chrono::milliseconds(0);
    Policy::UpdateParameters(parameters);
    return parameters;
  }();
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, 10);
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  MempoolCallbackProcessor callback_processor;
  Address our_address = NonRandomAddress(10000);
  MockedPeerNetworkTransport peer_network_transport;
  ValidatorMempool validator_mempool{chain_parameters, world_state, callback_processor, our_address,
                                     peer_network_transport};
  UnorderedMap<std::vector<std::uint8_t>, MempoolResult<void>> submission_results;

  ValidatorMempoolTestHarness() {
    // Create the singleton state.
    SingletonKey singleton_key;
    EXPECT(world_state_modifier.singleton_state.CreateValue(singleton_key));
  }

  void SetAccountBalance(std::uint64_t account_index, uint256 balance) {
    TestBalanceManager::SetBalance(*EXPECT(world_state_modifier.GetOrCreateAccountHandleView(
                                       test_user_set[account_index].address)),
                                   balance);
  }

  MempoolTransaction CreateTransaction(std::uint64_t sender_index, std::uint64_t nonce,
                                       uint256 required_cost,
                                       Optional<uint256> gas_price_limit = {}) {
    // Create the transaction.
    TransactionView transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.from = test_user_set[sender_index].address;
    transaction.to = ZeroAddress();
    transaction.nonce = nonce;
    transaction.execution_gas_limit = transaction.GetBaseExecutionGasFee(
        chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters());
    uint256 execution_gas_price =
        gas_price_limit.value_or(GasPriceOracle::GetGasPrice({}, versioned_parameters));
    RELEASE_ASSERT(required_cost >= execution_gas_price * transaction.execution_gas_limit);
    transaction.value = required_cost - (execution_gas_price * transaction.execution_gas_limit);
    transaction.gas_price_limit = execution_gas_price;

    // Encode and sign the transaction.
    MempoolTransaction mempool_transaction;
    TransactionBundleEncoder::EncodeAndSignSingleTransaction(
        chain_parameters, transaction,
        test_user_set[sender_index].private_keys->GetECDSAPrivateKey(),
        mempool_transaction.encoded_transaction_data);

    // Add the submission callback.
    mempool_transaction.submission_callback =
        [this, transaction = mempool_transaction.encoded_transaction_data](
            auto, MempoolResult<void> result) { submission_results[transaction] = result; };

    return mempool_transaction;
  }

  std::vector<TransactionReceipt>
  ExecuteDataChainBlock(DataChainBlockNumber data_chain_block_number, ByteSpanConst encoded_block) {
    // First create and commit the block.
    validator_mempool.OnDataChainBlockCreated(ProposerThread{},
                                              HashFromInt(data_chain_block_number));
    validator_mempool.OnDataChainBlockCommitted(ProposerThread{}, data_chain_block_number);

    // Decode the block, collecting the transactions and receipts.
    ByteSpanConst encoded_transaction_bundle;
    smash::SmashDecoder block_decoder{encoded_block};
    std::vector<TransactionView> transactions;
    std::vector<TransactionReceipt> receipts;
    while (block_decoder.BytesRemaining() > 0) {
      RELEASE_ASSERT(block_decoder.TryRead(encoded_transaction_bundle));

      if (TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle) ==
          TransactionBundleType::SINGLE_TRANSACTION) {
        // This is a non-batched transaction. Decode the transaction.
        TransactionView& transaction = transactions.emplace_back();
        RELEASE_ASSERT(TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
            chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
            encoded_transaction_bundle, std::nullopt, transaction));

        // And execute the transaction.
        receipts.emplace_back(ExecuteTransaction(transaction));
      } else {
        // This is a transaction batch. Decode the batch.
        std::vector<TransactionView> batch_transactions;
        batch_transactions.resize(
            TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle));
        RELEASE_ASSERT(TransactionBundleDecoder::DecodeWithoutValidatingTransactionBatch(
            encoded_transaction_bundle, batch_transactions));

        // And execute each transaction.
        for (const TransactionView& transaction : batch_transactions) {
          transactions.emplace_back(transaction);
          receipts.emplace_back(ExecuteTransaction(transaction));
        }
      }
    }

    // Then notify the validator mempool.
    validator_mempool.OnOurDataChainBlockExecuted(ExecutionThread{},
                                                  HashFromInt(data_chain_block_number),
                                                  encoded_block, transactions, receipts);

    // And return the receipts.
    return receipts;
  }

  TransactionReceipt ExecuteTransaction(const TransactionView& transaction) {
    TransactionReceipt receipt;
    if (!EXPECT(world_state_modifier.account_state.GetReference(transaction.from))) {
      receipt.status = TransactionStatus::ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST;
      return receipt;
    }

    // Get the sender.
    ExecutionAccountHandleView sender_account =
        EXPECT(world_state_modifier.GetOrCreateAccountHandleView(transaction.from));

    // Check the transaction nonce.
    if (sender_account->account_transaction_nonce != transaction.nonce) {
      receipt.status = TransactionStatus::ERROR_INCORRECT_NONCE;
      return receipt;
    }

    uint256 execution_gas_price = GasPriceOracle::GetGasPrice({}, versioned_parameters);

    // Check the required balance against the full gas limit.
    if (sender_account->GetBalance() <
        transaction.value + execution_gas_price * transaction.execution_gas_limit) {
      receipt.status = TransactionStatus::ERROR_NOT_ENOUGH_BALANCE;
      return receipt;
    }

    // Update the balance assuming half of the gas limit was consumed.
    TestBalanceManager::SetBalance(*sender_account,
                                   sender_account->GetBalance() - transaction.value);
    TestBalanceManager::SetBalance(
        *sender_account,
        sender_account->GetBalance() -
            (execution_gas_price * (transaction.execution_gas_limit / 2)));

    // And update the account nonce.
    sender_account->account_transaction_nonce = transaction.nonce + 1;
    receipt.status = TransactionStatus::SUCCESS;
    return receipt;
  }

  std::vector<std::vector<std::uint8_t>> ParseDataChainBlock(ByteSpanConst encoded_block) {
    // Pull out each transaction bundle in the data chain block.
    std::vector<std::vector<std::uint8_t>> result;
    smash::SmashDecoder decoder{encoded_block};
    while (decoder.BytesRemaining() > 0) {
      RELEASE_ASSERT(decoder.TryRead(result.emplace_back()));
    }
    return result;
  }

  void TickWorkerCores() {
    // We tick multiple times in case there is dependent behaviour between the ticks.
    for (std::size_t tick_index = 0; tick_index < 10; tick_index++) {
      for (std::size_t i = 0; i < chain_parameters.local_parameters.num_validation_workers; i++) {
        validator_mempool.TickValidatorShard(ValidationThread{}, i);
      }
      validator_mempool.TickExecutionCore(ExecutionThread{}, world_state, true);
      callback_processor.ProcessCallbacks(ProposerThread{});
    }
  }

  std::pair<FrontendResources, std::vector<std::uint8_t>> ExpectNewDataChainBlock() {
    // Tick in order to give the chance to create a new block.
    TickWorkerCores();

    // Then try and get the block.
    auto block = validator_mempool.TryPopCreatedDataChainBlock(ProposerThread{});
    if (block) {
      return *block;
    } else {
      spdlog::critical("Could not get expected data chain block");
      RELEASE_ASSERT(false);
      return {{}, {}};
    }
  }

  void ExpectNoNewDataChainBlock() {
    // Make sure there is not currently a block.
    RELEASE_ASSERT(!validator_mempool.TryPopCreatedDataChainBlock(ProposerThread{}));

    // Tick to give the chance for a new block to be created.
    TickWorkerCores();

    // Make sure there is no block still.
    RELEASE_ASSERT(!validator_mempool.TryPopCreatedDataChainBlock(ProposerThread{}));
  }
};

using ValidatorMempoolTest = ValidatorMempoolTestHarness<DefaultMempoolTestPolicy>;

TEST_F(ValidatorMempoolTest, Validator) {
  // Create the account.
  SetAccountBalance(0, Somi(100));

  // Add two transactions from the same users and incrementing nonces.
  auto first_transaction = CreateTransaction(0, 0, Somi(1));
  auto second_transaction = CreateTransaction(0, 1, Somi(1));
  validator_mempool.AddTransaction(AnyThread{}, first_transaction);
  validator_mempool.AddTransaction(AnyThread{}, second_transaction);

  // Then tick until we have a new block.
  auto [frontend_resources, encoded_block] = ExpectNewDataChainBlock();

  // The transaction submission callbacks should have been fired with a successful result.
  ASSERT_EQ(submission_results.size(), 2);
  ASSERT_EQ(submission_results.at(first_transaction.encoded_transaction_data),
            MempoolResult<void>());
  ASSERT_EQ(submission_results.at(second_transaction.encoded_transaction_data),
            MempoolResult<void>());

  // The frontend resources should be two ECDSA transactions.
  ASSERT_EQ(frontend_resources.validation_gas,
            chain_parameters.protocol_parameters.ecdsa_validation_gas * 2);

  // And the encoded block should contain the two transactions.
  auto included_bundles = ParseDataChainBlock(encoded_block);
  ASSERT_EQ(included_bundles.size(), 2);
  ASSERT_BYTES_EQ(included_bundles[0], first_transaction.encoded_transaction_data);
  ASSERT_BYTES_EQ(included_bundles[1], second_transaction.encoded_transaction_data);
}

TEST_F(ValidatorMempoolTest, OutOfOrderNonce) {
  // Create the account.
  SetAccountBalance(0, Somi(100));

  // Add two transactions from the same users and with a nonce gap in between.
  auto first_transaction = CreateTransaction(0, 0, Somi(1));
  auto second_transaction = CreateTransaction(0, 2, Somi(1));
  validator_mempool.AddTransaction(AnyThread{}, first_transaction);
  validator_mempool.AddTransaction(AnyThread{}, second_transaction);

  // Then tick until we have a new block.
  auto [frontend_resources, encoded_block] = ExpectNewDataChainBlock();

  // The transaction submission callbacks should have been fired with a successful result, as we
  // allow "future" transaction nonces to enter the mempool.
  ASSERT_EQ(submission_results.size(), 2);
  ASSERT_EQ(submission_results.at(first_transaction.encoded_transaction_data),
            MempoolResult<void>());
  ASSERT_EQ(submission_results.at(second_transaction.encoded_transaction_data),
            MempoolResult<void>());

  // And the encoded block should contain only the first transaction.
  auto included_bundles = ParseDataChainBlock(encoded_block);
  ASSERT_EQ(included_bundles.size(), 1);
  ASSERT_BYTES_EQ(included_bundles[0], first_transaction.encoded_transaction_data);

  // Then execute this data chain block.
  ExecuteDataChainBlock(0, encoded_block);

  // We should not be able to create another block, as we are missing nonce 1.
  ExpectNoNewDataChainBlock();

  // Add a third transaction, with nonce 1.
  auto third_transaction = CreateTransaction(0, 1, Somi(1));
  validator_mempool.AddTransaction(AnyThread{}, third_transaction);

  // Then create another data chain block.
  auto second_block = ExpectNewDataChainBlock();

  // This should contain the transactions with nonce 1 and 2.
  included_bundles = ParseDataChainBlock(second_block.second);
  ASSERT_EQ(included_bundles.size(), 2);
  ASSERT_BYTES_EQ(included_bundles[0], third_transaction.encoded_transaction_data);
  ASSERT_BYTES_EQ(included_bundles[1], second_transaction.encoded_transaction_data);
}

TEST_F(ValidatorMempoolTest, OutOfBandTransaction) {
  // Create the account.
  SetAccountBalance(0, Somi(100));

  // Add a transaction from this user, and create a new block from it.
  auto first_transaction = CreateTransaction(0, 0, Somi(1));
  validator_mempool.AddTransaction(AnyThread{}, first_transaction);
  auto first_block = ExpectNewDataChainBlock();
  ASSERT_EQ(ParseDataChainBlock(first_block.second).size(), 1);

  // Add another transaction from this user, and create another block from it.
  auto second_transaction = CreateTransaction(0, 1, Somi(1));
  validator_mempool.AddTransaction(AnyThread{}, second_transaction);
  auto second_block = ExpectNewDataChainBlock();
  ASSERT_EQ(ParseDataChainBlock(second_block.second).size(), 1);

  // Before we execute either data chain block, drain the balance of this user. This simulates an
  // out-of-band transaction from another data chain.
  SetAccountBalance(0, 0);

  // Then execute the first data chain block we created.
  auto receipts = ExecuteDataChainBlock(0, first_block.second);

  // This should have failed as the sender doesn't have enough money.
  ASSERT_EQ(receipts.size(), 1);
  ASSERT_EQ(receipts[0].status, TransactionStatus::ERROR_NOT_ENOUGH_BALANCE);

  // The in flight transaction tracker should have blocked transactions from this sender until all
  // in-flight transactions have gone through (which hasn't happened yet as we have not executed the
  // second data chain block).
  //
  // Verify all new transactions get dropped, even with a reset account balance.
  SetAccountBalance(0, Somi(100));
  for (std::uint64_t new_nonce = 0; new_nonce < 10; new_nonce++) {
    // Add a transaction with this nonce.
    auto transaction = CreateTransaction(0, new_nonce, Somi(1));
    validator_mempool.AddTransaction(AnyThread{}, transaction);

    // Expect us to not be able to create a new block as we have in-flight transactions.
    ExpectNoNewDataChainBlock();
  }

  // Then execute the second data chain block, which will flush all in-flight transactions that had
  // gotten through.
  receipts = ExecuteDataChainBlock(1, second_block.second);

  // This should also fail execution as the nonce will be incorrect.
  ASSERT_EQ(receipts.size(), 1);
  ASSERT_EQ(receipts[0].status, TransactionStatus::ERROR_INCORRECT_NONCE);

  // We should not have no in-flight transactions, so the transactions we added in the loop above
  // should now get added to the next block.
  auto success_block = ExpectNewDataChainBlock();
  ASSERT_EQ(ParseDataChainBlock(success_block.second).size(), 10);
}

TEST_F(ValidatorMempoolTest, EpochChange) {
  // Create the account.
  SetAccountBalance(0, Somi(100));

  // Create four blocks with one transaction in each.
  std::vector<std::vector<std::uint8_t>> blocks;
  for (std::size_t i = 0; i < 4; i++) {
    auto transaction = CreateTransaction(0, i, Somi(1));
    validator_mempool.AddTransaction(AnyThread{}, transaction);
    auto block = ExpectNewDataChainBlock();
    ASSERT_EQ(ParseDataChainBlock(block.second).size(), 1);
    blocks.emplace_back(block.second);
  }

  // Commit and execute the first two.
  ExecuteDataChainBlock(0, blocks[0]);
  ExecuteDataChainBlock(1, blocks[1]);

  // Then start a new epoch.
  validator_mempool.OnEpochStarted(ProposerThread{});

  // We should be able to collect the two blocks again that didn't make the previous epoch.
  auto block = ExpectNewDataChainBlock();
  ASSERT_EQ(block.second, blocks[2]);
  block = ExpectNewDataChainBlock();
  ASSERT_EQ(block.second, blocks[3]);

  // And we should not be able to collect any more.
  ExpectNoNewDataChainBlock();
}

struct BaseGasPriceMempoolTestPolicy final {
  static void UpdateParameters(ChainParameters& parameters) {
    parameters.protocol_parameters.ForEachVersionedParameters(
        [](VersionedProtocolParameters& vpp) { vpp.enable_dynamic_gas_price = false; });
  };
};
using MempoolTestForBaseFee = ValidatorMempoolTestHarness<BaseGasPriceMempoolTestPolicy>;

TEST_F(MempoolTestForBaseFee, GasPriceBelowBaseFee) {
  SetAccountBalance(0, Somi(100));

  // Create a transaction under the base gas fee.
  auto transaction = CreateTransaction(0, 0, Somi(1), {1});
  validator_mempool.AddTransaction(AnyThread{}, transaction);
  ExpectNoNewDataChainBlock();

  EXPECT_EQ(submission_results.size(), 1);
  EXPECT_EQ(submission_results.begin()->second.error(),
            MempoolStatusCode::GAS_PRICE_BELOW_BASE_FEE);
}

struct DynamicGasPriceMempoolTestPolicy final {
  static void UpdateParameters(ChainParameters& parameters) {
    parameters.protocol_parameters.ForEachVersionedParameters(
        [](VersionedProtocolParameters& vpp) { vpp.enable_dynamic_gas_price = true; });
  };
};
using MempoolTestForDynamicFee = ValidatorMempoolTestHarness<DynamicGasPriceMempoolTestPolicy>;

TEST_F(MempoolTestForDynamicFee, GasPriceBelowDynamicFee) {
  SetAccountBalance(0, Somi(10000));

  // Override the gas price to be high.
  world_state.chain_state.GetGasPriceOracle().SetGasPriceForNextBlock(MicroSomi(1000));

  // Create a transaction above the base gas fee but below the dynamic fee.
  auto transaction = CreateTransaction(0, 0, Somi(1000), MicroSomi(1));
  validator_mempool.AddTransaction(AnyThread{}, transaction);

  // The transaction will be able to be executed at a later time,
  // so we would expect no new block here.
  ExpectNoNewDataChainBlock();

  // The transaction made it into the queue for transactions
  // to be processed later.
  EXPECT_EQ(submission_results.size(), 1);
  EXPECT_EQ(submission_results.begin()->second.error(), MempoolStatusCode::SUCCESS);

  // Set the gas price to something that will allow the transaction
  // to be processed now.
  world_state.chain_state.GetGasPriceOracle().SetGasPriceForNextBlock(NanoSomi(30));
  ExpectNewDataChainBlock();
}