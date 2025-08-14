#pragma once

#include "somnia/api/api_common.h"
#include "somnia/api/api_encoding.h"
#include "somnia/api/api_filter.h"
#include "somnia/api/api_host_interface.h"
#include "somnia/api/api_proxy.h"
#include "somnia/api/api_shared_resources.h"
#include "somnia/api/handlers/api_subscriptions.h"
#include "somnia/lib/json.h"
#include "somnia/parameters/parameters.h"

namespace somnia::api {

struct APISubscriber;

struct APINetVersionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "net_version";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = json::Quantity<uint256>;

  APINetVersionRPCHandler(const ChainParameters& chain_parameters);

  void HandleRequest(RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
};

struct APIChainIdRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_chainId";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = json::Quantity<uint256>;

  APIChainIdRPCHandler(const ChainParameters& chain_parameters);

  void HandleRequest(RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
};

struct APISyncingRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_syncing";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = bool;

  APISyncingRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APINetListeningRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "net_listening";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = bool;

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APIClientVersionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "web3_clientVersion";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = std::string;

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APISha3RPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "web3_sha3";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = json::TupleOrFirstItem<json::HexEncodedBytes>;
  using Response = Hash;

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APIGetAccountsRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_accounts";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = std::vector<Address>;

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APISimulateTransactionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_call";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;
  using Request =
      json::TupleOrFirstItem<APIEthTransactionRequest, BlockLabelOrHash, APIEthStateOverrideSet>;
  using Response = json::HexEncodedBytes;

  APISimulateTransactionRPCHandler(const ChainParameters& chain_parameters,
                                   APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIEstimateGasRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_estimateGas";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;
  using Request =
      json::TupleOrFirstItem<APIEthTransactionRequest, BlockLabel, APIEthStateOverrideSet>;
  using Response = json::Quantity<std::uint64_t>;

  APIEstimateGasRPCHandler(const ChainParameters& chain_parameters,
                           APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APICreateAccessListRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_createAccessList";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;
  using Request = json::TupleOrFirstItem<APIEthTransactionRequest, BlockLabel>;
  using Response = std::tuple<std::vector<bool>, json::Quantity<std::uint64_t>>;

  APICreateAccessListRPCHandler(const ChainParameters& chain_parameters,
                                APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APISubmitEthereumTransactionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_sendRawTransaction";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;

  using Request = json::TupleOrFirstItem<json::HexEncodedBytes>;
  using Response = TransactionId;

  APISubmitEthereumTransactionRPCHandler(const ChainParameters& chain_parameters,
                                         APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetTransactionByHashRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getTransactionByHash";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;

  using Request = json::TupleOrFirstItem<TransactionId>;
  using Response = std::optional<APIEthTransaction>;

  APIGetTransactionByHashRPCHandler(const ChainParameters& chain_parameters,
                                    APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the transaction locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetTransactionByBlockHashAndIndexRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getTransactionByBlockHashAndIndex";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;

  using Request = std::tuple<TransactionId, json::Quantity<std::uint64_t>>;
  using Response = std::optional<APIEthTransaction>;

  APIGetTransactionByBlockHashAndIndexRPCHandler(const ChainParameters& chain_parameters,
                                                 APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the transaction locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetTransactionByBlockNumberAndIndexRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getTransactionByBlockNumberAndIndex";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;

  using Request = std::tuple<BlockLabel, json::Quantity<std::uint64_t>>;
  using Response = std::optional<APIEthTransaction>;

  APIGetTransactionByBlockNumberAndIndexRPCHandler(
      APISharedResources& shared_resources,
      APIGetTransactionByBlockHashAndIndexRPCHandler& get_transaction_handler);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the transaction locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  APISharedResources& shared_resources;
  APIGetTransactionByBlockHashAndIndexRPCHandler& get_transaction_handler;
};

struct APIGetTransactionReceiptRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getTransactionReceipt";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;

  using Request = json::TupleOrFirstItem<TransactionId>;
  using Response = std::optional<APIEthTransactionReceipt>;

  APIGetTransactionReceiptRPCHandler(const ChainParameters& chain_parameters,
                                     APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the transaction locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetBlockReceiptsRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getBlockReceipts";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;

  using Request = json::TupleOrFirstItem<BlockLabelOrHash>;
  using Response = std::vector<APIEthTransactionReceipt>;

  APIGetBlockReceiptsRPCHandler(const ChainParameters& chain_parameters,
                                APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetBalanceRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getBalance";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = json::TupleOrFirstItem<Address, BlockLabel>;
  using Response = json::Quantity<uint256>;

  APIGetBalanceRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APIGetLogsRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getLogs";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;

  struct Options {
    std::optional<BlockLabel> fromBlock;
    std::optional<BlockLabel> toBlock;
    std::optional<json::ListOrSingleItem<Address>> address;
    // The topic list is a list of topic placements, with each placement containing an OR of topics.
    // See documentation in https://docs.alchemy.com/reference/logs. If a topic is null, it is
    // ignored in the list of topics.
    std::optional<std::vector<std::optional<json::ListOrSingleItem<Hash>>>> topics;
    std::optional<Hash> blockHash;
  };

  using Request = json::TupleOrFirstItem<Options>;
  using Response = std::vector<APIEthTransactionReceiptLog>;

  APIGetLogsRPCHandler(const ChainParameters& chain_parameters,
                       APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetCodeRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getCode";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;

  using Request = json::TupleOrFirstItem<Address, BlockLabel>;
  using Response = json::HexEncodedBytes;

  APIGetCodeRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APIGetStorageRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getStorageAt";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;

  using Request = std::tuple<Address, json::Quantity<uint256>, BlockLabel>;
  using Response = json::HexEncodedBytes;

  APIGetStorageRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APIFeeHistoryRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_feeHistory";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;

  // (blockCount, newestBlock, rewardPercentiles)
  using Request = std::tuple<json::Quantity<std::uint64_t>, BlockLabel, std::vector<double>>;
  using Response = APIEthFeeHistory;

  APIFeeHistoryRPCHandler(const ChainParameters& chain_parameters,
                          APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGasPriceRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_gasPrice";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = json::Quantity<uint256>;

  APIGasPriceRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APIMaxPriorityFeePerGasRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_maxPriorityFeePerGas";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = json::Quantity<uint256>;

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APIGetHeaderByHashRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getHeaderByHash";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = json::TupleOrFirstItem<Hash>;
  using Response = std::optional<APIEthBlockData>;

  APIGetHeaderByHashRPCHandler(const ChainParameters& chain_parameters,
                               APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetHeaderByNumberRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getHeaderByNumber";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = json::TupleOrFirstItem<BlockLabel>;
  using Response = std::optional<APIEthBlockData>;

  APIGetHeaderByNumberRPCHandler(const ChainParameters& chain_parameters,
                                 APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetBlockByHashRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getBlockByHash";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  using Request = json::TupleOrFirstItem<Hash, bool>;
  using Response = std::optional<APIEthBlockData>;

  APIGetBlockByHashRPCHandler(const ChainParameters& chain_parameters,
                              APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetBlockByNumberRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getBlockByNumber";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  using Request = json::TupleOrFirstItem<BlockLabel, bool>;
  using Response = std::optional<APIEthBlockData>;

  APIGetBlockByNumberRPCHandler(const ChainParameters& chain_parameters,
                                APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetBlockTransactionCountByHashRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getBlockTransactionCountByHash";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  using Request = json::TupleOrFirstItem<Hash>;
  using Response = json::Quantity<std::uint64_t>;

  APIGetBlockTransactionCountByHashRPCHandler(const ChainParameters& chain_parameters,
                                              APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned zero.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && response->value == 0;
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIGetBlockTransactionCountByNumberRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getBlockTransactionCountByNumber";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  using Request = json::TupleOrFirstItem<BlockLabel>;
  using Response = json::Quantity<std::uint64_t>;

  APIGetBlockTransactionCountByNumberRPCHandler(const ChainParameters& chain_parameters,
                                                APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned zero.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && response->value == 0;
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIBlockNumberRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_blockNumber";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = json::Quantity<LedgerBlockNumber>;

  APIBlockNumberRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APITransactionCountRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getTransactionCount";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;
  using Request = json::TupleOrFirstItem<Address, BlockLabel>;
  using Response = json::Quantity<std::uint64_t>;

  APITransactionCountRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APISubscribeRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_subscribe";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kHasEvents = true;
  static constexpr std::string_view kEventMethodName = "eth_subscription";

  struct Event {
    json::Quantity<SubscriptionId> subscription;
    json::RawJsonStringView result;
  };

  using Request = json::TupleOrFirstItem<std::string_view, json::RawJsonStringView>;
  using Response = json::Quantity<SubscriptionId>;

  APISubscribeRPCHandler(const ChainParameters& chain_parameters,
                         APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response,
                     std::function<void(Event)> on_event);

private:
  const ChainParameters chain_parameters;
  APISharedResources& shared_resources;
  APIFinishedTransactionsSubscriptionHandler finished_transactions_handler{shared_resources};
  APINewHeadsSubscriptionHandler new_heads_handler{chain_parameters, shared_resources};
  APILogsSubscriptionHandler logs_handler{shared_resources};
  APIFinishedBlockSubscriptionHandler finished_block_handler{shared_resources};

  template <typename Parameters>
  static bool TryParseParameters(const Request& request, Parameters& parameters);
  template <typename EventType>
  static void SerialiseEvent(SubscriptionId subscription_id, EventType event_payload, Event& event);
};

struct APIUnsubscribeRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_unsubscribe";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  using Request = json::TupleOrFirstItem<json::Quantity<SubscriptionId>>;
  using Response = bool;

  APIUnsubscribeRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APINewFilterRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_newFilter";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;

  struct Parameters {
    std::optional<BlockLabel> fromBlock;
    std::optional<BlockLabel> toBlock;
    std::optional<json::ListOrSingleItem<Address>> address;
    std::optional<std::vector<std::optional<json::ListOrSingleItem<Hash>>>> topics;
  };

  using Request = json::TupleOrFirstItem<Parameters>;
  using Response = json::Quantity<FilterId>;

  APINewFilterRPCHandler(const ChainParameters& chain_parameters,
                         APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Filter RPCs should never proxy, as the filters are stateful.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return false;
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APINewBlockFilterRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_newBlockFilter";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  using Request = NoRequestParameters;
  using Response = json::Quantity<FilterId>;

  APINewBlockFilterRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Filter RPCs should never proxy, as the filters are stateful.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return false;
  }

private:
  APISharedResources& shared_resources;
};

struct APINewPendingTransactionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_newPendingTransactionFilter";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  using Request = NoRequestParameters;
  using Response = json::Quantity<FilterId>;

  APINewPendingTransactionRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Filter RPCs should never proxy, as the filters are stateful.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return false;
  }

private:
  APISharedResources& shared_resources;
};

struct APIUninstallFilterRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_uninstallFilter";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  using Request = json::TupleOrFirstItem<json::Quantity<FilterId>>;
  using Response = bool;

  APIUninstallFilterRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Filter RPCs should never proxy, as the filters are stateful.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return false;
  }

private:
  APISharedResources& shared_resources;
};

struct APIGetFilterChangesRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getFilterChanges";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  using Request = json::TupleOrFirstItem<json::Quantity<FilterId>>;
  using Response = json::RawJsonString;

  APIGetFilterChangesRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Filter RPCs should never proxy, as the filters are stateful.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return false;
  }

private:
  APISharedResources& shared_resources;
};

struct APIGetFilterLogsRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "eth_getFilterLogs";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;

  using Request = json::TupleOrFirstItem<json::Quantity<FilterId>>;
  using Response = std::vector<APIEthTransactionReceiptLog>;

  APIGetFilterLogsRPCHandler(const ChainParameters& chain_parameters,
                             APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Filter RPCs should never proxy, as the filters are stateful.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return false;
  }

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

}  // namespace somnia::api