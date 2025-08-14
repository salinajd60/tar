#pragma once

#include "somnia/api/api_client_parameters.h"
#include "somnia/api/api_common.h"
#include "somnia/api/handlers/api_subscriptions.h"
#include "somnia/parameters/parameters.h"
#include "somnia/transport/websocket_client.h"

namespace somnia::api {

// This client connects over websocket to the APIWebsocketServer. It uses the same handler types as
// the server in order to know the request and response types for each RPC, and then encodes and
// decodes the RPCs using JSON.
struct APIClient {
  APIClient(const APIClientParameters& parameters, event_loop::EventLoop& event_loop,
            const std::string& rpc_websocket_url);

  NON_COPYABLE_OR_MOVABLE(APIClient);

  void FailAllInFlightRequests(const RPCError& rpc_error);
  event_loop::TcpConnectionStatus GetConnectionStatus() const;
  void GetNetVersion(std::function<void(RPCResult<uint256>)> on_response);
  void CreateTransactionSubscription(
      std::string_view subscription_name,
      APIFinishedTransactionsSubscriptionHandler::Parameters parameters,
      std::function<void(RPCResult<SubscriptionId>)> on_started,
      std::function<void(APIFinishedTransactionsSubscriptionHandler::Event)> on_event);
  void
  CreateNewHeadSubscription(std::function<void(RPCResult<SubscriptionId>)> on_started,
                            std::function<void(APINewHeadsSubscriptionHandler::Event)> on_event);
  void CancelSubscription(SubscriptionId subscription_id);
  TransactionId
  SubmitNonBatchedTransaction(ByteSpanConst encoded_transaction_bundle,
                              std::function<void(RPCResult<TransactionId>)> on_submitted);
  void SubmitBatchedTransaction(const mempool::BatchedTransactionData& request,
                                std::function<void(RPCResult<void>)> on_response);
  void SubmitMerkleBatchSignature(const mempool::SignMerkleRootResponse& response);
  void GetCurrentAccountNonce(const Address& address,
                              std::function<void(RPCResult<std::uint64_t>)> on_result);
  void IsNodeReady(std::function<void(RPCResult<bool>)> on_result);
  void ConnectToPeer(const std::string& ip_address, std::uint16_t protocol_port,
                     std::uint16_t data_port);

  template <typename HandlerType>
  void AddEventHandler(std::function<void(typename HandlerType::Event)> on_event);
  template <typename HandlerType>
  void RunRequest(typename HandlerType::Request rpc_request,
                  std::function<void(RPCResult<typename HandlerType::Response>)> on_response);
  template <typename ParamsType, typename ResultType>
  void RunRequest(std::string_view method, ParamsType params,
                  std::function<void(RPCResult<ResultType>)> on_response);
  void SendEncodedRequest(std::string encoded_request,
                          std::function<void(RPCResult<std::string_view>)> on_response);
  // This will run the event loop until we have a response. Due to this running the event loop, it
  // cannot be called from inside an event loop callback.
  template <typename HandlerType>
  RPCResult<typename HandlerType::Response>
  BlockingRunRequest(typename HandlerType::Request rpc_request);
  // This is a utility method which will send the given transaction with the correct nonce, and wait
  // for the result, running the event loop until it completes. Due to this running the event loop,
  // it cannot be called from inside an event loop callback.
  RPCResult<APIEthTransactionReceipt>
  BlockingSendTransaction(const ChainParameters& chain_parameters,
                          const ecdsa::PrivateKey& private_key, TransactionView transaction);

private:
  // Responses just contain an ID, and no method name.
  struct JSONResponseHeader {
    std::uint64_t id;
  };

  // Events contain a method name, which is the method this event is for.
  struct JSONEventHeader {
    std::string_view method;
    json::RawJsonStringView params;
  };

  // Subscription events contain a method and then a subcription ID. We use this to route the
  // subscription event.
  struct JSONSubscriptionEventHeader {
    struct Params {
      json::Quantity<SubscriptionId> subscription;
    };

    std::string_view method;
    Params params;
  };

  struct InFlightRequest {
    MonotonicClock::time_point start_time;
    std::string encoded_request;
    std::function<void(std::string_view encoded_request, RPCResult<std::string_view>)>
        on_response_callback;
  };

  APIClientParameters parameters;
  event_loop::EventLoop& event_loop;
  ws::Client websocket_client;
  std::uint64_t next_request_id = 0;
  OrderedMap<std::uint64_t, InFlightRequest> in_flight_requests;
  UnorderedMap<SubscriptionId, std::function<void(std::string_view)>> active_subscription_callbacks;
  UnorderedMap<std::string, std::vector<std::function<void(std::string_view)>>>
      non_subscription_event_handlers;
  std::unique_ptr<event_loop::Timer> timeout_timer;

  template <typename Parameters, typename Event>
  void CreateSubscription(std::string_view subscription_name, Parameters subscription_parameters,
                          std::function<void(RPCResult<SubscriptionId>)> on_started,
                          std::function<void(Event)> on_event);
};

}  // namespace somnia::api
