#include "api_filter.h"

namespace somnia::api {

APIFilterManager::APIFilterManager(const ChainParameters& chain_parameters,
                                   APISubscriber& api_subscriber)
: chain_parameters{chain_parameters}, api_subscriber{api_subscriber} {}

Optional<FilterId> APIFilterManager::TryAddBlockFilter(ConnectionId connection_id) {
  if (all_filters.size() >=
      chain_parameters.local_parameters.api_parameters.max_num_active_filters) {
    // We cannot handle any more active filters. Fail the request.
    return std::nullopt;
  }

  // Allocate a new subcription ID for this filter, which we also use as the filter ID.
  SubscriptionId subscription_id = api_subscriber.AllocateSubscriptionId();

  // Then allocate a new filter object, which we share into the subscription callback.
  std::shared_ptr<Filter> filter = std::make_shared<Filter>(
      connection_id, chain_parameters.local_parameters.api_parameters.filter_expiry_duration);
  filter->pending_ledger_block_hashes.emplace();

  // And add this filter to our own map.
  all_filters.emplace(subscription_id, filter);
  filters_per_connection[connection_id].emplace(subscription_id);

  // Then create a block subscription.
  APISubscriber::BlockSubscription block_subscription;
  block_subscription.on_block = [filter](const LedgerBlock& ledger_block) {
    filter->pending_ledger_block_hashes->emplace_back(ledger_block.ledger_block_hash);
  };
  api_subscriber.AddBlockSubscription(subscription_id, connection_id,
                                      std::move(block_subscription));

  // And use the subscription ID as the filter ID.
  return subscription_id;
}

Optional<FilterId> APIFilterManager::TryAddNewTransactionFilter(ConnectionId connection_id) {
  if (all_filters.size() >=
      chain_parameters.local_parameters.api_parameters.max_num_active_filters) {
    // We cannot handle any more active filters. Fail the request.
    return std::nullopt;
  }

  // Allocate a new subcription ID for this filter, which we also use as the filter ID.
  SubscriptionId subscription_id = api_subscriber.AllocateSubscriptionId();

  // Then allocate a new filter object, which we share into the subscription callback.
  std::shared_ptr<Filter> filter = std::make_shared<Filter>(
      connection_id, chain_parameters.local_parameters.api_parameters.filter_expiry_duration);
  filter->pending_transaction_ids.emplace();

  // And add this filter to our own map.
  all_filters.emplace(subscription_id, filter);
  filters_per_connection[connection_id].emplace(subscription_id);

  // Then create a transaction subscription to all transactions.
  APISubscriber::TransactionSubscription transaction_subscription;
  transaction_subscription.parameters.subscribe_to_all_transactions = true;
  transaction_subscription.on_transaction =
      [filter](const history::HistoryStateSubscriber::FinishedTransaction& finished_transaction) {
        filter->pending_transaction_ids->emplace_back(finished_transaction.transaction_id);
      };
  api_subscriber.AddTransactionSubscription(subscription_id, connection_id,
                                            std::move(transaction_subscription));

  // And use the subscription ID as the filter ID.
  return subscription_id;
}

// If set, the filter is guaranteed to receive logs from blocks >= next_block_number.
Optional<FilterId>
APIFilterManager::TryAddLogFilter(ConnectionId connection_id, LogFilterParameters parameters,
                                  Optional<LedgerBlockNumber>& last_finished_block_number) {
  if (all_filters.size() >=
      chain_parameters.local_parameters.api_parameters.max_num_active_filters) {
    // We cannot handle any more active filters. Fail the request.
    return std::nullopt;
  }

  // Allocate a new subcription ID for this filter, which we also use as the filter ID.
  SubscriptionId subscription_id = api_subscriber.AllocateSubscriptionId();

  // Then allocate a new filter object, which we share into the subscription callback.
  std::shared_ptr<Filter> filter = std::make_shared<Filter>(
      connection_id, chain_parameters.local_parameters.api_parameters.filter_expiry_duration);
  filter->pending_logs.emplace();
  filter->log_parameters = parameters;

  // And add this filter to our own map.
  all_filters.emplace(subscription_id, filter);
  filters_per_connection[connection_id].emplace(subscription_id);

  // Then create a block subscription.
  APISubscriber::LogSubscription log_subscription;
  log_subscription.parameters = std::move(parameters);
  log_subscription.on_log = [filter](const LedgerBlock& ledger_block,
                                     const history::HistoryStateSubscriber::FinishedLog& log) {
    filter->pending_logs->emplace_back(
        FilterLog{ledger_block.ledger_block_hash, ledger_block.consensus_block.block_number, log});
  };
  api_subscriber.AddLogSubscription(subscription_id, connection_id, std::move(log_subscription),
                                    last_finished_block_number);

  // And use the subscription ID as the filter ID.
  return subscription_id;
}

Optional<APIFilterManager::Filter&> APIFilterManager::GetFilter(FilterId filter_id) {
  auto filter_it = all_filters.find(filter_id);
  if (filter_it == all_filters.end()) {
    // This is not an active filter.
    return std::nullopt;
  }

  return *filter_it->second;
}

bool APIFilterManager::RemoveFilter(FilterId filter_id,
                                    Optional<ConnectionId> requesting_connection_id) {
  auto filter_it = all_filters.find(filter_id);
  if (filter_it == all_filters.end()) {
    // This is not an active filter.
    return false;
  }
  ConnectionId connection_id = filter_it->second->connection_id;

  if (requesting_connection_id && *requesting_connection_id != connection_id) {
    // The requesting connection does not own the filter.
    return false;
  }

  // Remove the associated subscription for this filter (filter_id is the same as subscription_id).
  api_subscriber.RemoveSubscription(filter_id, connection_id);

  // Remove the filter ID from the list of filters for this connection.
  filters_per_connection.at(connection_id).erase(filter_id);

  // And remove this filter.
  all_filters.erase(filter_it);
  return true;
}

void APIFilterManager::ConnectionClosed(ConnectionId connection_id) {
  // When a connection closed, we should automatically remove all filters from that
  // connection.
  auto connection_it = filters_per_connection.find(connection_id);
  if (connection_it != filters_per_connection.end()) {
    // Collect the filters into a vector, as RemoveFilter modifies this map.
    static thread_local std::vector<FilterId> filters_on_connection;
    filters_on_connection.clear();
    for (FilterId filter_id : connection_it->second) {
      filters_on_connection.emplace_back(filter_id);
    }

    for (FilterId filter_id : filters_on_connection) {
      RemoveFilter(filter_id);
    }
  }
  filters_per_connection.erase(connection_id);
}

void APIFilterManager::Tick() {
  // Collect together the filter IDs for expired filters.
  static thread_local std::vector<FilterId> expired_filters;
  expired_filters.clear();
  for (const auto& [filter_id, filter] : all_filters) {
    if (filter->expiry_time <= RealClock::now()) {
      expired_filters.push_back(filter_id);
    }
  }

  // Remove the expired filters.
  for (FilterId filter_id : expired_filters) {
    RemoveFilter(filter_id);
  }
}

}  // namespace somnia::api