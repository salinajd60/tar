#pragma once

#include "api_subscriber.h"
#include "somnia/lib/common_basic.h"

namespace somnia::api {

// We 1-1 match each filter with a subscription.
using FilterId = SubscriptionId;

// The APIFilterManager is a wrapper around the APISubscriber, which manages "filters" in the ETH
// JSON API. Filters are subscription that the user can poll, so the node buffers up all matched
// events since the last poll, and flushes them to the user when they do the next poll.
//
// We support the three ethereum filters: logs, new transactions, and new blocks.
struct APIFilterManager {
  using TransactionFilterParameters = APISubscriber::TransactionSubscriptionParameters;

  using LogFilterParameters = APISubscriber::LogSubscriptionParameters;

  struct FilterLog {
    Hash block_hash;
    LedgerBlockNumber block_number;
    history::HistoryStateSubscriber::FinishedLog log;
  };

  struct Filter {
    Filter(ConnectionId in_connection_id, RealClock::duration in_expiry_duration)
    : connection_id{in_connection_id}, expiry_duration{in_expiry_duration} {
      ResetExpirtyTimer();
    }

    void ResetExpirtyTimer() {
      expiry_time = RealClock::now() + expiry_duration;
    }

    ConnectionId connection_id;
    // Calls to `eth_getFilterLogs` require the original log parameters of a filter.
    Optional<LogFilterParameters> log_parameters;
    // One of these is filled in, depending on the filter type.
    Optional<std::vector<Hash>> pending_ledger_block_hashes;
    Optional<std::vector<TransactionId>> pending_transaction_ids;
    Optional<std::vector<FilterLog>> pending_logs;

    // This filter will be deleted past the expiry time.
    RealClock::duration expiry_duration;
    RealClock::time_point expiry_time;
  };

  APIFilterManager(const ChainParameters& chain_parameters, APISubscriber& api_subscriber);

  Optional<FilterId> TryAddBlockFilter(ConnectionId connection_id);
  Optional<FilterId> TryAddNewTransactionFilter(ConnectionId connection_id);
  // If set, the filter is guaranteed to receive logs from blocks > last_finished_block_number.
  Optional<FilterId> TryAddLogFilter(ConnectionId connection_id, LogFilterParameters parameters,
                                     Optional<LedgerBlockNumber>& last_finished_block_number);
  Optional<Filter&> GetFilter(FilterId filter_id);
  bool RemoveFilter(FilterId filter_id,
                    Optional<ConnectionId> requesting_connection_id = std::nullopt);
  void ConnectionClosed(ConnectionId connection_id);
  void Tick();

private:
  ChainParameters chain_parameters;
  APISubscriber& api_subscriber;
  UnorderedMap<FilterId, std::shared_ptr<Filter>> all_filters;
  UnorderedMap<ConnectionId, UnorderedSet<FilterId>> filters_per_connection;
};

}  // namespace somnia::api