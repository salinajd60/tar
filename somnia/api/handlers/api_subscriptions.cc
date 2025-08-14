#include "somnia/api/handlers/api_subscriptions.h"

#include "somnia/api/api_common.h"
#include "somnia/api/api_subscriber.h"

namespace somnia::api {

APIFinishedTransactionsSubscriptionHandler::APIFinishedTransactionsSubscriptionHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

SubscriptionId APIFinishedTransactionsSubscriptionHandler::CreateSubscription(
    ConnectionId connection_id, Parameters parameters,
    std::function<void(SubscriptionId, Event)> on_event) {
  return shared_resources.Modify([&](APISharedResources::State& state) {
    // We are subscribing to all finished transactions. Create an API subscription.
    SubscriptionId subscription_id = state.subscriber.AllocateSubscriptionId();
    APISubscriber::TransactionSubscription subscription;
    if (parameters.subscribe_to_all_transactions) {
      subscription.parameters.subscribe_to_all_transactions =
          *parameters.subscribe_to_all_transactions;
    }
    if (parameters.transaction_senders) {
      for (const auto& sender : *parameters.transaction_senders) {
        subscription.parameters.transaction_senders.emplace_back(sender);
      }
    }

    // And create the callback for new transactions.
    subscription.on_transaction =
        [subscription_id, on_event = std::move(on_event)](
            const history::HistoryStateSubscriber::FinishedTransaction& finished_transaction) {
          // One of our subscriptions has a new transaction. Create the event.
          Event transaction_event;
          transaction_event.transaction_id = finished_transaction.transaction_id;
          transaction_event.transaction_status = finished_transaction.transaction_status;
          transaction_event.sender_address = finished_transaction.sender;
          transaction_event.transaction_nonce = finished_transaction.transaction_nonce;

          // And call the on_event callback.
          on_event(subscription_id, transaction_event);
        };
    state.subscriber.AddTransactionSubscription(subscription_id, connection_id,
                                                std::move(subscription));

    return subscription_id;
  });
}

APINewHeadsSubscriptionHandler::APINewHeadsSubscriptionHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

SubscriptionId APINewHeadsSubscriptionHandler::CreateSubscription(
    ConnectionId connection_id, std::function<void(SubscriptionId, Event)> on_event) {
  return shared_resources.Modify([&](APISharedResources::State& state) {
    // We are subscribing to all new blocks. Create an API subscription.
    SubscriptionId subscription_id = state.subscriber.AllocateSubscriptionId();
    APISubscriber::BlockSubscription subscription;

    // And create the callback for new blocks.
    subscription.on_block = [subscription_id, on_event = std::move(on_event),
                             this](const LedgerBlock& block) {
      // One of our subscriptions has a new block. Create the event.
      APIEthNewHead block_event = APIEthNewHead::FromLedgerBlock(chain_parameters, block);

      // And call the on_event callback.
      on_event(subscription_id, std::move(block_event));
    };
    state.subscriber.AddBlockSubscription(subscription_id, connection_id, std::move(subscription));

    return subscription_id;
  });
}

APILogsSubscriptionHandler::APILogsSubscriptionHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

SubscriptionId APILogsSubscriptionHandler::CreateSubscription(
    ConnectionId connection_id, Parameters parameters,
    std::function<void(SubscriptionId, Event)> on_event) {
  return shared_resources.Modify([&](APISharedResources::State& state) {
    // We are subscribing to logs. Create an API subscription for the logs from the matching
    // contract accounts.
    SubscriptionId subscription_id = state.subscriber.AllocateSubscriptionId();
    APISubscriber::LogSubscription subscription;
    if (parameters.address) {
      subscription.parameters.log_filter.addresses = parameters.address->list;
    }
    for (const auto& selector : parameters.topics) {
      auto& selector_set = subscription.parameters.log_filter.topic_selectors.emplace_back();
      if (selector) {
        selector_set = selector->list;
      }
    }

    // And create the callback for the logs.
    subscription.on_log = [subscription_id, on_event = std::move(on_event)](
                              const LedgerBlock& block,
                              const history::HistoryStateSubscriber::FinishedLog& log) {
      // One of our subscriptions has a new log. Create the event.
      APIEthTransactionReceiptLog log_event;
      log_event.address = log.log.address;
      log_event.topics.assign(log.log.topics.begin(), log.log.topics.end());
      log_event.data = json::HexEncodedBytes::FromSpan(log.log.data);
      log_event.blockNumber = block.consensus_block.block_number;
      log_event.transactionHash = log.transaction_id;
      log_event.transactionIndex = log.transaction_index_in_block;
      log_event.blockHash = block.ledger_block_hash;
      log_event.logIndex = log.log_index_in_block;

      // And call the on_event callback.
      on_event(subscription_id, std::move(log_event));
    };
    Optional<LedgerBlockNumber> last_finished_block_number;
    state.subscriber.AddLogSubscription(subscription_id, connection_id, std::move(subscription),
                                        last_finished_block_number);

    return subscription_id;
  });
}

APIFinishedBlockSubscriptionHandler::APIFinishedBlockSubscriptionHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

SubscriptionId APIFinishedBlockSubscriptionHandler::CreateSubscription(
    ConnectionId connection_id, std::function<void(SubscriptionId, Event)> on_event) {
  return shared_resources.Modify([&](APISharedResources::State& state) {
    // We are subscribing to all new blocks. Create an API subscription.
    SubscriptionId subscription_id = state.subscriber.AllocateSubscriptionId();
    APISubscriber::BlockSubscription subscription;

    // And create the callback for new blocks.
    subscription.on_block_finished = [subscription_id, on_event = std::move(on_event)](
                                         const LedgerBlock& block, std::uint64_t num_transactions) {
      Event event;
      event.blockNumber = block.consensus_block.block_number;
      event.totalTransactions = num_transactions;
      on_event(subscription_id, event);
    };
    state.subscriber.AddBlockSubscription(subscription_id, connection_id, std::move(subscription));

    return subscription_id;
  });
}

}  // namespace somnia::api