#include "api_client.h"
#include "api_client.impl.h"
#include "api_http_server.h"
#include "api_server.h"
#include "handlers/debug_api_handlers.h"
#include "somnia/api/api_dispatcher.h"
#include "somnia/event_loop/event_loop.h"
#include "somnia/test/common.h"
#include "somnia/test/in_process_deployment.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "tracing/api_op_tracer.h"
#include "transaction_batcher_client.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <limits>

using namespace somnia;
using namespace somnia::api;

// We integration test all RPCs by running a single-node `InProcessDeployment`, shared across all
// tests, and connecting an `APIClient`, using it to run blocking RPCs to test the API
// functionality.
struct ApiIntegrationTest : ::testing::Test {
  static inline std::unique_ptr<InProcessDeployment> deployment;
  const ChainParameters* chain_parameters;
  TestUserSet test_user_set;
  // This includes the validator address.
  TestUserSet full_user_set;
  event_loop::EventLoop api_client_event_loop{"api_test"};
  std::unique_ptr<APIClient> api_client;

  static void SetUpTestSuite() {
    // We re-use the same deployment across all tests, to amortise the chain startup. This will
    // create the deployment when any test is started.
    InProcessDeploymentParameters parameters;
    // We only run one node as we are not testing nodes interacting with each other, just the API
    // handlers.
    parameters.num_nodes = 1;
    // Run enough transactions to test the handlers.
    parameters.num_transactions_per_second_per_node = 20;
    // Use a small number of test users.
    parameters.num_test_users = 10;
    // Enable the historical indices as some RPCs rely on them.
    parameters.chain_parameters.local_parameters.enable_historical_state_indices = true;
    // Don't use transaction batches.
    parameters.use_bls_flow = false;
    // Disable any storage pruning.
    parameters.chain_parameters.local_parameters.storage_database_local_parameters
        .target_database_size_bytes = 0;
    // Use non-default ports so as not to conflict with the node test.
    parameters.first_port += 5000;
    deployment = std::make_unique<InProcessDeployment>(parameters);
  }

  static void TearDownTestSuite() {
    // Destroy the in process deployment.
    deployment.reset();
  }

  ApiIntegrationTest() {
    // Pull out the members useful in the test.
    chain_parameters = &deployment->parameters.chain_parameters;
    full_user_set = deployment->test_user_set;
    test_user_set =
        deployment->test_user_set.TestUserSetFromRange(deployment->load_tester_sender_ranges[0]);

    // And connect the API client.
    APIClientParameters api_client_parameters;
    if constexpr (kTsanEnabled) {
      // Increase our default RPC timeout for TSAN.
      api_client_parameters.rpc_timeout = std::chrono::seconds(60);
      api_client_parameters.receipt_timeout = std::chrono::seconds(90);
    } else {
      api_client_parameters.rpc_timeout = std::chrono::seconds(5);
      api_client_parameters.receipt_timeout = std::chrono::seconds(30);
    }
    api_client = std::make_unique<APIClient>(
        api_client_parameters, api_client_event_loop,
        fmt::format("ws://127.0.0.1:{}", deployment->peers[0].api_websocket_port));

    // Wait until the node is ready according to the API.
    RunUntil([&] { return EXPECT(api_client->BlockingRunRequest<APIIsReadyRPCHandler>({})); });

    // Then wait until the transactions have actually started, as evidenced by a test account native
    // balance dropping due to the use of gas. We only do this the first time as that is when the
    // harness is created (and re-used).
    static bool has_waited_for_transactions = false;
    if (!has_waited_for_transactions) {
      has_waited_for_transactions = true;

      // Run an eth_getBalance on the first test user.
      Address test_user = test_user_set[0].address;
      BlockLabel block_label = BlockLabel::LatestBlockLabel();
      uint256 first_balance =
          EXPECT(api_client->BlockingRunRequest<APIGetBalanceRPCHandler>({test_user, block_label}));

      // Then wait until that changes, indicating that the test transactions are being sent.
      RunUntil([&] {
        uint256 second_balance = EXPECT(
            api_client->BlockingRunRequest<APIGetBalanceRPCHandler>({test_user, block_label}));
        return second_balance != first_balance;
      });
    }
  }

  Contract& GetTestTokenContract() {
    static Contract kTestTokenContract = ContractLoader::LoadContract("TestToken");
    return kTestTokenContract;
  }

  template <typename HandlerType>
  auto RunRPC(typename HandlerType::Request request) {
    return api_client->BlockingRunRequest<HandlerType>(request);
  }

  template <typename HandlerType>
  auto RunRPCChecked(typename HandlerType::Request request) {
    auto result = api_client->BlockingRunRequest<HandlerType>(request);
    if (!result.is_ok()) {
      spdlog::critical("RPC failed: {}", result.error());
      RELEASE_ASSERT(result.is_ok());
    }
    return *result;
  }

  TransactionOwned CreateTransferTransaction() {
    // Create a transaction to transfer from the validator address to a random user. We use the
    // validator address as it does not itself frequently send transactions so we are not competing
    // for the account nonce.
    Address target = test_user_set.GetRandomTestUser().address;
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 0;
    transaction.from = deployment->test_user_set[0].address;
    transaction.to = ERC20TransactionGenerator::kTestTokenContractAddress;
    transaction.execution_gas_limit = 500000;
    GetTestTokenContract().EncodeFunctionCall(transaction.data, "transfer", target, Somi(1000));
    return transaction;
  }

  TransactionOwned CreateGetBalanceTransaction(const Address& account) {
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 0;
    transaction.from = test_user_set.GetRandomTestUser().address;
    transaction.to = ERC20TransactionGenerator::kTestTokenContractAddress;
    transaction.execution_gas_limit = 500000;
    GetTestTokenContract().EncodeFunctionCall(transaction.data, "balanceOf", account);
    return transaction;
  }

  TransactionOwned CreateGetDecimalsTransaction() {
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = 0;
    transaction.from = test_user_set.GetRandomTestUser().address;
    transaction.to = ERC20TransactionGenerator::kTestTokenContractAddress;
    transaction.execution_gas_limit = 500000;
    GetTestTokenContract().EncodeFunctionCall(transaction.data, "decimals");
    return transaction;
  }

  uint256 GetERC20BalanceStorageSlotKey(const Address& address) {
    // The OpenZeppelin ERC-20 stores the balances in the first mapping index.
    std::size_t mapping_index = 0;

    // The solidity key is the 20 byte address and then the mapping index.
    std::array<std::uint8_t, 64> hashed_payload = {};
    hashed_payload[63] = mapping_index;
    static_assert(sizeof(address) == 20);
    memcpy(&hashed_payload[12], address.data(), sizeof(address));

    // Then return the SHA3 hash of this payload, same as solidity.
    return Uint256FromHash(Keccak256::HashData(hashed_payload));
  }

  LedgerBlockNumber GetLatestBlockNumber() {
    return EXPECT(RunRPC<APIBlockNumberRPCHandler>({})).value;
  }

  LedgerBlockNumber GetLastNonEmptyBlockBefore(LedgerBlockNumber block_number) {
    // Work backwards until we find a non-empty block.
    while (block_number > 0) {
      auto block = RunRPCChecked<APIGetBlockByNumberRPCHandler>(
          {BlockLabel::BlockNumberLabel(block_number), false});
      RELEASE_ASSERT(block);
      RELEASE_ASSERT(block->transactions);
      if (std::get<std::vector<Hash>>(block->transactions->value).size() > 0) {
        // This block is non-empty.
        return block_number;
      }
      block_number--;
    }

    // Could not find a non-empty block.
    RELEASE_ASSERT(false);
    return 0;
  }

  void RunUntil(FunctionView<bool()> callback) {
    auto start_time = RealClock::now();
    while (RealClock::now() - start_time < std::chrono::seconds(10)) {
      if (callback()) {
        return;
      } else {
        api_client_event_loop.BlockingRunEventForTime(std::chrono::milliseconds(100));
      }
    }

    // The condition was never true and we timed out. This will print a stack trace when this
    // happens.
    RELEASE_ASSERT(false);
  }
};

TEST_F(ApiIntegrationTest, NetVersion) {
  // Request the network ID.
  auto network_id = RunRPCChecked<APINetVersionRPCHandler>({});

  // Expect this to match the parameters.
  ASSERT_EQ(network_id.value, chain_parameters->protocol_parameters.network_id);
}

TEST_F(ApiIntegrationTest, ChainId) {
  // Request the chain ID.
  auto chain_id = RunRPCChecked<APIChainIdRPCHandler>({});

  // Expect this to match the parameters.
  ASSERT_EQ(chain_id.value, chain_parameters->protocol_parameters.chain_id);
}

TEST_F(ApiIntegrationTest, Syncing) {
  // Request if we are syncing.
  auto syncing = RunRPCChecked<APISyncingRPCHandler>({});

  // This should be false as the node is already ready.
  ASSERT_FALSE(syncing);
}

TEST_F(ApiIntegrationTest, NetListening) {
  // Request if we are net listening.
  auto listening = RunRPCChecked<APINetListeningRPCHandler>({});

  // We always return true.
  ASSERT_TRUE(listening);
}

TEST_F(ApiIntegrationTest, ClientVersion) {
  // Request the client version.
  auto version = RunRPCChecked<APIClientVersionRPCHandler>({});

  // This should match the current build.
  ASSERT_EQ(version, kBuildVersion);
}

TEST_F(ApiIntegrationTest, Sha3) {
  std::vector<std::uint8_t> payload = StringViewToVector("test");

  // Request a hash of this payload.
  auto hash = RunRPCChecked<APISha3RPCHandler>({json::HexEncodedBytes::FromSpan(payload)});

  // This should match the Keccak256 hash of the data.
  ASSERT_EQ(hash, Keccak256::HashData(payload));
}

TEST_F(ApiIntegrationTest, GetAccounts) {
  // Request the accounts.
  auto accounts = RunRPCChecked<APIGetAccountsRPCHandler>({});

  // This should be empty.
  ASSERT_EQ(accounts.size(), 0);
}

TEST_F(ApiIntegrationTest, EthCallOnLatestState) {
  // Create a test transaction to read some balance.
  Address user = test_user_set[0].address;
  TransactionOwned transaction = CreateGetBalanceTransaction(user);

  // Run an eth_call on the latest state and no overrides.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabelOrHash block_label = EXPECT(BlockLabelOrHash::FromString("latest"));
  APIEthStateOverrideSet override_set;

  uint256 first_balance;
  {
    auto result = RunRPCChecked<APISimulateTransactionRPCHandler>(
        {eth_transaction, block_label, override_set});

    // This should have succeeded and the result should be a solidity  encoded balance that is
    // greater than zero.
    ASSERT_TRUE(SolidityABIDecoding::DecodeValue(result.data, first_balance));
    ASSERT_GT(first_balance, 0);
  }

  // Then expect us to be able to load a different balance at a future time.
  RunUntil([&] -> bool {
    auto result = RunRPCChecked<APISimulateTransactionRPCHandler>(
        {eth_transaction, block_label, override_set});

    // This should have succeeded and the result should be a solidity encoded balance that is
    // greater than zero.
    uint256 second_balance;
    RELEASE_ASSERT(SolidityABIDecoding::DecodeValue(result.data, second_balance));
    RELEASE_ASSERT(second_balance > 0);

    if (second_balance != first_balance) {
      // The balance has changed. The test passed.
      spdlog::info("Balance has changed: {} to {}", first_balance, second_balance);
      return true;
    } else {
      // Wait for the balance to change.
      return false;
    }
  });
}

TEST_F(ApiIntegrationTest, EthCallOnHistoricalState) {
  // Create a lambda to get the balance of a test user given a block label.
  auto get_balance = [&](BlockLabel block_label) {
    // Create the transaction.
    Address user = test_user_set[0].address;
    TransactionOwned transaction = CreateGetBalanceTransaction(user);

    // Run an eth_call with no overrides.
    APIEthTransactionRequest eth_transaction =
        APIEthTransactionRequest::OwnedFromTransactionView(transaction);
    BlockLabelOrHash block_label_or_hash;
    block_label_or_hash.block_label = block_label;
    APIEthStateOverrideSet override_set;
    auto result = RunRPCChecked<APISimulateTransactionRPCHandler>(
        {eth_transaction, block_label_or_hash, override_set});

    // And parse the solidity output.
    uint256 balance;
    RELEASE_ASSERT(SolidityABIDecoding::DecodeValue(result.data, balance));
    return balance;
  };

  // Get the latest block number to test the historical state on.
  LedgerBlockNumber test_block_number = GetLatestBlockNumber();

  // Run the request on this block number.
  uint256 first_historical_balance = get_balance(BlockLabel::BlockNumberLabel(test_block_number));

  // Then run the request on latest until it changes.
  RunUntil([&] { return get_balance(BlockLabel::LatestBlockLabel()) != first_historical_balance; });

  // Then run the same historical request again, expecting the balance to be the same.
  uint256 second_historical_balance = get_balance(BlockLabel::BlockNumberLabel(test_block_number));
  ASSERT_EQ(first_historical_balance, second_historical_balance);
}

TEST_F(ApiIntegrationTest, EthCallCodeOverrides) {
  // Create a transaction to get the test contract decimals (which is not stored in storage so works
  // for this code override test).
  TransactionOwned transaction = CreateGetDecimalsTransaction();

  // Change the target contract to a random address which does not exist.
  transaction.to = RandomAddress();

  // Create the eth_call eth transaction and block label.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabelOrHash block_label = EXPECT(BlockLabelOrHash::FromString("latest"));

  // Run an eth_call with no overrides.
  {
    APIEthStateOverrideSet override_set;
    auto result = RunRPCChecked<APISimulateTransactionRPCHandler>(
        {eth_transaction, block_label, override_set});

    // This should result in no return data as the non-existent target is considered a new EOA.
    ASSERT_EQ(result.data.size(), 0);
  }

  // Run an eth_call with a code override set to the same code as the test contract.
  {
    APIEthStateOverrideSet override_set;
    override_set[transaction.to].code =
        json::HexEncodedBytes::FromSpan(GetTestTokenContract().GetRuntimeCode());
    auto result = RunRPCChecked<APISimulateTransactionRPCHandler>(
        {eth_transaction, block_label, override_set});

    // This should now succeed with the solidity encoded decimals.
    uint256 decimals;
    ASSERT_TRUE(SolidityABIDecoding::DecodeValue(result.data, decimals));
    ASSERT_EQ(decimals, 18);
  }
}

TEST_F(ApiIntegrationTest, EstimateGas) {
  // Create a test transaction to read some balance.
  Address user = test_user_set[0].address;
  TransactionOwned transaction = CreateGetBalanceTransaction(user);

  // Run an eth_estimateGas on the latest state and no overrides.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabel block_label = BlockLabel::LatestBlockLabel();
  APIEthStateOverrideSet override_set;
  std::uint64_t gas_estimate =
      RunRPCChecked<APIEstimateGasRPCHandler>({eth_transaction, block_label, override_set});

  // This must be greater than the base fee of the transaction.
  ASSERT_GT(
      gas_estimate,
      transaction.GetBaseExecutionGasFee(
          *chain_parameters, chain_parameters->protocol_parameters.GetLatestVersionedParameters()));

  // But under the test transactions gas limit.
  ASSERT_LT(gas_estimate, transaction.execution_gas_limit);
}

TEST_F(ApiIntegrationTest, CreateAccessList) {
  // Create a test transaction to read some balance.
  Address user = test_user_set[0].address;
  TransactionOwned transaction = CreateGetBalanceTransaction(user);

  // Run an eth_createAccessList on the latest state and no overrides.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabel block_label = BlockLabel::LatestBlockLabel();
  auto [access_list, gas_estimate] =
      RunRPCChecked<APICreateAccessListRPCHandler>({eth_transaction, block_label});

  // This must be greater than the base fee of the transaction.
  ASSERT_GT(
      gas_estimate.value,
      transaction.GetBaseExecutionGasFee(
          *chain_parameters, chain_parameters->protocol_parameters.GetLatestVersionedParameters()));

  // But under the test transactions gas limit.
  ASSERT_LT(gas_estimate.value, transaction.execution_gas_limit);
}

TEST_F(ApiIntegrationTest, SendRawTransaction) {
  // Create a test transaction to send some balance.
  TransactionOwned transaction = CreateTransferTransaction();

  // Fill in the current nonce of the sender.
  transaction.nonce = RunRPCChecked<APITransactionCountRPCHandler>(
      {transaction.from, BlockLabel::LatestBlockLabel()});

  // Encode and sign this transaction.
  std::vector<std::uint8_t> encoded_transaction;
  TransactionBundleEncoder::EncodeAndSignSingleTransaction(
      *chain_parameters, transaction,
      full_user_set[transaction.from].private_keys->GetECDSAPrivateKey(), encoded_transaction);

  // Submit this via `eth_sendRawTransaction`.
  Hash transaction_hash = RunRPCChecked<APISubmitEthereumTransactionRPCHandler>(
      {json::HexEncodedBytes::FromSpan(encoded_transaction)});

  // Then wait until the transaction is retrievable.
  RunUntil([&] {
    return RunRPCChecked<APIGetTransactionByHashRPCHandler>({transaction_hash}).has_value();
  });

  // Then load the transaction receipt.
  auto receipt = RunRPCChecked<APIGetTransactionReceiptRPCHandler>({transaction_hash});

  // This must exist.
  ASSERT_TRUE(receipt);

  // And the information must match.
  ASSERT_EQ(receipt->transactionHash, transaction_hash);
  ASSERT_EQ(receipt->from, transaction.from);
  ASSERT_TRUE(receipt->to);
  ASSERT_EQ(*receipt->to, transaction.to);
  ASSERT_EQ(receipt->status.value, 1);
  ASSERT_EQ(receipt->logs.size(), 1);
}

TEST_F(ApiIntegrationTest, RetrieveTransaction) {
  // Create a test transaction to send some balance.
  TransactionOwned transaction = CreateTransferTransaction();

  // Submit this transaction, which includes fetching the receipt via eth_getTransactionReceipt.
  APIEthTransactionReceipt original_transaction_receipt =
      EXPECT(api_client->BlockingSendTransaction(
          *chain_parameters, full_user_set[transaction.from].private_keys->GetECDSAPrivateKey(),
          transaction));

  // Then try and lookup this transaction via eth_getTransactionByHash.
  APIEthTransaction expected_transaction;
  {
    auto eth_transaction = RunRPCChecked<APIGetTransactionByHashRPCHandler>(
        {original_transaction_receipt.transactionHash});
    ASSERT_TRUE(eth_transaction);
    ASSERT_EQ(eth_transaction->blockHash, original_transaction_receipt.blockHash);
    ASSERT_EQ(eth_transaction->blockNumber, original_transaction_receipt.blockNumber);
    ASSERT_EQ(eth_transaction->from, transaction.from);
    ASSERT_TRUE(eth_transaction->to);
    ASSERT_EQ(*eth_transaction->to, transaction.to);
    ASSERT_EQ(eth_transaction->gas, transaction.execution_gas_limit);
    ASSERT_EQ(eth_transaction->gasPrice, original_transaction_receipt.effectiveGasPrice);
    ASSERT_EQ(eth_transaction->hash, original_transaction_receipt.transactionHash);
    ASSERT_EQ(eth_transaction->input.data, transaction.data);
    ASSERT_EQ(eth_transaction->transactionIndex, original_transaction_receipt.transactionIndex);
    ASSERT_EQ(eth_transaction->value, transaction.value);
    ASSERT_EQ(eth_transaction->type,
              static_cast<std::uint64_t>(EthereumTransactionBundleType::LEGACY));
    ASSERT_EQ(eth_transaction->chainId, chain_parameters->protocol_parameters.chain_id);
    expected_transaction = *eth_transaction;
  }

  // Then lookup this transaction via eth_getTransactionByBlockHashAndIndex.
  {
    auto eth_transaction = RunRPCChecked<APIGetTransactionByBlockHashAndIndexRPCHandler>(
        {original_transaction_receipt.blockHash, original_transaction_receipt.transactionIndex});
    ASSERT_TRUE(eth_transaction);
    ASSERT_EQ(*eth_transaction, expected_transaction);
  }

  // Then lookup this transaction via eth_getTransactionByBlockNumberAndIndex.
  {
    auto eth_transaction = RunRPCChecked<APIGetTransactionByBlockNumberAndIndexRPCHandler>(
        {BlockLabel::BlockNumberLabel(original_transaction_receipt.blockNumber),
         original_transaction_receipt.transactionIndex});
    ASSERT_TRUE(eth_transaction);
    ASSERT_EQ(*eth_transaction, expected_transaction);
  }
}

TEST_F(ApiIntegrationTest, BlockReceipts) {
  // Get the latest non-empty block number.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Load this block.
  auto block = RunRPCChecked<APIGetBlockByNumberRPCHandler>(
                   {BlockLabel::BlockNumberLabel(block_number), false})
                   .value();
  std::vector<Hash> transactions = std::get<std::vector<Hash>>(block.transactions->value);

  // Then load the block receipts for this block.
  auto block_receipts = RunRPCChecked<APIGetBlockReceiptsRPCHandler>(
      {BlockLabelOrHash{BlockLabel::BlockNumberLabel(block_number)}});
  ASSERT_EQ(block_receipts.size(), transactions.size());

  // And expect this to match each receipt loaded separately.
  for (std::size_t transaction_index = 0; transaction_index < transactions.size();
       transaction_index++) {
    auto receipt =
        RunRPCChecked<APIGetTransactionReceiptRPCHandler>({transactions[transaction_index]});
    ASSERT_TRUE(receipt);
    ASSERT_EQ(*receipt, block_receipts[transaction_index]);
  }
}

TEST_F(ApiIntegrationTest, GetBalanceOnLatestState) {
  // Run an eth_getBalance on the first test user.
  Address test_user = test_user_set[0].address;
  BlockLabel block_label = BlockLabel::LatestBlockLabel();
  uint256 first_balance = RunRPCChecked<APIGetBalanceRPCHandler>({test_user, block_label});

  // Then wait until that changes, indicating that we are reading live state.
  RunUntil([&] {
    uint256 second_balance = RunRPCChecked<APIGetBalanceRPCHandler>({test_user, block_label});
    return second_balance != first_balance;
  });
}

TEST_F(ApiIntegrationTest, GetBalanceOnHistoricalState) {
  // Run the balance requests on the first test user.
  Address test_user = test_user_set[0].address;

  // Get the latest block number to test the historical state on.
  LedgerBlockNumber test_block_number = GetLatestBlockNumber();

  // Run a balance read on this block number.
  uint256 first_historical_balance = RunRPCChecked<APIGetBalanceRPCHandler>(
      {test_user, BlockLabel::BlockNumberLabel(test_block_number)});

  // Then run the balance request on latest until it changes.
  RunUntil([&] {
    return RunRPCChecked<APIGetBalanceRPCHandler>({test_user, BlockLabel::LatestBlockLabel()}) !=
        first_historical_balance;
  });

  // Then run the same historical request again, expecting the balance to be the same.
  uint256 second_historical_balance = RunRPCChecked<APIGetBalanceRPCHandler>(
      {test_user, BlockLabel::BlockNumberLabel(test_block_number)});
  ASSERT_EQ(first_historical_balance, second_historical_balance);
}

TEST_F(ApiIntegrationTest, GetLogs) {
  // Get the latest block number.
  LedgerBlockNumber from_block_number = GetLatestBlockNumber();

  // Then wait until we have executed 20 blocks in the future.
  LedgerBlockNumber to_block_number = from_block_number + 20;
  RunUntil([&] {
    return RunRPCChecked<APIGetBlockByNumberRPCHandler>(
               {BlockLabel::BlockNumberLabel(to_block_number), false})
        .has_value();
  });

  // Then run an eth_getLogs request for this block range.
  std::vector<APIEthTransactionReceiptLog> all_logs;
  {
    APIGetLogsRPCHandler::Options options;
    options.fromBlock = BlockLabel::BlockNumberLabel(from_block_number);
    options.toBlock = BlockLabel::BlockNumberLabel(to_block_number);
    all_logs = RunRPCChecked<APIGetLogsRPCHandler>({options});
  }

  // Then manually collect the expected logs using eth_blockReceipts.
  std::vector<APIEthTransactionReceiptLog> expected_logs;
  for (LedgerBlockNumber block_number = from_block_number; block_number <= to_block_number;
       block_number++) {
    auto block_receipts = RunRPCChecked<APIGetBlockReceiptsRPCHandler>(
        {BlockLabelOrHash{BlockLabel::BlockNumberLabel(block_number)}});
    for (const auto& receipt : block_receipts) {
      expected_logs.insert(expected_logs.end(), receipt.logs.begin(), receipt.logs.end());
    }
  }

  // Make sure these are identical.
  ASSERT_EQ(all_logs, expected_logs);

  // Then run an eth_getLogs with a filter for only the sender of the first ERC-20 transfer.
  std::vector<APIEthTransactionReceiptLog> filtered_logs;
  ASSERT_GT(all_logs.size(), 0);
  Hash filtered_sender_topic = all_logs[0].topics[1];
  {
    APIGetLogsRPCHandler::Options options;
    options.fromBlock = BlockLabel::BlockNumberLabel(from_block_number);
    options.toBlock = BlockLabel::BlockNumberLabel(to_block_number);
    options.topics.emplace();
    options.topics->resize(2);
    // Use the first sender as the sender topic filter.
    options.topics->at(1).emplace();
    options.topics->at(1)->list.emplace_back(filtered_sender_topic);
    filtered_logs = RunRPCChecked<APIGetLogsRPCHandler>({options});
  }

  // This should match what we expect.
  std::vector<APIEthTransactionReceiptLog> expected_filtered_logs;
  for (const auto& log : expected_logs) {
    if (log.topics[1] == filtered_sender_topic) {
      expected_filtered_logs.emplace_back(log);
    }
  }
  ASSERT_EQ(filtered_logs, expected_filtered_logs);
}

TEST_F(ApiIntegrationTest, GetCode) {
  // Run an eth_getCode on the test contract address.
  BlockLabel block_label = BlockLabel::LatestBlockLabel();
  auto code = RunRPCChecked<APIGetCodeRPCHandler>(
      {ERC20TransactionGenerator::kTestTokenContractAddress, block_label});

  // And expect this to match the runtime code.
  ASSERT_EQ(code.data, GetTestTokenContract().GetRuntimeCode());
}

TEST_F(ApiIntegrationTest, GetStorageOnLatestState) {
  // Run an eth_getStorageAt on the balance of the first test user.
  Address test_user = test_user_set[0].address;
  uint256 storage_key = GetERC20BalanceStorageSlotKey(test_user);
  BlockLabel block_label = BlockLabel::LatestBlockLabel();
  auto first_balance = RunRPCChecked<APIGetStorageRPCHandler>(
      {ERC20TransactionGenerator::kTestTokenContractAddress, storage_key, block_label});

  // This must be a uint256 that is greater than zero.
  ASSERT_EQ(first_balance.data.size(), 32);
  uint256 first_balance_integer;
  memcpy(&first_balance_integer, first_balance.data.data(), 32);
  ASSERT_GT(first_balance_integer, 0);

  // Then run the request again until the balance has changed, indicating we are on the latest
  // state.
  RunUntil([&] {
    auto second_balance = RunRPCChecked<APIGetStorageRPCHandler>(
        {ERC20TransactionGenerator::kTestTokenContractAddress, storage_key, block_label});
    return first_balance.data != second_balance.data;
  });
}

TEST_F(ApiIntegrationTest, GetStorageOnHistoricalState) {
  // Get the latest block number to test the historical state on.
  LedgerBlockNumber test_block_number = GetLatestBlockNumber();

  // Run an eth_getStorageAt on the balance of the first test user.
  Address test_user = test_user_set[0].address;
  uint256 storage_key = GetERC20BalanceStorageSlotKey(test_user);
  BlockLabel block_label = BlockLabel::BlockNumberLabel(test_block_number);
  auto first_balance = RunRPCChecked<APIGetStorageRPCHandler>(
      {ERC20TransactionGenerator::kTestTokenContractAddress, storage_key, block_label});

  // This must be a uint256 that is greater than zero.
  ASSERT_EQ(first_balance.data.size(), 32);
  uint256 first_balance_integer;
  memcpy(&first_balance_integer, first_balance.data.data(), 32);
  ASSERT_GT(first_balance_integer, 0);

  // Then run the request again on the latest state until the balance has changed.
  RunUntil([&] {
    auto second_balance = RunRPCChecked<APIGetStorageRPCHandler>(
        {ERC20TransactionGenerator::kTestTokenContractAddress, storage_key,
         BlockLabel::LatestBlockLabel()});
    return first_balance.data != second_balance.data;
  });

  // Then run the same historical request again, expecting it to be identical.
  auto second_balance = RunRPCChecked<APIGetStorageRPCHandler>(
      {ERC20TransactionGenerator::kTestTokenContractAddress, storage_key, block_label});
  ASSERT_EQ(first_balance.data, second_balance.data);
}

TEST_F(ApiIntegrationTest, FeeHistory) {
  // Wait until we have at least 20 blocks total.
  RunUntil([&] { return GetLatestBlockNumber() > 20; });

  // Get the latest block number.
  LedgerBlockNumber latest_block_number = GetLatestBlockNumber();
  ASSERT_GT(latest_block_number, 20);

  // Request the fee history for 10 blocks from this block for two percentiles.
  auto fee_history = RunRPCChecked<APIFeeHistoryRPCHandler>(
      {10, BlockLabel::BlockNumberLabel(latest_block_number), {0.1, 0.2}});

  // Verify the result.
  ASSERT_EQ(fee_history.oldestBlock, latest_block_number - 10 + 1);
  ASSERT_EQ(fee_history.baseFeePerGas.size(), 10);
  for (auto fee : fee_history.baseFeePerGas) {
    ASSERT_EQ(fee,
              chain_parameters->protocol_parameters.GetLatestVersionedParameters()
                  .base_execution_gas_price);
  }
  ASSERT_EQ(fee_history.baseFeePerBlobGas.size(), 10);
  for (auto fee : fee_history.baseFeePerBlobGas) {
    ASSERT_EQ(fee.value, 0);
  }
  ASSERT_EQ(fee_history.gasUsedRatio.size(), 10);
  ASSERT_EQ(fee_history.blobGasUsedRatio.size(), 10);
  ASSERT_EQ(fee_history.reward.size(), 10);
}

TEST_F(ApiIntegrationTest, GasPrice) {
  // Get the current gas price.
  uint256 gas_price = RunRPCChecked<APIGasPriceRPCHandler>({});

  // Expect this to match the chain parameters.
  ASSERT_EQ(gas_price,
            chain_parameters->protocol_parameters.GetLatestVersionedParameters()
                .base_execution_gas_price);
}

TEST_F(ApiIntegrationTest, MaxPriorityFeePerGas) {
  // Get the max priority fee per gas.
  uint256 max_priority_fee_per_gas = RunRPCChecked<APIMaxPriorityFeePerGasRPCHandler>({});

  // Somnia always has this set to zero.
  ASSERT_EQ(max_priority_fee_per_gas, 0);
}

TEST_F(ApiIntegrationTest, BlockLookup) {
  // Get the latest non-empty block.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Lookup the block by its number.
  auto expected_block = RunRPCChecked<APIGetBlockByNumberRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), false});
  ASSERT_TRUE(expected_block);
  ASSERT_TRUE(expected_block->transactions);
  std::vector<Hash> transactions = std::get<std::vector<Hash>>(expected_block->transactions->value);

  // Then lookup the block by its hash, expecting it to match.
  {
    auto block = RunRPCChecked<APIGetBlockByHashRPCHandler>({expected_block->hash, false});
    ASSERT_EQ(block, expected_block);
  }

  // Then lookup the block transaction count by the block number.
  {
    std::uint64_t num_transactions = RunRPCChecked<APIGetBlockTransactionCountByNumberRPCHandler>(
        {BlockLabel::BlockNumberLabel(block_number)});
    ASSERT_EQ(num_transactions, transactions.size());
  }

  // Then lookup the block transaction count by the block hash.
  {
    std::uint64_t num_transactions =
        RunRPCChecked<APIGetBlockTransactionCountByHashRPCHandler>({expected_block->hash});
    ASSERT_EQ(num_transactions, transactions.size());
  }

  // Then lookup the block header by the block hash. The header is the block without the
  // transactions.
  auto expected_block_header = expected_block;
  expected_block_header->transactions.reset();
  {
    auto block = RunRPCChecked<APIGetHeaderByHashRPCHandler>({expected_block->hash});
    ASSERT_EQ(block, expected_block_header);
  }

  // Then lookup the block header by the block number.
  {
    auto block =
        RunRPCChecked<APIGetHeaderByNumberRPCHandler>({BlockLabel::BlockNumberLabel(block_number)});
    ASSERT_EQ(block, expected_block_header);
  }
}

TEST_F(ApiIntegrationTest, GetTransactionCountOnLatestState) {
  // Run an eth_getTransactionCount on the first test user.
  Address test_user = test_user_set[0].address;
  BlockLabel block_label = BlockLabel::LatestBlockLabel();
  std::uint64_t first_count =
      RunRPCChecked<APITransactionCountRPCHandler>({test_user, block_label});

  // Then run the request again until the nonce has changed, indicating we are on the latest
  // state.
  RunUntil([&] {
    std::uint64_t second_count =
        RunRPCChecked<APITransactionCountRPCHandler>({test_user, block_label});
    return first_count != second_count;
  });
}

TEST_F(ApiIntegrationTest, GetTransactionCountOnHistoricalState) {
  // Get the latest block number to test the historical state on.
  LedgerBlockNumber test_block_number = GetLatestBlockNumber();

  // Run an eth_getTransactionCount on the first test user.
  Address test_user = test_user_set[0].address;
  BlockLabel block_label = BlockLabel::BlockNumberLabel(test_block_number);
  std::uint64_t first_count =
      RunRPCChecked<APITransactionCountRPCHandler>({test_user, block_label});

  // Then run the request again on the latest state until the nonce has changed.
  RunUntil([&] {
    std::uint64_t second_count =
        RunRPCChecked<APITransactionCountRPCHandler>({test_user, BlockLabel::LatestBlockLabel()});
    return first_count != second_count;
  });

  // Then run the same historical request again, expecting it to be identical.
  std::uint64_t second_count =
      RunRPCChecked<APITransactionCountRPCHandler>({test_user, block_label});
  ASSERT_EQ(first_count, second_count);
}

TEST_F(ApiIntegrationTest, BlockFilter) {
  // Create a filter for new blocks.
  auto filter_id = RunRPCChecked<APINewBlockFilterRPCHandler>({});

  // Wait until we have at least ten blocks.
  std::vector<Hash> received_blocks;
  RunUntil([&] {
    // Request the serialised block hashes.
    auto json_block_hashes = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});

    // Parse them.
    std::vector<Hash> block_hashes;
    json::DeserialiseJSONChecked(json_block_hashes.string, block_hashes);

    // And add them to our received list.
    received_blocks.insert(received_blocks.end(), block_hashes.begin(), block_hashes.end());
    return received_blocks.size() >= 10;
  });

  // Find the first block number.
  LedgerBlockNumber first_block_number =
      RunRPCChecked<APIGetBlockByHashRPCHandler>({received_blocks.front(), false}).value().number;

  // These must be the correct consecutive blocks.
  for (std::size_t i = 0; i < received_blocks.size(); i++) {
    auto block = RunRPCChecked<APIGetBlockByHashRPCHandler>({received_blocks[i], false});
    ASSERT_TRUE(block);
    ASSERT_EQ(block->number, first_block_number + i);
  }

  // Then uninstall the filter.
  ASSERT_TRUE(RunRPCChecked<APIUninstallFilterRPCHandler>({filter_id}));

  // And expect further requests for changes to be an empty list.
  auto json_changes = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});
  ASSERT_EQ(json_changes.string, "[]");
}

TEST_F(ApiIntegrationTest, TransactionFilter) {
  // Create a filter for new transactions.
  auto filter_id = RunRPCChecked<APINewPendingTransactionRPCHandler>({});

  // Wait until we have at least ten transactions.
  std::vector<Hash> received_transactions;
  RunUntil([&] {
    // Request the serialised transaction hashes.
    auto json_transaction_hashes = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});

    // Parse them.
    std::vector<Hash> transaction_hashes;
    json::DeserialiseJSONChecked(json_transaction_hashes.string, transaction_hashes);

    // And add them to our received list.
    received_transactions.insert(received_transactions.end(), transaction_hashes.begin(),
                                 transaction_hashes.end());
    return received_transactions.size() >= 10;
  });

  // Ensure all transactions are retrievable.
  for (const Hash& transaction_hash : received_transactions) {
    auto receipt = RunRPCChecked<APIGetTransactionReceiptRPCHandler>({transaction_hash});
    ASSERT_TRUE(receipt);
  }

  // Then uninstall the filter.
  ASSERT_TRUE(RunRPCChecked<APIUninstallFilterRPCHandler>({filter_id}));

  // And expect further requests for changes to be an empty list.
  auto json_changes = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});
  ASSERT_EQ(json_changes.string, "[]");
}

TEST_F(ApiIntegrationTest, LogFilter) {
  // Wait until we have at least 20 blocks total.
  RunUntil([&] { return GetLatestBlockNumber() > 20; });

  // Get the latest block number.
  LedgerBlockNumber latest_block_number = GetLatestBlockNumber();
  ASSERT_GT(latest_block_number, 20);

  // Create a filter for all new logs from 20 blocks ago.
  LedgerBlockNumber from_block_number = latest_block_number - 20;
  APINewFilterRPCHandler::Parameters parameters;
  parameters.fromBlock = BlockLabel::BlockNumberLabel(from_block_number);
  auto filter_id = RunRPCChecked<APINewFilterRPCHandler>(parameters);

  // Wait until we have at least ten logs.
  std::vector<APIEthTransactionReceiptLog> received_logs;
  RunUntil([&] {
    // Update the latest ledger block before we get the changes.
    latest_block_number = GetLatestBlockNumber();

    // Request the serialised logs.
    auto json_logs = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});

    // Parse them.
    std::vector<APIEthTransactionReceiptLog> logs;
    json::DeserialiseJSONChecked(json_logs.string, logs);

    // And add them to our received list.
    received_logs.insert(received_logs.end(), logs.begin(), logs.end());
    return received_logs.size() >= 10;
  });

  // Make sure we are not missing any logs.
  std::vector<APIEthTransactionReceiptLog> expected_logs;
  for (LedgerBlockNumber block_number = from_block_number; block_number <= latest_block_number;
       block_number++) {
    auto block_receipts = RunRPCChecked<APIGetBlockReceiptsRPCHandler>(
        {BlockLabelOrHash{BlockLabel::BlockNumberLabel(block_number)}});
    for (const auto& receipt : block_receipts) {
      expected_logs.insert(expected_logs.end(), receipt.logs.begin(), receipt.logs.end());
    }
  }

  // Trim the received logs to the expected logs size as we could have received more (but can't miss
  // any out).
  ASSERT_GE(received_logs.size(), expected_logs.size());
  received_logs.resize(expected_logs.size());

  // And make sure they match exactly.
  ASSERT_EQ(received_logs, expected_logs);

  // Then uninstall the filter.
  ASSERT_TRUE(RunRPCChecked<APIUninstallFilterRPCHandler>({filter_id}));

  // And expect further requests for changes to be an empty list.
  auto json_changes = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});
  ASSERT_EQ(json_changes.string, "[]");
}

TEST_F(ApiIntegrationTest, LogFilterWithTopic) {
  // Wait until we have at least 20 blocks total.
  RunUntil([&] { return GetLatestBlockNumber() > 20; });

  // Get the latest block number.
  LedgerBlockNumber latest_block_number = GetLatestBlockNumber();
  ASSERT_GT(latest_block_number, 20);

  // Create a filter for all new logs from 20 blocks ago, whose second topic matches the first test
  // user.
  LedgerBlockNumber from_block_number = latest_block_number - 20;
  APINewFilterRPCHandler::Parameters parameters;
  parameters.fromBlock = BlockLabel::BlockNumberLabel(from_block_number);
  Hash topic_selector = AddressToHash(test_user_set[0].address);
  parameters.topics.emplace();
  parameters.topics->resize(2);
  parameters.topics->at(1).emplace();
  parameters.topics->at(1)->list.emplace_back(topic_selector);
  auto filter_id = RunRPCChecked<APINewFilterRPCHandler>(parameters);

  // Wait until we have at least ten logs.
  std::vector<APIEthTransactionReceiptLog> received_logs;
  RunUntil([&] {
    // Update the latest ledger block before we get the changes.
    latest_block_number = GetLatestBlockNumber();

    // Request the serialised logs.
    auto json_logs = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});

    // Parse them.
    std::vector<APIEthTransactionReceiptLog> logs;
    json::DeserialiseJSONChecked(json_logs.string, logs);

    // And add them to our received list.
    received_logs.insert(received_logs.end(), logs.begin(), logs.end());
    return received_logs.size() >= 10;
  });

  // Make sure we are not missing any logs for this topic.
  std::vector<APIEthTransactionReceiptLog> expected_logs;
  for (LedgerBlockNumber block_number = from_block_number; block_number <= latest_block_number;
       block_number++) {
    auto block_receipts = RunRPCChecked<APIGetBlockReceiptsRPCHandler>(
        {BlockLabelOrHash{BlockLabel::BlockNumberLabel(block_number)}});
    for (const auto& receipt : block_receipts) {
      for (const auto& log : receipt.logs) {
        if (log.topics[1] == topic_selector) {
          expected_logs.emplace_back(log);
        }
      }
    }
  }

  // Trim the received logs to the expected logs size as we could have received more (but can't miss
  // any out).
  ASSERT_GE(received_logs.size(), expected_logs.size());
  received_logs.resize(expected_logs.size());

  // And make sure they match exactly.
  ASSERT_EQ(received_logs, expected_logs);

  // Then uninstall the filter.
  ASSERT_TRUE(RunRPCChecked<APIUninstallFilterRPCHandler>({filter_id}));

  // And expect further requests for changes to be an empty list.
  auto json_changes = RunRPCChecked<APIGetFilterChangesRPCHandler>({filter_id});
  ASSERT_EQ(json_changes.string, "[]");
}

TEST_F(ApiIntegrationTest, BlockSubscription) {
  // Add a subscription to new blocks.
  Optional<SubscriptionId> subscription_id;
  std::vector<APIEthNewHead> received_blocks;
  api_client->CreateNewHeadSubscription(
      [&](RPCResult<SubscriptionId> received_subscription_id) {
        RELEASE_ASSERT(received_subscription_id);
        subscription_id = *received_subscription_id;
      },
      [&](APIEthNewHead new_head) { received_blocks.emplace_back(new_head); });

  // Run until the subscription is added.
  RunUntil([&] { return subscription_id.has_value(); });

  // Wait until we have at least ten blocks.
  RunUntil([&] { return received_blocks.size() >= 10; });

  // Then unsubscribe.
  ASSERT_TRUE(RunRPCChecked<APIUnsubscribeRPCHandler>({json::Quantity{*subscription_id}}));

  // Make sure these are consecutive blocks.
  for (std::size_t i = 0; i < received_blocks.size(); i++) {
    ASSERT_EQ(received_blocks[i].number, received_blocks[0].number.value + i);
  }
}

TEST_F(ApiIntegrationTest, TransactionSubscription) {
  // Add a subscription to all new transactions.
  Optional<SubscriptionId> subscription_id;
  APIFinishedTransactionsSubscriptionHandler::Parameters parameters;
  parameters.subscribe_to_all_transactions = true;
  std::vector<APIFinishedTransactionsSubscriptionHandler::Event> received_transactions;
  api_client->CreateTransactionSubscription(
      "somnia_finishedTransactions", parameters,
      [&](RPCResult<SubscriptionId> received_subscription_id) {
        RELEASE_ASSERT(received_subscription_id);
        subscription_id = *received_subscription_id;
      },
      [&](APIFinishedTransactionsSubscriptionHandler::Event transaction_event) {
        received_transactions.emplace_back(transaction_event);
      });

  // Run until the subscription is added.
  RunUntil([&] { return subscription_id.has_value(); });

  // Wait until we have at least ten transactions.
  RunUntil([&] { return received_transactions.size() >= 10; });

  // Then unsubscribe.
  ASSERT_TRUE(RunRPCChecked<APIUnsubscribeRPCHandler>({json::Quantity{*subscription_id}}));

  // Make sure the transactions are all retrievable and the details match.
  for (const auto& event : received_transactions) {
    auto transaction = RunRPCChecked<APIGetTransactionByHashRPCHandler>({event.transaction_id});
    ASSERT_TRUE(transaction);
    ASSERT_EQ(transaction->from, event.sender_address);
    ASSERT_EQ(transaction->nonce, event.transaction_nonce);
  }
}

TEST_F(ApiIntegrationTest, DebugTraceCallCallTracer) {
  // Create a test transaction to send some balance.
  TransactionOwned transaction = CreateTransferTransaction();

  // Create the debug_traceCall parameters, on the latest state.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabel block_label = BlockLabel::LatestBlockLabel();

  // Run a call tracer.
  TracerParameters tracer_parameters;
  tracer_parameters.tracer = "callTracer";
  auto response_json =
      RunRPCChecked<APIDebugTraceCallRPCHandler>({eth_transaction, block_label, tracer_parameters});

  // And parse the output.
  CallTracerOutput root_call_frame;
  json::DeserialiseJSONChecked(response_json.string, root_call_frame);

  // This should contain no nested call frames.
  ASSERT_EQ(root_call_frame.calls.size(), 0);

  // It should contain the logs.
  ASSERT_EQ(root_call_frame.logs.size(), 1);
}

TEST_F(ApiIntegrationTest, DebugTraceCallPrestateTracer) {
  // Create a test transaction to send some balance.
  TransactionOwned transaction = CreateTransferTransaction();

  // Create the debug_traceCall parameters, on the latest state.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabel block_label = BlockLabel::LatestBlockLabel();

  {
    // Run a prestate tracer without diff mode enabled.
    TracerParameters tracer_parameters;
    tracer_parameters.tracer = "prestateTracer";
    auto response_json = RunRPCChecked<APIDebugTraceCallRPCHandler>(
        {eth_transaction, block_label, tracer_parameters});

    // And parse the output.
    PrestateTracerNonDiffOutput output;
    json::DeserialiseJSONChecked(response_json.string, output);

    // This should contain the sender account.
    ASSERT_TRUE(output.contains(transaction.from));

    // And the test contract address.
    ASSERT_TRUE(output.contains(ERC20TransactionGenerator::kTestTokenContractAddress));

    // The test contract should have had storage slots changed.
    ASSERT_GT(output.at(ERC20TransactionGenerator::kTestTokenContractAddress).storage.size(), 0);
  }

  {
    // Run a prestate tracer with diff mode enabled.
    TracerParameters tracer_parameters;
    tracer_parameters.tracer = "prestateTracer";
    PrestateTracerConfig prestate_config;
    prestate_config.diffMode = true;
    tracer_parameters.tracerConfig = json::SerialiseJSON(prestate_config);
    auto response_json = RunRPCChecked<APIDebugTraceCallRPCHandler>(
        {eth_transaction, block_label, tracer_parameters});

    // And parse the output.
    PrestateTracerDiffOutput output;
    json::DeserialiseJSONChecked(response_json.string, output);

    // This should contain the sender account.
    ASSERT_TRUE(output.pre.contains(transaction.from));
    ASSERT_TRUE(output.post.contains(transaction.from));

    // And the test contract address.
    ASSERT_TRUE(output.pre.contains(ERC20TransactionGenerator::kTestTokenContractAddress));
    ASSERT_TRUE(output.post.contains(ERC20TransactionGenerator::kTestTokenContractAddress));

    // The test contract should have had storage slots changed.
    ASSERT_GT(output.pre.at(ERC20TransactionGenerator::kTestTokenContractAddress).storage.size(),
              0);
    ASSERT_GT(output.post.at(ERC20TransactionGenerator::kTestTokenContractAddress).storage.size(),
              0);
  }
}

TEST_F(ApiIntegrationTest, DebugTraceCallOpTracer) {
  // Create a test transaction to send some balance.
  TransactionOwned transaction = CreateTransferTransaction();

  // Create the debug_traceCall parameters, on the latest state.
  APIEthTransactionRequest eth_transaction =
      APIEthTransactionRequest::OwnedFromTransactionView(transaction);
  BlockLabel block_label = BlockLabel::LatestBlockLabel();

  // Run an op tracer (which is the default tracer).
  TracerParameters tracer_parameters;
  auto response_json =
      RunRPCChecked<APIDebugTraceCallRPCHandler>({eth_transaction, block_label, tracer_parameters});

  // And parse the output.
  APIOpTracer::JSONResult output;
  json::DeserialiseJSONChecked(response_json.string, output);

  // This should contain a large number of EVM ops.
  ASSERT_GT(output.structLogs.size(), 100);

  // Each operation should have decreasing gas remaining.
  ASSERT_TRUE(std::is_sorted(output.structLogs.begin(), output.structLogs.end(),
                             [](const auto& a, const auto& b) { return a.gas >= b.gas; }));
}

TEST_F(ApiIntegrationTest, DebugTraceTransactionCallTracer) {
  // Find the highest block with at least some transaction.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Lookup the first transaction in this block.
  auto transaction = RunRPCChecked<APIGetTransactionByBlockNumberAndIndexRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), 0});
  ASSERT_TRUE(transaction);

  // Run a call tracer.
  TracerParameters tracer_parameters;
  tracer_parameters.tracer = "callTracer";
  auto response_json =
      RunRPCChecked<APIDebugTraceTransactionRPCHandler>({transaction->hash, tracer_parameters});

  // And parse the output.
  CallTracerOutput root_call_frame;
  json::DeserialiseJSONChecked(response_json.string, root_call_frame);

  // This should contain no nested call frames.
  ASSERT_EQ(root_call_frame.calls.size(), 0);

  // It should contain the logs.
  ASSERT_EQ(root_call_frame.logs.size(), 1);

  // The details should match the transaction.
  ASSERT_EQ(root_call_frame.from, transaction->from);
  ASSERT_EQ(root_call_frame.to.value(), transaction->to);
  ASSERT_EQ(root_call_frame.value, transaction->value);
  ASSERT_EQ(root_call_frame.input.data, transaction->input.data);
}

TEST_F(ApiIntegrationTest, DebugTraceTransactionPrestateTracer) {
  // Find the highest block with at least some transaction.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Lookup the first transaction in this block.
  auto transaction = RunRPCChecked<APIGetTransactionByBlockNumberAndIndexRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), 0});
  ASSERT_TRUE(transaction);

  {
    // Run a prestate tracer without diff mode enabled.
    TracerParameters tracer_parameters;
    tracer_parameters.tracer = "prestateTracer";
    auto response_json =
        RunRPCChecked<APIDebugTraceTransactionRPCHandler>({transaction->hash, tracer_parameters});

    // And parse the output.
    PrestateTracerNonDiffOutput output;
    json::DeserialiseJSONChecked(response_json.string, output);

    // This should contain the sender account.
    ASSERT_TRUE(output.contains(transaction->from));

    // And the node committee contract.
    ASSERT_TRUE(output.contains(EnshrinedContracts::kNodeCommitteeAddress));

    // And the test contract address.
    ASSERT_TRUE(output.contains(ERC20TransactionGenerator::kTestTokenContractAddress));

    // The test contract should have had storage slots changed.
    ASSERT_GT(output.at(ERC20TransactionGenerator::kTestTokenContractAddress).storage.size(), 0);
  }

  {
    // Run a prestate tracer with diff mode enabled.
    TracerParameters tracer_parameters;
    tracer_parameters.tracer = "prestateTracer";
    PrestateTracerConfig prestate_config;
    prestate_config.diffMode = true;
    tracer_parameters.tracerConfig = json::SerialiseJSON(prestate_config);
    auto response_json =
        RunRPCChecked<APIDebugTraceTransactionRPCHandler>({transaction->hash, tracer_parameters});

    // And parse the output.
    PrestateTracerDiffOutput output;
    json::DeserialiseJSONChecked(response_json.string, output);

    // This should contain the sender account.
    ASSERT_TRUE(output.pre.contains(transaction->from));
    ASSERT_TRUE(output.post.contains(transaction->from));

    // And the node committee contract.
    ASSERT_TRUE(output.pre.contains(EnshrinedContracts::kNodeCommitteeAddress));
    ASSERT_TRUE(output.post.contains(EnshrinedContracts::kNodeCommitteeAddress));

    // And the test contract address.
    ASSERT_TRUE(output.pre.contains(ERC20TransactionGenerator::kTestTokenContractAddress));
    ASSERT_TRUE(output.post.contains(ERC20TransactionGenerator::kTestTokenContractAddress));

    // The test contract should have had storage slots changed.
    ASSERT_GT(output.pre.at(ERC20TransactionGenerator::kTestTokenContractAddress).storage.size(),
              0);
    ASSERT_GT(output.post.at(ERC20TransactionGenerator::kTestTokenContractAddress).storage.size(),
              0);
  }
}

TEST_F(ApiIntegrationTest, DebugTraceTransactionOpTracer) {
  // Find the highest block with at least some transaction.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Lookup the first transaction in this block.
  auto transaction = RunRPCChecked<APIGetTransactionByBlockNumberAndIndexRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), 0});
  ASSERT_TRUE(transaction);

  // Run an op tracer (which is the default tracer).
  TracerParameters tracer_parameters;
  auto response_json =
      RunRPCChecked<APIDebugTraceTransactionRPCHandler>({transaction->hash, tracer_parameters});

  // And parse the output.
  APIOpTracer::JSONResult output;
  json::DeserialiseJSONChecked(response_json.string, output);

  // This should contain a large number of EVM ops.
  ASSERT_GT(output.structLogs.size(), 100);

  // Each operation should have decreasing gas remaining.
  ASSERT_TRUE(std::is_sorted(output.structLogs.begin(), output.structLogs.end(),
                             [](const auto& a, const auto& b) { return a.gas >= b.gas; }));
}

TEST_F(ApiIntegrationTest, DebugTraceBlock) {
  // Find the highest block with at least some transaction.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Run a call tracer over debug_traceBlockByNumber.
  TracerParameters tracer_parameters;
  tracer_parameters.tracer = "callTracer";
  auto trace_results = RunRPCChecked<APIDebugTraceBlockByNumberRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), tracer_parameters});

  // This should contain a non zero number of results.
  ASSERT_GT(trace_results.size(), 0);

  // And each tracer should have succeeded.
  std::vector<Hash> traced_transactions;
  for (const auto& result : trace_results) {
    ASSERT_TRUE(result.result);
    ASSERT_FALSE(result.error);
    traced_transactions.emplace_back(result.txHash);
  }

  // Lookup the block.
  auto block = RunRPCChecked<APIGetBlockByNumberRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), false});
  ASSERT_TRUE(block);
  ASSERT_TRUE(block->transactions);

  // The transactions should match.
  ASSERT_EQ(std::get<std::vector<Hash>>(block->transactions->value), traced_transactions);

  // Parse each tracer output to make sure they are valid.
  for (const auto& result : trace_results) {
    CallTracerOutput root_call_frame;
    json::DeserialiseJSONChecked(result.result->string, root_call_frame);

    // This should contain no nested call frames.
    ASSERT_EQ(root_call_frame.calls.size(), 0);
  }

  // Trace the block via debug_traceBlockByHash.
  auto hashed_trace_results =
      RunRPCChecked<APIDebugTraceBlockByHashRPCHandler>({block->hash, tracer_parameters});

  // We should get identical results.
  ASSERT_EQ(hashed_trace_results, trace_results);
}

TEST_F(ApiIntegrationTest, ChainStatistics) {
  // Find the highest block with at least some transaction.
  LedgerBlockNumber from_block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Then wait until we have a large enough block range containing some transactions.
  RunUntil([&] {
    return GetLatestBlockNumber() > from_block_number + 10 &&
        GetLastNonEmptyBlockBefore(GetLatestBlockNumber()) != from_block_number;
  });

  // Then find the to block number.
  LedgerBlockNumber to_block_number = GetLatestBlockNumber();

  // Then get the chain statistics from this block range.
  APISomniaChainStatistics chain_statistics =
      RunRPCChecked<APIGetStatisticsRPCHandler>({BlockLabel::BlockNumberLabel(from_block_number),
                                                 BlockLabel::BlockNumberLabel(to_block_number)});

  // Then load the blocks in this range, counting some of the expected statistics when collected
  // manually.
  APISomniaChainStatistics expected_statistics;
  for (LedgerBlockNumber block_number = from_block_number; block_number <= to_block_number;
       block_number++) {
    auto block = RunRPCChecked<APIGetBlockByNumberRPCHandler>(
        {BlockLabel::BlockNumberLabel(block_number), false});
    ASSERT_TRUE(block);
    ASSERT_TRUE(block->transactions);
    for (const Hash& transaction_hash : std::get<std::vector<Hash>>(block->transactions->value)) {
      auto receipt = RunRPCChecked<APIGetTransactionReceiptRPCHandler>({transaction_hash});
      ASSERT_TRUE(receipt);
      if (receipt->status.value == 1) {
        expected_statistics.numSuccessfulTransactions.value++;
      } else {
        expected_statistics.numRevertedTransactions.value++;
      }
      expected_statistics.numGasUnitsSpent.value += receipt->gasUsed.value;
      expected_statistics.gasFeeSpent.value +=
          receipt->effectiveGasPrice.value * receipt->gasUsed.value;
    }
  }

  // And make sure these match.
  ASSERT_EQ(chain_statistics.numSuccessfulTransactions.value,
            expected_statistics.numSuccessfulTransactions.value);
  ASSERT_EQ(chain_statistics.numRevertedTransactions.value,
            expected_statistics.numRevertedTransactions.value);
  ASSERT_EQ(chain_statistics.numGasUnitsSpent.value, expected_statistics.numGasUnitsSpent.value);
  ASSERT_EQ(chain_statistics.gasFeeSpent.value, expected_statistics.gasFeeSpent.value);
}

TEST_F(ApiIntegrationTest, Proxy) {
  // Create a new chain (using a new in process deployment) which is configured to never advance,
  // but which is set to proxy API requests to node 0 in the test harness.
  InProcessDeploymentParameters new_deployment_parameters;
  new_deployment_parameters.first_port = deployment->next_port++;
  new_deployment_parameters.num_nodes = 1;
  // This will stop the chain progressing.
  new_deployment_parameters.chain_parameters.local_parameters.pbft_local_parameters
      .target_request_batch_interval = std::chrono::hours(100);
  // This will proxy RPC requests to the first node in the test harness.
  new_deployment_parameters.chain_parameters.local_parameters.api_parameters.proxy_websocket_url =
      fmt::format("ws://127.0.0.1:{}", deployment->peers[0].api_websocket_port);
  InProcessDeployment new_deployment{new_deployment_parameters};

  // Then wait until we have enough blocks in the harness.
  RunUntil([&] { return GetLatestBlockNumber() > 20; });

  // Find the highest block with at least some transaction.
  LedgerBlockNumber block_number = GetLastNonEmptyBlockBefore(GetLatestBlockNumber());

  // Create an API client to the new deployment.
  event_loop::EventLoop event_loop{"test"};
  APIClientParameters parameters{};
  APIClient new_node_client{
      parameters, event_loop,
      fmt::format("ws://127.0.0.1:{}", new_deployment.peers[0].api_websocket_port)};

  // Wait until the new node is ready.
  RunUntil([&] {
    auto ready_result = new_node_client.BlockingRunRequest<APIIsReadyRPCHandler>({});
    RELEASE_ASSERT(ready_result);
    return *ready_result;
  });

  // Run a block request for this block from the new node, with full transactions.
  auto block_result = new_node_client.BlockingRunRequest<APIGetBlockByNumberRPCHandler>(
      {BlockLabel::BlockNumberLabel(block_number), true});

  // Expect this to succeed, meaning the API request was proxied.
  ASSERT_TRUE(block_result);
  ASSERT_TRUE(*block_result);

  // Then load the block by its hash, expecting that to match.
  auto block_result_by_hash = new_node_client.BlockingRunRequest<APIGetBlockByHashRPCHandler>(
      {block_result.value()->hash, true});
  ASSERT_EQ(block_result, block_result_by_hash);

  // This block must have transaction.
  auto transactions =
      std::get<std::vector<APIEthTransaction>>(block_result.value()->transactions->value);
  ASSERT_GT(transactions.size(), 0);

  // Lookup a transaction by its hash.
  auto transaction_result = new_node_client.BlockingRunRequest<APIGetTransactionByHashRPCHandler>(
      {transactions.front().hash});
  ASSERT_TRUE(transaction_result);
  ASSERT_TRUE(*transaction_result);
  ASSERT_EQ(**transaction_result, transactions[0]);

  // Get the historical balance for this block number.
  auto balance_result = new_node_client.BlockingRunRequest<APIGetBalanceRPCHandler>(
      {transactions.front().from, BlockLabel::BlockNumberLabel(block_number)});
  ASSERT_TRUE(balance_result);
  ASSERT_GT(balance_result->value, 0);

  // Run a logs request.
  {
    APIGetLogsRPCHandler::Options options;
    options.fromBlock = BlockLabel::BlockNumberLabel(block_number - 1);
    options.toBlock = BlockLabel::BlockNumberLabel(block_number + 1);
    auto logs_result = new_node_client.BlockingRunRequest<APIGetLogsRPCHandler>({options});
    ASSERT_TRUE(logs_result);

    // This must match hitting the harness node directly.
    auto expected_logs = RunRPCChecked<APIGetLogsRPCHandler>({options});
    ASSERT_EQ(expected_logs, *logs_result);
  }

  // And run a debug trace transaction.
  {
    TracerParameters tracer_parameters;
    tracer_parameters.tracer = "callTracer";
    auto trace_result = new_node_client.BlockingRunRequest<APIDebugTraceTransactionRPCHandler>(
        {transactions.front().hash, tracer_parameters});
    ASSERT_TRUE(trace_result);

    // And parse the output.
    CallTracerOutput root_call_frame;
    json::DeserialiseJSONChecked(trace_result->string, root_call_frame);
    ASSERT_EQ(root_call_frame.from, transactions.front().from);
    ASSERT_EQ(root_call_frame.to, transactions.front().to);
  }
}