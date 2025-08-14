#pragma once

#include "api_proxy.h"
#include "api_shared_resources.h"
#include "somnia/api/api_common.h"
#include "somnia/api/api_rpc_recorder.h"
#include "somnia/api/api_subscriber.h"
#include "somnia/api/handlers/api_subscriptions.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/api/handlers/somnia_api_handlers.h"
#include "somnia/parameters/parameters.h"
#include "somnia/transport/http_server.h"

namespace somnia::api {

// The APIDispatcher is run on the server, and is responsible for accepting JSON encoded requests
// (which are potentially batched), and parsing and dispatching them to the appropriate RPC
// handlers.
//
// The RPC handlers are registered in the APIDispatcher constructor.
//
// We run one APIDispatcher for each API background worker thread.
struct APIDispatcher {
  struct JSONRPCParameters {
    RequestDetails request_details;
    std::string encoded_request;
    bool is_authorised = false;
    std::function<void(std::string, http::HTTPStatus)> on_response;
    std::function<void(std::string)> on_subscriber_event;
  };

  APIDispatcher(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                APISharedResources& shared_resources, crypto::PublicKeys node_public_keys,
                APIProxy& proxy);

  // This must be fully thread-safe. It should return the speed class of the called RPC.
  APIRPCSpeed GetSpeedClass(const std::string& request_json) const;
  void HandleJSONRequest(JSONRPCParameters json_rpc_parameters);
  static void RespondWithTooManyRequests(JSONRPCParameters json_rpc_parameters);

private:
  // A request contains a user request ID, which can be a JSON number, null or a string.
  using JSONUserRequestId = std::variant<std::string, std::int64_t, std::optional<std::int64_t>>;

  struct JSONRequestHeader {
    // This is the RPC method.
    std::string method;

    // This is the user ID which should be sent back with the response.
    JSONUserRequestId id = std::nullopt;
  };

  struct JSONErrorResponse {
    std::string_view jsonrpc = "2.0";
    JSONUserRequestId id;
    JSONRPCError error;
  };

  struct Handler {
    // We store each type-erased handler, along with a std::function that can parse and encode the
    // JSON for each RPC. This means we pay one dynamic dispatch, and then there is custom encoding
    // assembly along with processing assembly for each handler.
    std::unique_ptr<APIHandlerBase> handler;
    APIRPCSpeed speed_class;
    std::function<void(JSONRPCParameters, JSONUserRequestId)> handle_json_request;
    ThreadSafeCounterMetric<std::uint64_t>* requests_metric;
    HistogramMetric<double>* latency_metric;
  };

  const ChainParameters chain_parameters;
  APISharedResources& shared_resources;
  APIProxy& proxy;
  UnorderedMap<std::string, std::unique_ptr<Handler>> handlers;
  UnorderedMap<const std::type_info*, Handler*> handler_type_map;
  Optional<RecordedRpcWriter> rpc_recorder;
  UnorderedSet<std::string> disabled_methods;

  // These metrics are shared across all APIDispatcher shards.
  static inline FastLock metric_locks;
  static inline UnorderedMap<std::string, std::unique_ptr<ThreadSafeCounterMetric<std::uint64_t>>>
      requests_metrics;
  static inline UnorderedMap<std::string, std::unique_ptr<ThreadSafeCounterMetric<std::uint64_t>>>
      unknown_rpc_metrics;
  static inline UnorderedMap<std::string, std::unique_ptr<HistogramMetric<double>>> latency_metrics;
  static inline UnorderedMap<
      std::string,
      UnorderedMap<std::string, std::unique_ptr<ThreadSafeCounterMetric<std::uint64_t>>>>
      rpc_error_metrics;

  template <typename HandlerType, typename... Args>
  void RegisterHandler(Args&&... args);
  template <typename HandlerType>
  void RunHandlerJSONRequest(Handler& handler, JSONRPCParameters json_rpc_parameters,
                             JSONUserRequestId user_request_id);
  void HandleNonBatchedJSONRequest(JSONRPCParameters json_rpc_parameters);
  static void
  SendJSONErrorResponse(Optional<const JSONUserRequestId&> user_request_id, JSONRPCError error,
                        const std::function<void(std::string, http::HTTPStatus)>& on_response);

// See explanation in api_dispatcher_handler_registry.cc
#define API_DISPATCHER_DEFINE_REGISTER_HANDLERS(index)                            \
  void RegisterHandlers##index(                                                   \
      const ChainParameters& chain_parameters, StorageDatabase& storage_database, \
      APISharedResources& shared_resources, crypto::PublicKeys node_public_keys);
  API_DISPATCHER_DEFINE_REGISTER_HANDLERS(0)
  API_DISPATCHER_DEFINE_REGISTER_HANDLERS(1)
  API_DISPATCHER_DEFINE_REGISTER_HANDLERS(2)
  API_DISPATCHER_DEFINE_REGISTER_HANDLERS(3)

  template <typename HandlerType>
  HandlerType& GetTypedHandler() {
    // Lookup the handler for this handler type.
    auto handler_it = handler_type_map.find(&typeid(HandlerType));

    // This must exist if we are calling this via the typed API.
    RELEASE_ASSERT(handler_it != handler_type_map.end());

    // Then cast the handler to our typed version.
    return *static_cast<HandlerType*>(handler_it->second->handler.get());
  }
};

}  // namespace somnia::api