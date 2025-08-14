#include "somnia/api/api_dispatcher.h"
#include "api_encoding_impl.h"
#include "handlers/debug_api_handlers.h"
#include "somnia/api/api_rpc_recorder.h"
#include "somnia/api/handlers/somnia_api_handlers.h"
#include "somnia/lib/common.h"
#include "somnia/lib/json_encoding.h"

namespace somnia::api {

inline ThreadSafeCounterMetric<std::uint64_t> kTooManyRequestResponses{
    "api_too_many_requests_responses"};

APIDispatcher::APIDispatcher(const ChainParameters& chain_parameters,
                             StorageDatabase& storage_database,
                             APISharedResources& shared_resources,
                             crypto::PublicKeys node_public_keys, APIProxy& proxy)
: chain_parameters{chain_parameters}, shared_resources{shared_resources}, proxy{proxy} {
  auto disabled_methods_parameter =
      chain_parameters.local_parameters.api_parameters.disabled_rpc_methods;
  if (disabled_methods_parameter.has_value()) {
    for (auto& element : SplitString(disabled_methods_parameter.value(), ',')) {
      disabled_methods.emplace(ToLowerCase(std::string(TrimString(element))));
    }
  }

  // Register the handlers.
  RegisterHandlers0(chain_parameters, storage_database, shared_resources, node_public_keys);
  RegisterHandlers1(chain_parameters, storage_database, shared_resources, node_public_keys);
  RegisterHandlers2(chain_parameters, storage_database, shared_resources, node_public_keys);
  RegisterHandlers3(chain_parameters, storage_database, shared_resources, node_public_keys);

  // Then initialise a RPC recorder if it is enabled.
  if (chain_parameters.local_parameters.api_parameters.record_rpc_requests) {
    // Ensure that the output directory exists.
    CreateDirectoryIfNotExists(
        chain_parameters.local_parameters.api_parameters.rpc_recorder_output_directory);

    // And generate a random file name to output the RPCs handled by this dispatcher.
    std::vector<std::uint8_t> random_file_suffix(8);
    GenerateRandomBytes(random_file_suffix);
    std::string output_file =
        chain_parameters.local_parameters.api_parameters.rpc_recorder_output_directory +
        fmt::format("/somnia_rpc_recording_{}.bin", BytesToHex(random_file_suffix));

    rpc_recorder = RecordedRpcWriter{output_file};
  }
}

APIRPCSpeed APIDispatcher::GetSpeedClass(const std::string& request_json) const {
  // We need to determine the speed class of this RPC. It could be a batch or a single request.
  // First try and parse out just the request headers as a batch.
  static thread_local std::vector<JSONRequestHeader> batch_headers;
  batch_headers.clear();
  if (!json::TryDeserialiseJSON(request_json, batch_headers)) {
    // This was not a JSON array. Interpret the request as a single JSON request header instead.
    batch_headers.emplace_back();
    if (!json::TryDeserialiseJSON(request_json, batch_headers.back())) {
      // This is also not a single request. Return that it is a fast request as it will be failed.
      return APIRPCSpeed::FAST;
    }
  }

  // Then find the slowest of all speed classes in the included RPCs.
  APIRPCSpeed slowest_speed_class = APIRPCSpeed::FAST;
  for (const auto& request : batch_headers) {
    auto handler_it = handlers.find(request.method);
    if (handler_it == handlers.end()) {
      // This is an unknown handler, so is fast to process.
      continue;
    }

    slowest_speed_class = std::max(slowest_speed_class, handler_it->second->speed_class);
  }

  return slowest_speed_class;
}

void APIDispatcher::HandleJSONRequest(JSONRPCParameters json_rpc_parameters) {
  // Each request may be a single RPC request, or a batch of RPC requests. We first try and parse
  // the JSON an array of arbitrary raw JSON strings, to see if it is a batch.
  static thread_local std::vector<json::RawJsonStringView> encoded_requests;
  encoded_requests.clear();
  if (!json::TryDeserialiseJSON(json_rpc_parameters.encoded_request, encoded_requests)) {
    // This was not a JSON array. Interpret the request as a single JSON request instead.
    HandleNonBatchedJSONRequest(std::move(json_rpc_parameters));
    return;
  }

  if (encoded_requests.empty()) {
    // Respond to empty array request.
    SendJSONErrorResponse(std::nullopt, JSONRPCError::InvalidRequest(),
                          json_rpc_parameters.on_response);
    return;
  }

  // This is a batch containing multiple requests. We must respond with all request responses, so
  // we need to wait until they all complete.
  struct InFlightRequestBatch {
    std::vector<json::RawJsonString> encoded_responses;
    std::size_t num_received_responses = 0;
    std::function<void(std::string, http::HTTPStatus)> on_response;
  };
  std::shared_ptr<InFlightRequestBatch> in_flight_request_batch =
      std::make_shared<InFlightRequestBatch>();
  in_flight_request_batch->on_response = std::move(json_rpc_parameters.on_response);
  in_flight_request_batch->encoded_responses.resize(encoded_requests.size());

  // Then asynchronously fire off each request.
  for (std::size_t request_index = 0; request_index < encoded_requests.size(); request_index++) {
    // Update the encoded request to the request JSON.
    JSONRPCParameters request_parameters = json_rpc_parameters;
    request_parameters.encoded_request = encoded_requests[request_index].string;

    // And update the response callback to add to our in-flight batch.
    request_parameters.on_response = [request_index,
                                      in_flight_request_batch](std::string encoded_response,
                                                               http::HTTPStatus http_status) {
      // Store the encoded response for this request.
      DEBUG_ASSERT(in_flight_request_batch->encoded_responses[request_index].string.size() == 0);
      in_flight_request_batch->encoded_responses[request_index] = std::move(encoded_response);

      // Then count that we have this response.
      in_flight_request_batch->num_received_responses++;

      if (in_flight_request_batch->num_received_responses ==
          in_flight_request_batch->encoded_responses.size()) {
        // This was the final response. We are now ready to encode the full response.
        std::string serialised_batch_response;
        json::SerialiseJSON(in_flight_request_batch->encoded_responses, serialised_batch_response);

        // And forward this to the response callback. JSON-RPC over HTTP doesn't specify status code
        // to use for batches, so we always return 200 for batches.
        in_flight_request_batch->on_response(std::move(serialised_batch_response), 200);
      }
    };

    // Then call as a non batched request.
    HandleNonBatchedJSONRequest(std::move(request_parameters));
  }
}

void APIDispatcher::RespondWithTooManyRequests(JSONRPCParameters json_rpc_parameters) {
  // If there are too many requests to process, we want to respond with an appropriate error.
  // However the request may be a batched request, in which case we need to encode that response for
  // all RPCs in the batch (to remain conformant).
  //
  // First try and parse the request as a single request.
  JSONRequestHeader single_request;
  if (json::TryDeserialiseJSON(json_rpc_parameters.encoded_request, single_request)) {
    // This was a single request. Return a single error response.
    kTooManyRequestResponses.Increment();
    SendJSONErrorResponse(single_request.id, JSONRPCError::TooManyRequests(),
                          json_rpc_parameters.on_response);
    return;
  }

  // This was not a single request. Try and decode as a batch of requests.
  static thread_local std::vector<JSONRequestHeader> batch_headers;
  batch_headers.clear();
  if (json::TryDeserialiseJSON(json_rpc_parameters.encoded_request, batch_headers)) {
    // This was a batch request. Return a batch response.
    static thread_local std::vector<JSONErrorResponse> responses;
    responses.clear();
    for (const auto& request : batch_headers) {
      JSONErrorResponse& response = responses.emplace_back();
      response.id = request.id;
      response.error = JSONRPCError::TooManyRequests();
    }
    std::string error_json;
    json::SerialiseJSON(responses, error_json);
    kTooManyRequestResponses.Increment(responses.size());
    json_rpc_parameters.on_response(std::move(error_json),
                                    JSONRPCError::TooManyRequests().GetHttpStatus());
    return;
  }

  // This is an invalid request.
  SendJSONErrorResponse(std::nullopt, JSONRPCError::InvalidRequest(),
                        json_rpc_parameters.on_response);
}

void APIDispatcher::HandleNonBatchedJSONRequest(JSONRPCParameters json_rpc_parameters) {
  // We first pull out the request header from the JSON.
  JSONRequestHeader request_header;
  if (!json::TryDeserialiseJSON(json_rpc_parameters.encoded_request, request_header)) {
    // This was an invalid request.
    SendJSONErrorResponse(std::nullopt, JSONRPCError::InvalidRequest(),
                          json_rpc_parameters.on_response);
    return;
  }

  if (rpc_recorder) {
    // Record this request.
    RecordedRpcView recorded_request;
    recorded_request.method = request_header.method;
    recorded_request.request_details = json_rpc_parameters.request_details;
    recorded_request.request_timestamp = TimePointToUnixMillis(RealClock::now());
    recorded_request.json_encoded_request = json_rpc_parameters.encoded_request;

    rpc_recorder->RecordRequest(recorded_request);
  }

  // Then lookup the RPC handler for this method.
  auto handler_it = handlers.find(request_header.method);
  if (handler_it == handlers.end()) {
    // We do not have a handler for this method.
    spdlog::warn("Unknown RPC {}", request_header.method);
    SendJSONErrorResponse(request_header.id, JSONRPCError::MethodNotFound(),
                          json_rpc_parameters.on_response);

    // And count this as an unknown RPC metric.
    std::lock_guard guard{metric_locks};
    if (!unknown_rpc_metrics.count(request_header.method)) {
      unknown_rpc_metrics.emplace(
          request_header.method,
          std::make_unique<ThreadSafeCounterMetric<std::uint64_t>>(
              "api_unknown_requests", MetricLabels{{"rpc", request_header.method}}));
    }
    unknown_rpc_metrics.at(request_header.method)->Increment();
    return;
  }

  // Then count the request in the handler metrics.
  handler_it->second->requests_metric->Increment();

  // And call the type-erased JSON handler function for this handler.
  handler_it->second->handle_json_request(std::move(json_rpc_parameters),
                                          std::move(request_header.id));
}

void APIDispatcher::SendJSONErrorResponse(
    Optional<const JSONUserRequestId&> user_request_id, JSONRPCError error,
    const std::function<void(std::string, http::HTTPStatus)>& on_response) {
  JSONErrorResponse response;
  response.id = user_request_id ? *user_request_id : "unknown";
  response.error = error;
  std::string error_json;
  json::SerialiseJSON(response, error_json);
  on_response(std::move(error_json), error.GetHttpStatus());
}

}  // namespace somnia::api