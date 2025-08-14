#pragma once

#include "api_common.h"
#include "somnia/history/state_subscriber.h"
#include "somnia/history/types.h"
#include "somnia/parameters/parameters.h"
#include "somnia/transport/websocket_server.h"

namespace somnia::api {

// Our API (and the ETH JSON API) allows users to "subscribe" to new data, and get back the new data
// either via pushed events (like eth_subscribe) or polling filters.
//
// This class manages these subscriptions on behalf of connections, and will only subscribe to tha
// actual data coming out of our backend once, then fanning it out here to all subscribed
// connections.
//
// When a connection is closed, this class will also clean up all of its subscriptions.
struct APISubscriber {
  struct BlockSubscription {
    std::function<void(const LedgerBlock&)> on_block;
    std::function<void(const LedgerBlock&, std::uint64_t)> on_block_finished;
  };

  struct TransactionSubscriptionParameters {
    std::vector<Address> transaction_senders;
    bool subscribe_to_all_transactions = false;
  };

  struct TransactionSubscription {
    TransactionSubscriptionParameters parameters;
    std::function<void(const history::HistoryStateSubscriber::FinishedTransaction&)> on_transaction;
  };

  struct LogSubscriptionParameters {
    LedgerBlockNumber minimum_block_number = 0;
    LedgerBlockNumber maximum_block_number = std::numeric_limits<LedgerBlockNumber>::max();
    history::LogFilter log_filter;

    bool LogMatchesSubscription(LedgerBlockNumber block_number,
                                const history::HistoryStateSubscriber::FinishedLog& log) const {
      if (block_number < minimum_block_number || block_number > maximum_block_number) {
        return false;
      }

      if (!log_filter.MatchesLog(log.log)) {
        return false;
      }

      return true;
    }
  };

  struct LogSubscription {
    LogSubscriptionParameters parameters;
    // Once this is called, all future matching logs will definitely have on_log called.
    std::function<void()> on_subscribed;
    std::function<void(const LedgerBlock&, const history::HistoryStateSubscriber::FinishedLog&)>
        on_log;
  };

  APISubscriber(history::HistoryStateSubscriber& state_subscriber)
  : state_subscriber{state_subscriber} {}

  SubscriptionId AllocateSubscriptionId() {
    return next_subscription_id++;
  }
  void AddBlockSubscription(SubscriptionId subscription_id, ConnectionId connection_id,
                            BlockSubscription new_subscription) {
    // Store the subscription.
    const Subscription& subscription =
        *all_subscriptions
             .emplace(subscription_id,
                      std::make_unique<Subscription>(Subscription::NewBlockSubscription(
                          connection_id, std::move(new_subscription))))
             .first->second;
    const BlockSubscription& block_subscription = *subscription.block_subscription;

    if (subscriptions_to_all_blocks.empty()) {
      // This is the first subscription to all blocks. Subscribe to all blocks using
      // the state subscriber.
      std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
      state_subscriber.ReaderThread_SetIsSubscribedToBlocks(guard, true);
    }

    // And register this subscription.
    subscriptions_to_all_blocks.emplace(subscription_id, &block_subscription);

    // And track that this connection now has this subscription.
    subscriptions_per_connection[connection_id].insert(subscription_id);
  }

  void AddTransactionSubscription(SubscriptionId subscription_id, ConnectionId connection_id,
                                  TransactionSubscription new_subscription) {
    // Store the subscription.
    const Subscription& subscription =
        *all_subscriptions
             .emplace(subscription_id,
                      std::make_unique<Subscription>(Subscription::NewTransactionSubscription(
                          connection_id, std::move(new_subscription))))
             .first->second;
    const TransactionSubscription& transaction_subscription =
        *subscription.transaction_subscription;

    // Add the subscription to all senders.
    for (const Address& sender : transaction_subscription.parameters.transaction_senders) {
      auto& subscriptions_to_sender = subscriptions_to_each_sender[sender];

      if (subscriptions_to_sender.empty()) {
        // This is the first active subscription to this sender. Subscribe to this sender using the
        // state subscriber.
        std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
        state_subscriber.ReaderThread_SetIsSubscribedToTransactionsFromSender(guard, sender, true);
      }

      // Register this subscription.
      subscriptions_to_sender.emplace(subscription_id, &transaction_subscription);
    }

    if (transaction_subscription.parameters.subscribe_to_all_transactions) {
      // This is a subscription to all transactions.
      if (subscriptions_to_all_transactions.empty()) {
        // This is the first subscription to all transactions. Subscribe to all transactions using
        // the state subscriber.
        std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
        state_subscriber.ReaderThread_SetIsSubscribedToAllTransactions(guard, true);
      }

      // And register this subscription.
      subscriptions_to_all_transactions.emplace(subscription_id, &transaction_subscription);
    }

    // And track that this connection now has this subscription.
    subscriptions_per_connection[connection_id].insert(subscription_id);
  }

  // `next_block_number` is set to the next block which this subscription is guaranteed to receive
  // logs from. This subscription will not receive logs from any previous block.
  //
  // If `next_block_number` is nullopt, no blocks have finished yet, and so the subscription will
  // receive logs from all blocks after the starting block.
  void AddLogSubscription(SubscriptionId subscription_id, ConnectionId connection_id,
                          LogSubscription new_subscription,
                          Optional<LedgerBlockNumber>& last_finished_block_number) {
    // Clear the last finished block, which we may write to later.
    last_finished_block_number.reset();

    // Store the subscription.
    Subscription& subscription =
        *all_subscriptions
             .emplace(subscription_id,
                      std::make_unique<Subscription>(Subscription::NewLogSubscription(
                          connection_id, std::move(new_subscription))))
             .first->second;
    LogSubscription& log_subscription = *subscription.log_subscription;

    // And track that this connection now has this subscription.
    subscriptions_per_connection[connection_id].insert(subscription_id);

    // We take change the log subscriptions in one big critical section, because it lets us also get
    // the next block to finish, and guarantee to the caller that they will receive logs from at
    // least that block.
    std::lock_guard guard{state_subscriber.GetSubscriptionLock()};

    if (log_subscription.parameters.log_filter.addresses) {
      // Add the subscription to all contract accounts.
      for (const Address& contract_address : *log_subscription.parameters.log_filter.addresses) {
        auto& subscriptions_to_contract_address =
            subscriptions_to_each_contract_address[contract_address];

        if (subscriptions_to_contract_address.empty()) {
          // This is the first active subscription to this contract address.
          state_subscriber.ReaderThread_SetIsSubscribedToLogsFromContract(guard, contract_address,
                                                                          true);
        }

        // Register this subscription.
        subscriptions_to_contract_address.emplace(subscription_id, &log_subscription);
      }
    } else {
      // This is a subscription to all logs.
      if (subscriptions_to_all_logs.empty()) {
        // This is the first active subscription to all logs. Start the subscription.
        state_subscriber.ReaderThread_SetIsSubscribedToAllLogs(guard, true);
      }

      // Add a subscription to all logs.
      subscriptions_to_all_logs.emplace(subscription_id, &log_subscription);
    }

    Optional<LedgerBlockNumber> next_block_number =
        state_subscriber.ReaderThread_GetNextBlockToFinish(guard);
    if (next_block_number) {
      // Ensure that we only run subscriptions from this block number.
      log_subscription.parameters.minimum_block_number =
          std::max(*next_block_number, log_subscription.parameters.minimum_block_number);

      // And set the last finished block number to the preceeding block number, if it exists.
      if (*next_block_number > 0) {
        last_finished_block_number = *next_block_number - 1;
      }
    }
  }

  bool RemoveSubscription(SubscriptionId subscription_id, ConnectionId connection_id) {
    auto subscription_it = all_subscriptions.find(subscription_id);
    if (subscription_it == all_subscriptions.end()) {
      // This subscription does not exist.
      return false;
    }
    const Subscription& subscription = *subscription_it->second;
    if (subscription.connection_id != connection_id) {
      // This subscription is not owned by this connection.
      return false;
    }

    // Remove the subscription from this connection information.
    auto connection_it = subscriptions_per_connection.find(subscription.connection_id);
    connection_it->second.erase(subscription_id);
    if (connection_it->second.empty()) {
      subscriptions_per_connection.erase(connection_it);
    }

    // And remove the subscription itself.
    if (subscription.transaction_subscription) {
      for (const Address& sender :
           subscription.transaction_subscription->parameters.transaction_senders) {
        // Remove the subscription to this sender.
        auto subscriptions_for_sender_it = subscriptions_to_each_sender.find(sender);
        RELEASE_ASSERT(subscriptions_for_sender_it != subscriptions_to_each_sender.end());
        RELEASE_ASSERT(subscriptions_for_sender_it->second.count(subscription_id));
        subscriptions_for_sender_it->second.erase(subscription_id);
        if (subscriptions_for_sender_it->second.empty()) {
          // This was the last subscription for this sender. Remove the subscription from the state
          // subscriber.
          {
            std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
            state_subscriber.ReaderThread_SetIsSubscribedToTransactionsFromSender(guard, sender,
                                                                                  false);
          }

          // And then remove the local subscriptions map for this sender.
          subscriptions_to_each_sender.erase(subscriptions_for_sender_it);
        }
      }

      if (subscription.transaction_subscription->parameters.subscribe_to_all_transactions) {
        // This was a subscription to all transactions. Remove this subscription.
        subscriptions_to_all_transactions.erase(subscription_id);
        if (subscriptions_to_all_transactions.empty()) {
          // This was the last subscription to all transactions. Remove this subscription from the
          // state subscriber.
          std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
          state_subscriber.ReaderThread_SetIsSubscribedToAllTransactions(guard, false);
        }
      }

    } else if (subscription.block_subscription) {
      // Unsubscribe from all blocks.
      subscriptions_to_all_blocks.erase(subscription_id);
      if (subscriptions_to_all_blocks.empty()) {
        // This was the last subscription to all blocks. Remove this subscription from the
        // state subscriber.
        std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
        state_subscriber.ReaderThread_SetIsSubscribedToBlocks(guard, false);
      }
    } else if (subscription.log_subscription) {
      if (subscription.log_subscription->parameters.log_filter.addresses) {
        for (const Address& contract_address :
             *subscription.log_subscription->parameters.log_filter.addresses) {
          // Remove the subscription to this contract address.
          auto subscriptions_for_contract_it =
              subscriptions_to_each_contract_address.find(contract_address);
          RELEASE_ASSERT(subscriptions_for_contract_it !=
                         subscriptions_to_each_contract_address.end());
          RELEASE_ASSERT(subscriptions_for_contract_it->second.count(subscription_id));
          subscriptions_for_contract_it->second.erase(subscription_id);
          if (subscriptions_for_contract_it->second.empty()) {
            // This was the last subscription for this contract address. Remove the subscription
            // from the state subscriber.
            {
              std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
              state_subscriber.ReaderThread_SetIsSubscribedToLogsFromContract(
                  guard, contract_address, false);
            }

            // And then remove the local subscriptions map for this contract address.
            subscriptions_to_each_contract_address.erase(subscriptions_for_contract_it);
          }
        }
      } else {
        // Remove the subscription to all logs.
        subscriptions_to_all_logs.erase(subscription_id);

        if (subscriptions_to_all_logs.empty()) {
          // This was the last subscription to all logs.
          std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
          state_subscriber.ReaderThread_SetIsSubscribedToAllLogs(guard, false);
        }
      }

    } else {
      RELEASE_ASSERT(false);
    }

    // Then remove the subscription from the subscriptions map.
    all_subscriptions.erase(subscription_it);
    return true;
  }

  void ConnectionClosed(ConnectionId connection_id) {
    // When a connection closed, we should automatically remove all subscriptions from that
    // connection.
    auto connection_it = subscriptions_per_connection.find(connection_id);
    if (connection_it != subscriptions_per_connection.end()) {
      // Collect the subscriptions into a vector, as RemoveSubscription modifies this map.
      static thread_local std::vector<SubscriptionId> subscriptions_on_connection;
      subscriptions_on_connection.clear();
      for (SubscriptionId subscription_id : connection_it->second) {
        subscriptions_on_connection.emplace_back(subscription_id);
      }

      for (SubscriptionId subscription_id : subscriptions_on_connection) {
        RemoveSubscription(subscription_id, connection_id);
      }
    }
    subscriptions_per_connection.erase(connection_id);
  }

  void Tick() {
    // Flush any of the new data.
    state_subscriber.ReaderThread_ProcessFinishedResults(
        [&](LedgerBlock block, Span<const history::HistoryStateSubscriber::FinishedLog> logs,
            std::uint64_t num_transactions) {
          // Fire off the callback for anyone subscribed to all blocks.
          for (const auto& [_, subscription] : subscriptions_to_all_blocks) {
            if (subscription->on_block) {
              subscription->on_block(block);
            }
          }

          // Fire off the callback for anyone subscribed to each log's contract account.
          for (const auto& log : logs) {
            auto subscriptions_it = subscriptions_to_each_contract_address.find(log.log.address);
            if (subscriptions_it == subscriptions_to_each_contract_address.end()) {
              // Nobody is subscribed to this contract address.
              continue;
            }

            for (const auto& [subscription_id, subscription] : subscriptions_it->second) {
              RELEASE_ASSERT(all_subscriptions.count(subscription_id));
              if (subscription->parameters.LogMatchesSubscription(
                      block.consensus_block.block_number, log)) {
                subscription->on_log(block, log);
              }
            }
          }

          // Fire off the callback for anyone subscribed to all logs.
          for (const auto& log : logs) {
            for (const auto& [_, subscription] : subscriptions_to_all_logs) {
              if (subscription->parameters.LogMatchesSubscription(
                      block.consensus_block.block_number, log)) {
                subscription->on_log(block, log);
              }
            }
          }

          for (const auto& [_, subscription] : subscriptions_to_all_blocks) {
            if (subscription->on_block_finished) {
              subscription->on_block_finished(block, num_transactions);
            }
          }
        },
        [&](Span<const history::HistoryStateSubscriber::FinishedTransaction> transactions) {
          // Fire off the callback for anyone subscribed to all transactions.
          for (const auto& [_, subscription] : subscriptions_to_all_transactions) {
            for (const auto& transaction : transactions) {
              subscription->on_transaction(transaction);
            }
          }

          // Then fire off the callback for anyone subscribed to specific senders.
          for (const auto& transaction : transactions) {
            auto subscriptions_it = subscriptions_to_each_sender.find(transaction.sender);
            if (subscriptions_it == subscriptions_to_each_sender.end()) {
              // Nobody is subscribed to this sender.
              continue;
            }

            for (const auto& [_, subscription] : subscriptions_it->second) {
              subscription->on_transaction(transaction);
            }
          }
        });
  }

private:
  struct Subscription {
    ConnectionId connection_id;
    Optional<BlockSubscription> block_subscription;
    Optional<BlockSubscription> finished_block_subscription;
    Optional<TransactionSubscription> transaction_subscription;
    Optional<LogSubscription> log_subscription;

    static Subscription NewBlockSubscription(ConnectionId connection_id,
                                             BlockSubscription block_subscription) {
      Subscription subscription;
      subscription.connection_id = connection_id;
      subscription.block_subscription = std::move(block_subscription);
      return subscription;
    }

    static Subscription
    NewTransactionSubscription(ConnectionId connection_id,
                               TransactionSubscription transaction_subscription) {
      Subscription subscription;
      subscription.connection_id = connection_id;
      subscription.transaction_subscription = std::move(transaction_subscription);
      return subscription;
    }

    static Subscription NewLogSubscription(ConnectionId connection_id,
                                           LogSubscription log_subscription) {
      Subscription subscription;
      subscription.connection_id = connection_id;
      subscription.log_subscription = std::move(log_subscription);
      return subscription;
    }
  };

  history::HistoryStateSubscriber& state_subscriber;
  SubscriptionId next_subscription_id = 0;
  UnorderedMap<SubscriptionId, std::unique_ptr<Subscription>> all_subscriptions;
  UnorderedMap<ConnectionId, UnorderedSet<SubscriptionId>> subscriptions_per_connection;
  UnorderedMap<HashableAddress, UnorderedMap<SubscriptionId, const TransactionSubscription*>>
      subscriptions_to_each_sender;
  UnorderedMap<HashableAddress, UnorderedMap<SubscriptionId, const LogSubscription*>>
      subscriptions_to_each_contract_address;
  UnorderedMap<SubscriptionId, const BlockSubscription*> subscriptions_to_all_blocks;
  UnorderedMap<SubscriptionId, const TransactionSubscription*> subscriptions_to_all_transactions;
  UnorderedMap<SubscriptionId, const LogSubscription*> subscriptions_to_all_logs;
};

}  // namespace somnia::api