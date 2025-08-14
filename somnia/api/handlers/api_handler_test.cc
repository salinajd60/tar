// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "prometheus/registry.h"
#include "somnia/api/api_dispatcher.h"
#include "somnia/api/api_host_interface.h"
#include "somnia/history/history_writer.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/lib/optional.h"
#include "somnia/state/transaction_batch.h"
#include "somnia/test/common.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "somnia/test/verify_metrics.h"

#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::api;

namespace somnia {
extern prometheus::Registry& GetPrometheusRegistry();
}

// The mempool requires a serialiser for MempoolMessages to be linked.
template <>
void ProtocolMessageSerialiser<mempool::MempoolMessage>::EncodeProtocolMessage(
    smash::SmashEncoder& encoder, const mempool::MempoolMessage& message) {
  encoder.Write(message);
}

namespace {
struct MockAPIHostInterface final : api::APIHostInterface {
  bool node_is_ready = true;
  std::function<void(const Address&, const std::string&, std::uint16_t, std::uint16_t)>
      connect_to_peer =
          [](const auto& address, const auto& hostname, auto protocol_port, auto data_port) {
            spdlog::info("ConnectToPeer with address {} hostname {} and ports {} and {}", address,
                         hostname, protocol_port, data_port);
          };

  virtual bool NodeIsReady() override {
    return node_is_ready;
  }

  virtual void ConnectToPeer(const Address& address, const std::string& hostname,
                             std::uint16_t protocol_port, std::uint16_t data_port) override {
    connect_to_peer(address, hostname, protocol_port, data_port);
  }
};
}  // namespace

struct APIHandlerTester {
  ChainParameters chain_parameters = []() {
    ChainParameters chain_parameters{};
    chain_parameters.protocol_parameters.bls_link_usability_delay = 0;
    chain_parameters.protocol_parameters.allow_transaction_batches = true;
    return chain_parameters;
  }();
  // Re-use the same storage database across all tests for faster tests.
  StorageDatabase& storage_database = [] -> StorageDatabase& {
    static StorageDatabase kSharedStorageDatabase{NewTestWorkDir("somnia_api_handler"), {}};
    return kSharedStorageDatabase;
  }();
  MockAPIHostInterface host_interface;
  history::HistoryStateSubscriber history_state_subscriber;
  ExecutionTaskQueue execution_task_queue{chain_parameters};
  APISubscriber subscriber{history_state_subscriber};
  APIFilterManager filter_manager{chain_parameters, subscriber};
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  TransactionExecutor transaction_executor{chain_parameters, world_state};
  MockedPeerNetworkTransport mocked_peer_network_transport;
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, 4);
  mempool::Mempool mempool{chain_parameters, test_user_set[0].address, world_state,
                           mocked_peer_network_transport};
  history::HistoryReader history_reader{chain_parameters, storage_database};
  history::HistoricalStateExecutor historical_state_executor{chain_parameters, history_reader,
                                                             storage_database, world_state};
  ERC20TransactionGenerator transaction_generator;
  APISharedResources shared_resources{chain_parameters,
                                      host_interface,
                                      history_state_subscriber,
                                      execution_task_queue,
                                      subscriber,
                                      filter_manager,
                                      mempool,
                                      history_reader,
                                      historical_state_executor,
                                      world_state};
  APIProxy proxy{chain_parameters.local_parameters.api_parameters};
  APIDispatcher api_dispatcher{chain_parameters, storage_database, shared_resources,
                               crypto::PrivateKeys::GenerateNonRandomKeys(0).GetPublicKeys(),
                               proxy};
  SingletonKey singleton_key;

  APIHandlerTester(LedgerBlockNumber block_number = 0) {
    // Create the singleton key.
    world_state_modifier.singleton_state.CreateValue(singleton_key).value();

    // And start the first epoch.
    mempool.OnEpochStarted(mempool::ProposerThread{}, EpochData{0, test_user_set.GetNodes()});

    for (std::size_t i = 0; i < test_user_set.NumUsers(); ++i) {
      TestUser& user = test_user_set[i];
      SetUserBalance(i, uint256(1) << uint256(200));
      EXPECT(world_state_modifier.LinkAccountBLSKey(
          block_number, user.address,
          bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(
              user.public_keys->GetBLSPublicKey())));
    }

    // Add some test blocks to the storage database.
    for (LedgerBlockNumber i = 0; i <= block_number + 10; i++) {
      history::HistoricalLedgerBlock ledger_block;
      ledger_block.ledger_block.consensus_block.block_number = i;
      ledger_block.ledger_block.ledger_block_hash = HashFromInt(i);
      storage_database.SetSmashData(
          StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS,
                                  ledger_block.ledger_block.ledger_block_hash),
          ledger_block);
      storage_database.SetSmashData(
          StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, i),
          ledger_block.ledger_block.ledger_block_hash);
    }
    storage_database.SetSmashData(
        StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), block_number + 10);
  }

  void SetAllUserBalance(uint256 balance) {
    for (std::size_t i = 0; i < test_user_set.NumUsers(); ++i) {
      SetUserBalance(i, balance);
    }
  }

  void SetUserBalance(std::size_t index, uint256 balance) {
    if (index >= test_user_set.NumUsers()) {
      ASSERT_FALSE("Must specify a valid user");
    }
    ExecutionAccountHandleView account =
        EXPECT(world_state_modifier.GetOrCreateAccountHandleView(test_user_set[index].address));

    TestBalanceManager::SetBalance(*account, balance);
  }

  std::string MakeTransaction(Optional<TransactionOwned> transaction = {},
                              uint256 gas_price_limit = {}) {
    if (!transaction) {
      transaction = transaction_generator.CreateRandomTransaction(test_user_set, test_user_set);
      transaction->gas_price_limit = gas_price_limit;
    }

    mempool::BatchedTransactionData submit_transaction_request;
    submit_transaction_request.transaction = *transaction;

    std::size_t index = 0;
    if (auto it =
            test_user_set.address_to_user_index.find(submit_transaction_request.transaction.from);
        it != std::end(test_user_set.address_to_user_index)) {
      index = it->second;
    }
    submit_transaction_request.non_merkle_signature =
        ecdsa::CreateSignature(TransactionBatchView::GetTransactionHashUsedForSigning(
                                   submit_transaction_request.transaction),
                               test_user_set[index].private_keys->GetECDSAPrivateKey());

    json::HexEncodedBytes serialised_request =
        json::HexEncodedBytes::FromSpan(smash::SerialiseToBuffer(submit_transaction_request));

    std::string_view hex_string = serialised_request.ToEncodedDataView();

    return fmt::format(
        "{{\"method\":\"somnia_submitBatchedTransaction\",\"id\":1, \"params\": \"{}\"}})",
        hex_string);
  }

  void RunTest(std::string_view request,
               std::function<bool(std::string_view)> response_comparator) {
    bool has_response = false;
    APIDispatcher::JSONRPCParameters rpc_parameters;
    rpc_parameters.encoded_request = request;
    rpc_parameters.request_details.protocol = RequestDetails::Protocol::HTTP;
    rpc_parameters.request_details.connection_id = 0;
    rpc_parameters.request_details.request_index = 0;
    rpc_parameters.is_authorised = true;
    rpc_parameters.on_response = [&](std::string_view response_, bool) {
      ASSERT_TRUE(response_comparator(response_)) << "Got response: " << response_;
      has_response = true;
    };
    rpc_parameters.on_subscriber_event = [&](std::string) {};
    api_dispatcher.HandleJSONRequest(std::move(rpc_parameters));

    auto start_time = MonotonicClock::now();
    while (!has_response && MonotonicClock::now() - start_time < std::chrono::seconds(5)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      execution_task_queue.ExecutionCoreDrainTaskQueue(world_state, transaction_executor);
      execution_task_queue.ApiCoreDrainResultQueue();
      mempool.TickProposerThread(mempool::ProposerThread{});
      for (std::size_t i = 0; i < chain_parameters.local_parameters.num_validation_workers; i++) {
        mempool.TickValidatorShard(mempool::ValidationThread{}, i);
      }
      mempool.TickExecutionCore(mempool::ExecutionThread{}, world_state);
    }

    ASSERT_EQ(has_response, true);
  }

  void RunTest(std::string_view request, std::string_view response) {
    RunTest(request, [&](auto response_) { return response == response_; });
  }
};

TEST(APIHandlerTest, EmptyStringRequest) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("", [](std::string_view) { return true; });
}

TEST(APIHandlerTest, GarbageRequest) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("¯\\_(ツ)_//¯", [](std::string_view) { return true; });
}

TEST(APIHandlerTest, EmptyArrayRequest) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("[]", [](std::string_view) { return true; });
}

TEST(APIHandlerTest, EmptyObjectRequest) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("{}", [](std::string_view) { return true; });
}

TEST(APIHandlerTest, EmptyArrayWithEmptyObjectRequest) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("[{}]", [](std::string_view) { return true; });
}

TEST(APIHandlerTest, eth_gasPrice) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  // 0x165a0bc00 is 6 gwei.
  tester.RunTest("{\"jsonrpc\":\"2.0\",\"method\":\"eth_gasPrice\",\"id\":1,\"params\":[]}",
                 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":\"0x165a0bc00\"}");
}

TEST(APIHandlerTest, IsReady_true) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("{\"jsonrpc\":\"2.0\",\"method\":\"somnia_isReady\",\"id\":1,\"params\":[]}",
                 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":true}");
}

TEST(APIHandlerTest, IsReady_LatencyMetric) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest("{\"jsonrpc\":\"2.0\",\"method\":\"somnia_isReady\",\"id\":1,\"params\":[]}",
                 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":true}");
  VerifyMetrics([](const auto& family) { return family.name == "api_latency"; },
                [](const auto& metric) {
                  return !metric.label.empty() && metric.label.front().value == "somnia_isReady";
                },
                [](const auto& metric) { ASSERT_TRUE(metric.histogram.sample_count > 0); });
}

TEST(APIHandlerTest, IsReady_false) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = false;
  tester.RunTest("{\"jsonrpc\":\"2.0\",\"method\":\"somnia_isReady\",\"id\":1,\"params\":[]}",
                 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":false}");
}

TEST(APIHandlerTest, IsReadyWithError_true) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = true;
  tester.RunTest(
      "{\"jsonrpc\":\"2.0\",\"method\":\"somnia_isReadyWithErrorCode\",\"id\":1,\"params\":[]}",
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":true}");
}

TEST(APIHandlerTest, IsReadyWithError_false) {
  APIHandlerTester tester;
  tester.host_interface.node_is_ready = false;
  tester.RunTest(
      "{\"jsonrpc\":\"2.0\",\"method\":\"somnia_isReadyWithErrorCode\",\"id\":1,\"params\":[]}",
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32603,\"message\":\"Is not "
      "ready\",\"data\":null}}");
}

TEST(APIHandlerTest, CreateTransactionLog) {
  APIHandlerTester tester;
  tester.RunTest(
      "{\"jsonrpc\":\"2.0\",\"method\":\"somnia_createTransactionLog\",\"id\":1,\"params\":[]}",
      [](auto response) {
        return !response.contains("error") && response.contains("/tmp/somnia");
      });
}

struct Request {
  Address address;
  std::string hostname;
  std::uint16_t protocolPort;
  std::uint16_t dataPort;
};

TEST(APIHandlerTest, ConnectToPeer) {
  APIHandlerTester tester;

  Request request{.address = {}, .hostname = "foobar", .protocolPort = 1000, .dataPort = 1001};

  std::string output;
  json::SerialiseJSON(request, output);

  tester.host_interface.connect_to_peer = [&](const auto& address, const auto& hostname,
                                              auto protocol_port, auto data_port) {
    ASSERT_EQ(address, request.address);
    ASSERT_EQ(hostname, request.hostname);
    ASSERT_EQ(protocol_port, request.protocolPort);
    ASSERT_EQ(data_port, request.dataPort);
  };

  tester.RunTest(
      fmt::format("{{\"method\":\"somnia_connectToPeer\",\"id\":1,\"params\": {}}})", output),
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":true}");
}

TEST(APIHandlerTest, SubmitBatchedTransaction_blsKeyUnlinked) {
  APIHandlerTester tester{5};
  tester.RunTest(tester.MakeTransaction(),
                 fmt::format("{{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{{\"code\":{},\"message\":"
                             "\"{}\",\"data\":null}}}}",
                             kJSONRPCInvalidInput, "account not linked"));
}

TEST(APIHandlerTest, SubmitBatchedTransaction_unknownSender) {
  APIHandlerTester tester;

  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = AddressFromInt(static_cast<std::uint64_t>(-1));
  transaction.to = AddressFromInt(static_cast<std::uint64_t>(-1));
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(750);
  transaction.nonce = 1;

  tester.RunTest(tester.MakeTransaction({transaction}),
                 fmt::format("{{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{{\"code\":{},\"message\":"
                             "\"{}\",\"data\":null}}}}",
                             kJSONRPCInvalidInput, "account not linked"));
}

TEST(APIHandlerTest, SubmitBatchedTransaction_insufficientFunds) {
  APIHandlerTester tester;
  tester.SetAllUserBalance(0);
  tester.RunTest(tester.MakeTransaction(
                     {},
                     tester.chain_parameters.protocol_parameters.GetLatestVersionedParameters()
                         .base_execution_gas_price),
                 fmt::format("{{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{{\"code\":{},\"message\":"
                             "\"{}\",\"data\":null}}}}",
                             kJSONRPCInvalidInput, "insufficient balance"));
}

TEST(APIHandlerTest, SubmitBatchedTransaction_invalidHeader) {
  APIHandlerTester tester;
  Request request{.address = {}, .hostname = "foobar", .protocolPort = 1000, .dataPort = 1001};

  std::string output;
  json::SerialiseJSON(request, output);
  std::string hex_string = somnia::BytesToHex(output);

  tester.RunTest(
      fmt::format(
          "{{\"method\":\"somnia_submitBatchedTransaction\",\"id\":1, \"params\": \"{}\"}})",
          hex_string),
      fmt::format("{{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{{\"code\":{},\"message\":"
                  "\"{}\",\"data\":null}}}}",
                  kJSONRPCInvalidInput, "invalid transaction"));
}

TEST(APIHandlerTest, SubmitBatchedTransaction_success) {
  APIHandlerTester tester;
  tester.RunTest(tester.MakeTransaction(
                     {},
                     tester.chain_parameters.protocol_parameters.GetLatestVersionedParameters()
                         .base_execution_gas_price),
                 [](auto response) { return !response.contains("error"); });
}

TEST(APIHandlerTest, SubmitMerkleBatchSignature_invalidHeader) {
  APIHandlerTester tester;
  Request request{.address = {}, .hostname = "foobar", .protocolPort = 1000, .dataPort = 1001};

  std::string output;
  json::SerialiseJSON(request, output);
  std::string hex_string = somnia::BytesToHex(output);

  tester.RunTest(
      fmt::format(
          "{{\"method\":\"somnia_submitMerkleBatchSignature\",\"id\":1, \"params\": \"{}\"}})",
          hex_string),
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"invalid serialisation\","
      "\"data\":null}}");
}

TEST(APIHandlerTest, SubmitMerkleBatchSignature_successish) {
  APIHandlerTester tester;
  mempool::SignMerkleRootResponse response;

  json::HexEncodedBytes serialised_response =
      json::HexEncodedBytes::FromSpan(smash::SerialiseToBuffer(response));

  // And convert this to the hex string, used in JSON.
  std::string_view hex_string = serialised_response.ToEncodedDataView();

  tester.RunTest(
      fmt::format(
          "{{\"method\":\"somnia_submitMerkleBatchSignature\",\"id\":1, \"params\": \"{}\"}})",
          hex_string),
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":true}");
}

TEST(APIHandlerTest, EthSendRawTransaction_nonceTooLow) {
  APIHandlerTester tester;

  // Get the first test user
  const auto& test_user = tester.test_user_set[0];

  // Set the user's nonce to something greater than 0 by creating a state with some transactions
  // We'll simulate that this user has already sent some transactions
  ExecutionAccountHandleView account =
      EXPECT(tester.world_state_modifier.GetOrCreateAccountHandleView(test_user.address));
  account->account_transaction_nonce = 5;

  // Create a transaction with nonce too low (nonce = 3, but account nonce is 5)
  TransactionOwned invalid_transaction;
  invalid_transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  invalid_transaction.from = test_user.address;
  invalid_transaction.to = tester.test_user_set[1].address;
  invalid_transaction.nonce = 3;  // Lower nonce.
  invalid_transaction.value = Somi(1);
  invalid_transaction.execution_gas_limit = 21000;
  invalid_transaction.gas_price_limit =
      tester.chain_parameters.protocol_parameters.GetLatestVersionedParameters()
          .base_execution_gas_price *
      2;

  // Encode and sign the transaction
  std::vector<std::uint8_t> encoded_transaction;
  TransactionBundleEncoder::EncodeAndSignSingleTransaction(
      tester.chain_parameters, invalid_transaction, test_user.private_keys->GetECDSAPrivateKey(),
      encoded_transaction);

  // Convert to hex string for the JSON RPC call
  std::string hex_encoded_tx = somnia::BytesToHex(encoded_transaction);

  // Submit the transaction and expect it to fail with NONCE_TOO_SMALL error
  tester.RunTest(fmt::format("{{\"jsonrpc\":\"2.0\",\"method\":\"eth_sendRawTransaction\",\"id\":1,"
                             "\"params\":[\"{}\"]}}",
                             hex_encoded_tx),
                 fmt::format("{{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{{\"code\":{},\"message\":"
                             "\"{}\",\"data\":null}}}}",
                             kJSONRPCInvalidInput, "nonce too low"));
}