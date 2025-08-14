#pragma once

#include "somnia/api/transaction_batcher_client.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/transaction_encoding.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generator.h"
#include <memory>

namespace somnia {

inline HistogramMetric<double> kTransactionExecutionLatencyMs{
    "transaction_execution_latency", {}, {1,    10,   100,   500,   750,   1000,  1300,
                                          1800, 2000, 2500,  3000,  3500,  4000,  5000,
                                          6000, 8000, 10000, 20000, 40000, 100000}};

struct Worker {
  struct Parameters {
    ChainParameters chain_parameters;
    std::size_t num_transactions_per_second;
    std::size_t tick_rate_ms = 2;
    std::string rpc_websocket_url;
    bool use_bls_flow = true;
  };

  NON_COPYABLE_OR_MOVABLE(Worker);

  Worker(Parameters parameters, TransactionGenerator& transaction_generator,
         const TestUserSet& receiver_user_set, const TestUserSet& sender_user_set)
  : parameters(parameters)
  , transaction_generator{transaction_generator}
  , receiver_user_set{receiver_user_set}
  , sender_user_set{sender_user_set} {
    event_loop = std::make_unique<event_loop::EventLoop>("load_tester_worker");
    event_loop->SetRepeatedTimer(std::chrono::milliseconds(parameters.tick_rate_ms),
                                 [this]() { Tick(); });

    // Create the API client.
    api::APIClientParameters api_client_parameters;
    api_client = std::make_unique<api::APIClient>(api_client_parameters, *event_loop,
                                                  parameters.rpc_websocket_url);

    // Create the transaction batcher client.
    transaction_batcher_client =
        std::make_unique<api::TransactionBatcherClient>(parameters.chain_parameters, *api_client);

    // Add the sender accounts.
    for (const TestUser& sender_user : sender_user_set) {
      SenderAccountData& account_data = accounts[sender_user.address];
      account_data.user = sender_user;
      sender_accounts_not_ready_yet.emplace(sender_user.address);
    }

    // Subscribe to all our sender account's finished transactions.
    api::APIFinishedTransactionsSubscriptionHandler::Parameters subscription_parameters;
    subscription_parameters.transaction_senders.emplace();
    for (const auto& sender_user : sender_user_set) {
      subscription_parameters.transaction_senders->emplace_back(sender_user.address);
    }
    api_client->CreateTransactionSubscription(
        "somnia_finishedTransactions", subscription_parameters,
        [](auto subscribe_result) {
          // This must succeed.
          RELEASE_ASSERT(subscribe_result);
        },
        [this](api::APIFinishedTransactionsSubscriptionHandler::Event transaction_event) {
          // This transaction has been executed.
          TransactionExecuted(transaction_event.sender_address, transaction_event.transaction_nonce,
                              transaction_event.transaction_status);
        });

    // And subscribe to the new blocks.
    api_client->CreateNewHeadSubscription(
        [](auto subscribe_result) {
          // This must succeed.
          RELEASE_ASSERT(subscribe_result);
        },
        [this](api::APINewHeadsSubscriptionHandler::Event new_head_event) {
          current_block_number = new_head_event.number;
        });

    // Start a timer to detect if the node is ready.
    event_loop->SetRepeatedTimer(std::chrono::milliseconds(100),
                                 [this]() { CheckIfNodeIsReady(); });
  }

  std::size_t GetNumSuccessfullyExecutedTransactions() const {
    return num_successfully_executed_transactions;
  }

  void Start() {
    thread =
        std::make_unique<BackgroundThread>("load_tester", [this](const IsRunningFlag& running) {
          event_loop->BlockingRunEventLoop(running);
        });
  }

  void Tick() {
    // Tick any accounts which are not ready yet.
    std::vector<Address> ready_accounts;
    for (const auto& address : sender_accounts_not_ready_yet) {
      SenderAccountData& account_data = accounts.at(address.address);
      TickNotReadyAccount(account_data);
      if (account_data.current_state == AccountState::READY_TO_EXECUTE) {
        ready_accounts.emplace_back(address.address);
      }
    }
    for (const Address& address : ready_accounts) {
      sender_accounts_not_ready_yet.erase(address);
    }

    // Send the random transactions.
    auto milliseconds_since_start = DurationToUnixMillis(MonotonicClock::now() - start_time);
    std::uint64_t target_num_transactions_to_submit =
        (parameters.num_transactions_per_second * milliseconds_since_start) / 1000;
    while (current_block_number.has_value() &&
           num_transactions_submitted < target_num_transactions_to_submit) {
      // Submit a transaction.
      SendRandomTransaction();

      // Then count that we have submitted this transaction.
      num_transactions_submitted++;
    }
  }

private:
  enum class AccountState {
    WAITING_FOR_NODE_IS_READY,
    WAITING_TO_REQUEST_NONCE,
    WAITING_FOR_NONCE,
    WAITING_TO_BE_LINKED,
    READY_TO_EXECUTE
  };

  struct PendingTransaction {
    MonotonicClock::time_point submit_time;
    Optional<MonotonicClock::time_point> finished_submit_time;
  };

  struct SenderAccountData {
    TestUser user;
    AccountState current_state = AccountState::WAITING_FOR_NODE_IS_READY;
    Optional<MonotonicClock::time_point> linked_transaction_send_time;
    Optional<LedgerBlockNumber> linked_block_number;
    // The account will not request its own nonce until the time is met.
    Optional<MonotonicClock::time_point> request_for_nonce_minimum_time;
    Optional<std::uint64_t> account_link_transaction_nonce;
    Optional<std::uint64_t> next_transaction_nonce;
    // These are keyed by the transaction nonce.
    UnorderedMap<std::uint64_t, PendingTransaction> pending_transactions;
  };

  Parameters parameters;
  TransactionGenerator& transaction_generator;
  const TestUserSet& receiver_user_set;
  TestUserSet sender_user_set;
  bool node_is_ready = false;
  UnorderedMap<HashableAddress, SenderAccountData> accounts;
  UnorderedSet<HashableAddress> sender_accounts_not_ready_yet;
  Optional<LedgerBlockNumber> current_block_number;
  MonotonicClock::time_point start_time = MonotonicClock::now();
  std::uint64_t num_transactions_submitted = 0;
  std::atomic<std::uint64_t> num_successfully_executed_transactions = 0;
  std::unique_ptr<event_loop::EventLoop> event_loop;
  std::unique_ptr<api::APIClient> api_client;
  std::unique_ptr<api::TransactionBatcherClient> transaction_batcher_client;
  std::unique_ptr<BackgroundThread> thread;

  void TickNotReadyAccount(SenderAccountData& account_data) {
    RELEASE_ASSERT(account_data.current_state != AccountState::READY_TO_EXECUTE);
    if (account_data.current_state == AccountState::WAITING_FOR_NODE_IS_READY) {
      if (!node_is_ready) {
        // The node is still not ready.
        return;
      }

      // The node is now ready. Move to requesting the nonce immediately.
      account_data.request_for_nonce_minimum_time = MonotonicClock::now();
      account_data.current_state = AccountState::WAITING_TO_REQUEST_NONCE;
    }

    if (account_data.current_state == AccountState::WAITING_TO_REQUEST_NONCE) {
      RELEASE_ASSERT(account_data.request_for_nonce_minimum_time);
      if (MonotonicClock::now() < *account_data.request_for_nonce_minimum_time) {
        // We are not allowed to request the nonce yet.
        return;
      }

      // We are passed the deadline to request the nonce. Do this now.
      account_data.request_for_nonce_minimum_time.reset();
      RequestAccountNonce(account_data);
    }

    if (account_data.current_state == AccountState::WAITING_FOR_NONCE) {
      if (!account_data.next_transaction_nonce) {
        // We have not received the initial account nonce yet.
        return;
      }

      if (parameters.use_bls_flow) {
        // We have the account nonce and we are using the BLS flow. Link the account.
        LinkAccount(account_data);
      } else {
        // We have the account nonce and we not using the BLS flow, so we are ready to execute.
        account_data.current_state = AccountState::READY_TO_EXECUTE;
      }
    }

    if (account_data.current_state == AccountState::WAITING_TO_BE_LINKED) {
      if (!account_data.linked_block_number) {
        // The account link transaction has not been executed yet.
        RELEASE_ASSERT(account_data.linked_transaction_send_time);
        if (MonotonicClock::now() > *account_data.linked_transaction_send_time +
                std::chrono::seconds(RandomInteger(10, 25))) {
          // Enough time has elapsed to re-try the link. Fetch the latest account nonce which will
          // try and re-link the account once it is received.
          spdlog::warn("Timed out waiting for account {} to be linked. Trying again.",
                       account_data.user.address);
          RequestAccountNonce(account_data);
        }
        return;
      }

      if (current_block_number &&
          !parameters.chain_parameters.protocol_parameters.IsBLSLinkUsable(
              *current_block_number, *account_data.linked_block_number)) {
        // The account is linked but the link is not usable yet.
        return;
      }

      // The account has been successfully linked and is now ready for execution.
      account_data.current_state = AccountState::READY_TO_EXECUTE;
    }
  }

  void RequestAccountNonceRefresh(SenderAccountData& account_data) {
    if (account_data.current_state == AccountState::WAITING_FOR_NONCE ||
        account_data.current_state == AccountState::WAITING_TO_REQUEST_NONCE) {
      // We are already waiting for a nonce on this account.
      return;
    }

    spdlog::info("Account {} is requesting to refresh its account nonce.",
                 account_data.user.address);
    // If a transaction fails, we request a nonce reset to make sure we are using the correct nonce.
    // To do this, we move the account back to WAITING_TO_REQUEST_NONCE.
    account_data.next_transaction_nonce.reset();
    sender_accounts_not_ready_yet.emplace(account_data.user.address);
    // Wait some time for any in-flight transactions to settle before we request the new nonce.
    account_data.request_for_nonce_minimum_time =
        MonotonicClock::now() + std::chrono::seconds(RandomInteger(5, 10));
    account_data.current_state = AccountState::WAITING_TO_REQUEST_NONCE;

    // And clear all in-process transactions as we are restarting with a new nonce.
    account_data.pending_transactions.clear();
  }

  void RequestAccountNonce(SenderAccountData& account_data) {
    // Request the initial account nonce.
    api_client->GetCurrentAccountNonce(
        account_data.user.address,
        [this, address = account_data.user.address](api::RPCResult<std::uint64_t> result) {
          if (!result) {
            spdlog::warn("Failed to retrieve account nonce for {}: {}", address, result.error());
            return;
          }

          // Set the nonce on the account data.
          accounts.at(address).next_transaction_nonce = *result;
        });

    // And wait for this nonce to arrive.
    account_data.current_state = AccountState::WAITING_FOR_NONCE;
  }

  void LinkAccount(SenderAccountData& account_data) {
    if (account_data.linked_block_number) {
      // This account is already linked. Move straight to waiting for link which will get handled in
      // the next call to TickNotReadyAccount.
      account_data.current_state = AccountState::WAITING_TO_BE_LINKED;
      return;
    }

    // Submit a transaction to link this account. First encode the BLS link transaction.
    static thread_local std::vector<std::uint8_t> encoded_transaction_bundle;
    std::uint64_t transaction_nonce = GetNextNonce(account_data);
    TransactionBundleEncoder::EncodeAndSignAccountBLSLinkTransaction(
        parameters.chain_parameters, *account_data.user.private_keys,
        account_data.user.public_keys->GetAccountBLSLink(), transaction_nonce,
        encoded_transaction_bundle);

    // Remember the time we tried to link the account.
    account_data.linked_transaction_send_time = MonotonicClock::now();

    // Then submit the transaction.
    api_client->SubmitNonBatchedTransaction(
        encoded_transaction_bundle,
        [this, user_address = account_data.user.address](auto response) {
          if (!response) {
            spdlog::warn("Submitting load tester account link for {} failed: {}", user_address,
                         response.error());

            // If we try and link an already linked account, this submission will fail. In this case
            // we assume it is because the account has already been linked.
            SenderAccountData& account_data = accounts.at(user_address);
            account_data.linked_block_number = current_block_number.value_or(0);

            // But we then need to refresh the nonce, as this link transaction has failed.
            RequestAccountNonceRefresh(account_data);
          }
        });

    // And remember the nonce we used for this transaction.
    account_data.account_link_transaction_nonce = transaction_nonce;

    // And wait for the account to be linked.
    account_data.current_state = AccountState::WAITING_TO_BE_LINKED;
  }

  void TransactionExecuted(const Address& sender_address, std::uint64_t transaction_nonce,
                           TransactionStatus transaction_status) {
    // Get the sender account data.
    SenderAccountData& account_data = accounts.at(sender_address);

    if (account_data.current_state == AccountState::WAITING_TO_BE_LINKED) {
      if (transaction_nonce == account_data.account_link_transaction_nonce.value_checked()) {
        // This is the transaction which linked this account.
        spdlog::info("Load tester linked account {} with status {}", sender_address,
                     transaction_status);

        // Mark the block number that the account was linked.
        account_data.linked_block_number = current_block_number.value_or(0);
      } else {
        spdlog::warn(
            "Load tester received unexpected transaction nonce {} for sender {} while waiting for "
            "account link.",
            transaction_nonce, sender_address);
      }
    }

    if (account_data.current_state == AccountState::READY_TO_EXECUTE) {
      // See if this is one of the pending transaction nonces.
      if (account_data.pending_transactions.contains(transaction_nonce)) {
        // This was one of our transactions.
        PendingTransaction& transaction = account_data.pending_transactions.at(transaction_nonce);

        // Record the end to end latency in the histogram.
        auto now = MonotonicClock::now();
        kTransactionExecutionLatencyMs.Observe(DurationToUnixMillis(now - transaction.submit_time));

        // And remove the pending transaction.
        account_data.pending_transactions.erase(transaction_nonce);

        if (transaction_status == TransactionStatus::SUCCESS) {
          num_successfully_executed_transactions++;
        }
      } else {
        spdlog::warn(
            "Load tester received unexpected transaction nonce {} for sender {} during normal "
            "execution.",
            transaction_nonce, sender_address);
      }
    }
  }

  void SendRandomTransaction() {
    // Create a random transaction.
    TransactionOwned transaction =
        transaction_generator.CreateRandomTransaction(receiver_user_set, sender_user_set);

    // Lookup the sender account.
    SenderAccountData& sender_account = accounts.at(transaction.from);

    if (sender_account.current_state != AccountState::READY_TO_EXECUTE) {
      // This account is not ready to sent transactions yet.
      return;
    }

    // Assign the nonce for this transaction.
    transaction.nonce = GetNextNonce(sender_account);

    // And add this as a pending transaction.
    PendingTransaction pending_transaction;
    pending_transaction.submit_time = MonotonicClock::now();
    sender_account.pending_transactions.emplace(transaction.nonce, pending_transaction);

    // And then submit the transaction.
    if (parameters.use_bls_flow) {
      // Submit BLS-flow transactions using the transaction batcher client.
      transaction_batcher_client->SubmitTransaction(
          transaction, *sender_account.user.private_keys,
          [this, sender_address = sender_account.user.address](api::RPCResult<void> result) {
            if (!result) {
              spdlog::warn("Failed to submit batched transaction: {}", result.error());

              // Request a nonce refresh on this account as a transaction has failed.
              RequestAccountNonceRefresh(accounts.at(sender_address));
            }
          });
    } else {
      // Submit non-BLS transactions via the API client.
      static thread_local std::vector<std::uint8_t> encoded_transaction_bundle;
      TransactionBundleEncoder::EncodeAndSignSingleTransaction(
          parameters.chain_parameters, transaction,
          sender_account.user.private_keys->GetECDSAPrivateKey(), encoded_transaction_bundle);
      api_client->SubmitNonBatchedTransaction(
          encoded_transaction_bundle,
          [this,
           sender_address = sender_account.user.address](api::RPCResult<TransactionId> response) {
            if (!response) {
              spdlog::warn("Failed to submit non-batched transaction: {}", response.error().error);

              // Request a nonce refresh on this account as a transaction has failed.
              RequestAccountNonceRefresh(accounts.at(sender_address));
            }
          });
    }
  }

  std::uint64_t GetNextNonce(SenderAccountData& account_data) {
    RELEASE_ASSERT(account_data.next_transaction_nonce);
    return (*account_data.next_transaction_nonce)++;
  }

  void CheckIfNodeIsReady() {
    if (node_is_ready) {
      // The node is already ready.
      return;
    }

    // Check if the node is ready.
    api_client->IsNodeReady([this](api::RPCResult<bool> result) {
      if (!result) {
        spdlog::warn("Failed to detect if node is ready.");
        return;
      }

      node_is_ready |= *result;
    });
  }
};

}  // namespace somnia