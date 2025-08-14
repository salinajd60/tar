#pragma once

#include "eth_api_types.h"
#include "somnia/api/api_common.h"
#include "somnia/api/api_encoding.h"
#include "somnia/api/api_host_interface.h"
#include "somnia/api/api_shared_resources.h"
#include "somnia/lib/json.h"
#include "somnia/parameters/parameters.h"
#include <variant>

namespace somnia::api {

struct APISubscriber;

struct APIFinishedTransactionsSubscriptionHandler {
  struct Parameters {
    std::optional<std::vector<Address>> transaction_senders;
    std::optional<bool> subscribe_to_all_transactions;
  };

  struct Event {
    TransactionId transaction_id;
    TransactionStatus transaction_status;
    Address sender_address;
    std::uint64_t transaction_nonce;
  };

  APIFinishedTransactionsSubscriptionHandler(APISharedResources& shared_resources);

  SubscriptionId CreateSubscription(ConnectionId connection_id, Parameters parameters,
                                    std::function<void(SubscriptionId, Event)> on_event);

private:
  APISharedResources& shared_resources;
};

struct APINewHeadsSubscriptionHandler {
  using Event = APIEthNewHead;

  APINewHeadsSubscriptionHandler(const ChainParameters& chain_parameters,
                                 APISharedResources& shared_resources);

  SubscriptionId CreateSubscription(ConnectionId connection_id,
                                    std::function<void(SubscriptionId, Event)> on_event);

private:
  const ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APILogsSubscriptionHandler {
  struct Parameters {
    // The address can either be a single address or a list of addresses.
    std::optional<json::ListOrSingleItem<Address>> address;

    // The topic list is a list of topic placements, with each placement containing an OR of topics.
    // See documentation in https://docs.alchemy.com/reference/logs.
    std::vector<std::optional<json::ListOrSingleItem<Hash>>> topics;
  };

  using Event = APIEthTransactionReceiptLog;

  APILogsSubscriptionHandler(APISharedResources& shared_resources);

  SubscriptionId CreateSubscription(ConnectionId connection_id, Parameters parameters,
                                    std::function<void(SubscriptionId, Event)> on_event);

private:
  APISharedResources& shared_resources;
};

struct APIFinishedBlockSubscriptionHandler {
  using Event = struct {
    json::Quantity<LedgerBlockNumber> blockNumber;
    json::Quantity<std::uint64_t> totalTransactions;
  };

  APIFinishedBlockSubscriptionHandler(APISharedResources& shared_resources);

  SubscriptionId CreateSubscription(ConnectionId connection_id,
                                    std::function<void(SubscriptionId, Event)> on_event);

private:
  const ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

}  // namespace somnia::api