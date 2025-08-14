#include "api_encoding_impl.h"
#include "handlers/debug_api_handlers.h"
#include "somnia/api/api_dispatcher.h"
#include "somnia/lib/json_encoding.h"

namespace somnia::api {

#define API_DISPATCHER_CREATE_METHOD_NAME_HELPER(index) RegisterHandlers##index
#define API_DISPATCHER_CREATE_METHOD_NAME(index) API_DISPATCHER_CREATE_METHOD_NAME_HELPER(index)
#define API_DISPATCHER_METHOD_NAME \
  API_DISPATCHER_CREATE_METHOD_NAME(API_DISPATCHER_HANDLER_REGISTRY_INDEX)

// The calls to `RegisterHandler` for each RPC handler are very expensive to compile, as it
// requires generation of all of the JSON serialisation and deserialisation code. To parallelise
// this compilation we split the registering of handlers over four compilation units. These
// methods are implemented in api_dispatcher_handler_registry.cc.
void APIDispatcher::API_DISPATCHER_METHOD_NAME(const ChainParameters& chain_parameters,
                                               StorageDatabase& storage_database,
                                               APISharedResources& shared_resources,
                                               crypto::PublicKeys node_public_keys) {
#if API_DISPATCHER_HANDLER_REGISTRY_INDEX == 0
  RegisterHandler<APINetVersionRPCHandler>(chain_parameters);
  RegisterHandler<APIIsReadyRPCHandler>(shared_resources);
  RegisterHandler<APIConnectToPeerRPCHandler>(shared_resources);
  RegisterHandler<APIIsReadyWithErrorCodeHandler>(shared_resources);
  RegisterHandler<APIChainIdRPCHandler>(chain_parameters);
  RegisterHandler<APISyncingRPCHandler>(shared_resources);
  RegisterHandler<APINetListeningRPCHandler>();
  RegisterHandler<APIClientVersionRPCHandler>();
  RegisterHandler<APISha3RPCHandler>();
  RegisterHandler<APIGetAccountsRPCHandler>();
  RegisterHandler<APISimulateTransactionRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIEstimateGasRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APICreateAccessListRPCHandler>(chain_parameters, shared_resources);
#elif API_DISPATCHER_HANDLER_REGISTRY_INDEX == 1
  RegisterHandler<APISubscribeRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIUnsubscribeRPCHandler>(shared_resources);
  RegisterHandler<APIGetTransactionByHashRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetTransactionByBlockHashAndIndexRPCHandler>(chain_parameters,
                                                                  shared_resources);
  RegisterHandler<APIGetTransactionByBlockNumberAndIndexRPCHandler>(
      shared_resources, GetTypedHandler<APIGetTransactionByBlockHashAndIndexRPCHandler>());
  RegisterHandler<APIGetTransactionReceiptRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APISubmitEthereumTransactionRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APISubmitBatchedTransactionRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APISubmitMerkleBatchSignatureRPCHandler>(shared_resources);
  RegisterHandler<APIByteStringBenchmarkRPCHandler>();
  RegisterHandler<APIGetBlockReceiptsRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetBalanceRPCHandler>(shared_resources);
  RegisterHandler<APIGetLogsRPCHandler>(chain_parameters, shared_resources);
#elif API_DISPATCHER_HANDLER_REGISTRY_INDEX == 2
  RegisterHandler<APIGetCodeRPCHandler>(shared_resources);
  RegisterHandler<APIGetStorageRPCHandler>(shared_resources);
  RegisterHandler<APIFeeHistoryRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGasPriceRPCHandler>(shared_resources);
  RegisterHandler<APIMaxPriorityFeePerGasRPCHandler>();
  RegisterHandler<APIGetHeaderByHashRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetHeaderByNumberRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetBlockByHashRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetBlockByNumberRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetBlockTransactionCountByHashRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIGetBlockTransactionCountByNumberRPCHandler>(chain_parameters,
                                                                 shared_resources);
  RegisterHandler<APIBlockNumberRPCHandler>(shared_resources);
#else
  RegisterHandler<APITransactionCountRPCHandler>(shared_resources);
  RegisterHandler<APINewFilterRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APINewBlockFilterRPCHandler>(shared_resources);
  RegisterHandler<APINewPendingTransactionRPCHandler>(shared_resources);
  RegisterHandler<APIUninstallFilterRPCHandler>(shared_resources);
  RegisterHandler<APIGetFilterChangesRPCHandler>(shared_resources);
  RegisterHandler<APIGetFilterLogsRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APICreateTransactionLogRPCHandler>(shared_resources);
  RegisterHandler<APIDebugTraceTransactionRPCHandler>(chain_parameters, storage_database,
                                                      shared_resources);
  RegisterHandler<APIDebugTraceCallRPCHandler>(chain_parameters, shared_resources);
  RegisterHandler<APIDebugTraceBlockByHashRPCHandler>(
      chain_parameters, storage_database, shared_resources,
      GetTypedHandler<APIDebugTraceTransactionRPCHandler>());
  RegisterHandler<APIDebugTraceBlockByNumberRPCHandler>(
      shared_resources, GetTypedHandler<APIDebugTraceBlockByHashRPCHandler>());
  RegisterHandler<APINodePublicKeys>(node_public_keys);
  RegisterHandler<APIDumpMemoryRPCHandler>();
  RegisterHandler<APIGetSomniaBlockByHashRPCHandler>(shared_resources);
  RegisterHandler<APIGetSomniaBlockByNumberRPCHandler>(shared_resources);
  RegisterHandler<APIGetStatisticsRPCHandler>(shared_resources);
#endif
}

template <typename HandlerType, typename... Args>
void APIDispatcher::RegisterHandler(Args&&... args) {
  // Create the handler.
  RELEASE_ASSERT(!handlers.count(HandlerType::kMethodName));

  Handler& handler =
      *handlers.emplace(HandlerType::kMethodName, std::make_unique<Handler>()).first->second;

  handler.handler = std::make_unique<HandlerType>(std::forward<Args>(args)...);
  handler.speed_class = HandlerType::kSpeedClass;

  // Converting to lower case to ensure case insensitivity.
  if (disabled_methods.contains(ToLowerCase(std::string(HandlerType::kMethodName)))) {
    handler.handle_json_request = [](JSONRPCParameters json_rpc_parameters,
                                     JSONUserRequestId user_request_id) {
      SendJSONErrorResponse(user_request_id, JSONRPCError::MethodNotSupported(),
                            json_rpc_parameters.on_response);
    };
  } else {
    handler.handle_json_request = [this,
                                   handler_ptr = &handler](JSONRPCParameters json_rpc_parameters,
                                                           JSONUserRequestId user_request_id) {
      // And then create the type erased function which will send and receive a JSON request.
      RunHandlerJSONRequest<HandlerType>(*handler_ptr, std::move(json_rpc_parameters),
                                         std::move(user_request_id));
    };
  }

  // Create the metrics.
  {
    std::lock_guard guard{metric_locks};
    std::string handler_method(HandlerType::kMethodName);
    if (!requests_metrics.count(handler_method)) {
      requests_metrics.emplace(handler_method,
                               std::make_unique<ThreadSafeCounterMetric<std::uint64_t>>(
                                   "api_requests", MetricLabels{{"rpc", handler_method}}));
    }
    handler.requests_metric = requests_metrics.at(handler_method).get();
    if (!latency_metrics.count(handler_method)) {
      static const std::vector<double> kLatencyBucketsMicros{
          1'000, 10'000, 100'000, 500'000, 1000'000, 2'000'000, 5'000'000, 30'000'000};
      latency_metrics.emplace(
          handler_method,
          std::make_unique<HistogramMetric<double>>(
              "api_latency", MetricLabels{{"rpc", handler_method}}, kLatencyBucketsMicros));
    }
    handler.latency_metric = latency_metrics.at(handler_method).get();
  }

  // Add an entry into the handler type map, so we can lookup a handler given its type.
  handler_type_map.emplace(&typeid(HandlerType), &handler);
}

template <typename HandlerType>
void APIDispatcher::RunHandlerJSONRequest(Handler& handler, JSONRPCParameters json_rpc_parameters,
                                          JSONUserRequestId user_request_id) {
  // Pull out the parameters with a partial JSON read.
  struct RequestParameters {
    typename HandlerType::Request params;
  };

  RequestParameters request_parameters;
  if (!json::TryDeserialiseJSON(json_rpc_parameters.encoded_request, request_parameters)) {
    // These request parameters are invalid.
    spdlog::warn("Received invalid API request: {}", json_rpc_parameters.encoded_request);
    SendJSONErrorResponse(user_request_id, JSONRPCError::InvalidParams(),
                          json_rpc_parameters.on_response);
    return;
  }

  auto start_time = MonotonicClock::now();

  // Create the callback for the typed handler response.
  auto on_handler_response = [this, request_details = json_rpc_parameters.request_details,
                              request_json = json_rpc_parameters.encoded_request,
                              user_request_id = std::move(user_request_id),
                              on_response_callback = std::move(json_rpc_parameters.on_response),
                              start_time = std::move(start_time),
                              latency_metric = handler.latency_metric](
                                 RPCResult<typename HandlerType::Response> response) {
    // Observe the RPC latency for this RPC.
    MonotonicClock::duration duration = MonotonicClock::now() - start_time;
    double duration_micros = static_cast<double>(
        std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
    latency_metric->Observe(duration_micros);
    if (duration > chain_parameters.local_parameters.api_parameters.api_long_request_duration) {
      spdlog::warn("[{}] API request has long response time {}ms. Request: {}",
                   request_details.GetRequestId(), DurationToUnixMillis(duration), request_json);
    }

    if (!response) {
      // The API request failed. Send the error.
      SendJSONErrorResponse(user_request_id, JSONRPCError::FromRPCError(response.error()),
                            on_response_callback);

      // And increment the handler's error metric for this error message.
      std::lock_guard guard{metric_locks};
      std::string error_message(response.error().error);
      auto& handler_metrics = rpc_error_metrics[std::string(HandlerType::kMethodName)];
      if (!handler_metrics.count(error_message)) {
        handler_metrics.emplace(error_message,
                                std::make_unique<ThreadSafeCounterMetric<std::uint64_t>>(
                                    "api_errors",
                                    MetricLabels{{"rpc", std::string(HandlerType::kMethodName)},
                                                 {"error", error_message}}));
      }
      handler_metrics.at(error_message)->Increment();
      return;
    }

    // Otherwise return with the result.
    struct JSONResponse {
      std::string_view jsonrpc = "2.0";
      JSONUserRequestId id;
      typename HandlerType::Response result;
    };

    JSONResponse json_response;
    json_response.id = std::move(user_request_id);
    json_response.result = std::move(*response);
    std::string serialised_json;
    json::SerialiseJSON(json_response, serialised_json);
    on_response_callback(std::move(serialised_json), 200);
  };

  if constexpr (HandlerType::kRequiresNodeReady) {
    if (!shared_resources.NodeIsReady()) {
      on_handler_response(RPCError{"node not ready", std::nullopt, kJSONRPCInternalError});
      return;
    }
  }

  if (HandlerType::kProtected && !json_rpc_parameters.is_authorised) {
    on_handler_response(RPCError{"unauthorized"});
    return;
  }

  HandlerType& typed_handler = static_cast<HandlerType&>(*handler.handler);
  if constexpr (HandlerType::kHasEvents) {
    // This is an RPC with events.
    if (!json_rpc_parameters.on_subscriber_event) {
      // This RPC has events, but the caller has chosen not to support events (e.g. the
      // APIHTTPServer). Fail the RPC.
      on_handler_response(RPCError("events_not_supported"));
      return;
    }

    // This handler has events, beyond just the request and response. Call the handler with an
    // on event callback, which converts the event type to a serialised JSON and calls the
    // on_event callback.
    typed_handler.HandleRequest(
        json_rpc_parameters.request_details, std::move(request_parameters.params),
        std::move(on_handler_response),
        [on_event_callback = std::move(json_rpc_parameters.on_subscriber_event)](
            typename HandlerType::Event event) {
          // Serialise the event.
          struct JSONEvent {
            std::string_view jsonrpc = "2.0";
            std::string_view method = HandlerType::kEventMethodName;
            typename HandlerType::Event params;
          };

          JSONEvent json_event;
          json_event.params = std::move(event);
          std::string serialised_json;
          json::SerialiseJSON(json_event, serialised_json);
          on_event_callback(std::move(serialised_json));
        });
  } else {
    // Otherwise run the non-events handler.
    typed_handler.HandleRequest(
        json_rpc_parameters.request_details, std::move(request_parameters.params),
        [this, on_handler_response = std::move(on_handler_response),
         request_json = json_rpc_parameters.encoded_request](
            RPCResult<typename HandlerType::Response> response) {
          if (proxy.ProxyIsEnabled() && HandlerType::LocalResponseShouldGetProxied(response)) {
            // This RPC responded with a response that should be proxied. Decode the request again
            // (which must succeed as we have already decoded the request to serve this RPC), and
            // then proxy the request.
            RequestParameters request_parameters;
            json::DeserialiseJSONChecked(request_json, request_parameters);
            proxy.ProxyRequest<HandlerType>(request_parameters.params,
                                            std::move(on_handler_response));
          } else {
            // Otherwise run the handler locally.
            on_handler_response(std::move(response));
          }
        });
  }
}

}  // namespace somnia::api