#include "somnia/api/api_dispatcher.h"
#include "api_client.h"
#include "api_http_server.h"
#include "api_server.h"
#include "somnia/event_loop/event_loop.h"
#include "somnia/test/common.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "transaction_batcher_client.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <limits>

using namespace somnia;
using namespace somnia::api;

struct MockAPIHostInterface : api::APIHostInterface {
  virtual bool NodeIsReady() override {
    return true;
  }

  virtual void ConnectToPeer(const Address& address, const std::string& hostname,
                             std::uint16_t protocol_port, std::uint16_t data_port) override {
    spdlog::info("ConnectToPeer with address {} hostname {} and ports {} and {}", address, hostname,
                 protocol_port, data_port);
  }
};

TEST(ApiServer, Server) {
  // We run the test until the API client has received all tested methods.
  std::atomic<std::size_t> num_transactions_submitted = 0;
  std::atomic<std::size_t> num_finished_transactions_received = 0;
  std::atomic<std::size_t> num_net_version_responses = 0;
  auto test_still_running = [&]() {
    return num_transactions_submitted == 0 || num_finished_transactions_received == 0 ||
        num_net_version_responses == 0;
  };

  // Create a history state subscriber and execution task queue.
  ChainParameters chain_parameters;
  history::HistoryStateSubscriber history_state_subscriber;
  ExecutionTaskQueue execution_task_queue{chain_parameters};

  // Create a test user set.
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, 4);
  for (const auto& user : test_user_set) {
    spdlog::info("Test user: {}", user.address);
  }

  // Create the world state.
  StorageDatabase storage_database{NewTestWorkDir("api_dispatcher"), {}};
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  TransactionExecutor transaction_executor{chain_parameters, world_state};
  // Create the singleton state.
  SingletonKey singleton_key;
  world_state_modifier.singleton_state.CreateValue(singleton_key).value();
  for (const auto& user : test_user_set) {
    // Create the account.
    ExecutionAccountHandleView account =
        EXPECT(world_state_modifier.GetOrCreateAccountHandleView(user.address));

    // Give it lots of money so that the transactions below succeed.
    TestBalanceManager::SetBalance(*account, uint256(1) << uint256(200));

    // Then link the BLS key.
    ASSERT_TRUE(world_state_modifier.LinkAccountBLSKey(
        1, user.address,
        bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(
            user.public_keys->GetBLSPublicKey())));
  }

  // Create the mempool.
  MockedPeerNetworkTransport mocked_peer_network_transport;
  mempool::Mempool mempool{chain_parameters, test_user_set[0].address, world_state,
                           mocked_peer_network_transport};

  // Create the server.
  MockAPIHostInterface host_interface;
  event_loop::EventLoop server_event_loop{"api_server"};
  crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateNonRandomKeys(0);
  APIServer server{
      server_event_loop,           chain_parameters, storage_database, history_state_subscriber,
      execution_task_queue,        mempool,          world_state,      host_interface,
      private_keys.GetPublicKeys()};

  // And start the server.
  server.Start(19580, 19581);

  // Create a transaction generator.
  ERC20TransactionGenerator transaction_generator;

  // Run the server event loop.
  std::thread server_thread([&] {
    ASSERT_TRUE(server_event_loop.BlockingRunEventLoopUntilTrueWithTimeout(
        std::chrono::seconds(5), [&]() { return !test_still_running(); }));
  });

  // Start a client.
  std::thread client_thread([&]() {
    event_loop::EventLoop event_loop{"api_client"};
    APIClientParameters api_client_parameters;
    APIClient client{api_client_parameters, event_loop, "127.0.0.1:19581"};
    TransactionBatcherClient transaction_batcher_client{chain_parameters, client};

    // Create a transaction subscription.
    APIFinishedTransactionsSubscriptionHandler::Parameters subscription_parameters;
    subscription_parameters.transaction_senders.emplace();
    subscription_parameters.transaction_senders->emplace_back(test_user_set[0].address);
    subscription_parameters.transaction_senders->emplace_back(test_user_set[1].address);
    client.CreateTransactionSubscription(
        "somnia_finishedTransactions", subscription_parameters,
        [](auto) { spdlog::info("On subscription response"); },
        [&](APIFinishedTransactionsSubscriptionHandler::Event event) {
          spdlog::info("Received finished transaction {}", event.transaction_id);
          RELEASE_ASSERT(event.transaction_status == TransactionStatus::SUCCESS);
          num_finished_transactions_received++;
        });

    // Then submit a transaction.
    TransactionOwned transaction =
        transaction_generator.CreateRandomTransaction(test_user_set, test_user_set);
    transaction_batcher_client.SubmitTransaction(
        transaction, *test_user_set[transaction.from].private_keys, [&](RPCResult<void> result) {
          spdlog::info("transaction submitted {}", result);
          num_transactions_submitted++;
        });

    event_loop.SetRepeatedTimer(std::chrono::milliseconds(1), [&]() {
      client.GetNetVersion([&](auto response) {
        RELEASE_ASSERT(response);
        spdlog::info("Net version {}", *response);
        RELEASE_ASSERT(*response == chain_parameters.protocol_parameters.network_id);
        num_net_version_responses++;
      });
    });

    ASSERT_TRUE(event_loop.BlockingRunEventLoopUntilTrueWithTimeout(
        std::chrono::seconds(5), [&]() { return !test_still_running(); }));
  });

  auto start_time = MonotonicClock::now();
  while (test_still_running() && MonotonicClock::now() - start_time < std::chrono::seconds(5)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));

    // Run the execution core task queue.
    execution_task_queue.ExecutionCoreDrainTaskQueue(world_state, transaction_executor);

    // Run the mempool.
    mempool.TickProposerThread(mempool::ProposerThread{});
    for (std::size_t i = 0; i < chain_parameters.local_parameters.num_validation_workers; i++) {
      mempool.TickValidatorShard(mempool::ValidationThread{}, i);
    }
    mempool.TickExecutionCore(mempool::ExecutionThread{}, world_state);

    // And the API core result queue.
    execution_task_queue.ApiCoreDrainResultQueue();

    // Notify that a transaction has finished.
    TransactionOwned transaction =
        transaction_generator.CreateRandomTransaction(test_user_set, test_user_set);
    TransactionView transaction_view = transaction;
    TransactionId transaction_id = NonRandomHash(1);
    TransactionReceipt transaction_receipt;
    transaction_receipt.status = TransactionStatus::SUCCESS;
    transaction_receipt.execution_gas_consumed = 10;
    history_state_subscriber.HistoryThread_TransactionBundleFinished(
        {&transaction_view, 1}, {&transaction_id, 1}, {&transaction_receipt, 1}, 0, 0);
  }

  client_thread.join();
  server_thread.join();

  ASSERT_FALSE(test_still_running());
}
