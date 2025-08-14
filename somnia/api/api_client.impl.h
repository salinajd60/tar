#pragma once

#include "somnia/api/api_client.h"

namespace somnia {

namespace api {

template <typename HandlerType>
void APIClient::AddEventHandler(std::function<void(typename HandlerType::Event)> on_event) {
  non_subscription_event_handlers[HandlerType::kEventMethodName].emplace_back(
      [on_event = std::move(on_event)](std::string_view event_params) {
        // Parse the event parameters into the handlers event type.
        typename HandlerType::Event event;
        if (!json::TryDeserialiseJSON(event_params, event)) {
          spdlog::warn("Received invalid event parameters for event method {}: {}",
                       HandlerType::kEventMethodName, event_params);
          return;
        }

        // Then fire the callback.
        on_event(event);
      });
}

template <typename HandlerType>
void APIClient::RunRequest(
    typename HandlerType::Request rpc_request,
    std::function<void(RPCResult<typename HandlerType::Response>)> on_response) {
  RunRequest(HandlerType::kMethodName, std::move(rpc_request), std::move(on_response));
}

template <typename ParamsType, typename ResultType>
void APIClient::RunRequest(std::string_view method, ParamsType params,
                           std::function<void(RPCResult<ResultType>)> on_response) {
  // Create an in flight request to keep track of this request.
  std::uint64_t request_id = next_request_id++;
  InFlightRequest& in_flight_request = in_flight_requests[request_id];

  // Serialise the request into JSON.
  struct JSONRequest {
    std::string_view jsonrpc = "2.0";
    std::string_view method;
    std::uint64_t id;
    ParamsType params;
  };
  JSONRequest request;
  request.method = method;
  request.id = request_id;
  request.params = std::move(params);
  json::SerialiseJSON(request, in_flight_request.encoded_request);

  // Register a response callback for this request ID.
  in_flight_request.on_response_callback =
      [on_response = std::move(on_response), method = std::string{method}](
          std::string_view encoded_request, RPCResult<std::string_view> response_result) {
        if (!response_result) {
          spdlog::debug("API client failed request {} with {}", encoded_request,
                        response_result.error());
          on_response(response_result.error());
          return;
        }

        std::string_view encoded_response = *response_result;

        // First try and decode the response as an error. This is because the error field is
        // required so this will safely determine if the RPC had an error.
        struct JSONResponseError {
          JSONRPCError error;
        };
        JSONResponseError error_response;
        if (json::TryDeserialiseJSON(encoded_response, error_response)) {
          // Successfully decoded an error, pass this on.
          on_response(error_response.error.ToRPCError());
          return;
        }

        // Decoding as an error failed, decode the JSON response.
        struct JSONResponseOk {
          ResultType result;
        };
        JSONResponseOk response;
        if (json::TryDeserialiseJSON(encoded_response, response)) {
          // Successfully decoded response, pass this on.
          on_response(std::move(response.result));
          return;
        }

        // Couldn't get a valid result or error, so this response is invalid.
        spdlog::warn("API client received invalid response for {}: {}", method, encoded_response);
        on_response(RPCError("invalid_response"));
      };

  // Record the start time.
  in_flight_request.start_time = MonotonicClock::now();

  // And send this request down the websocket client.
  websocket_client.SendMessage(StringViewToByteSpan(in_flight_request.encoded_request));
}

template <typename HandlerType>
RPCResult<typename HandlerType::Response>
APIClient::BlockingRunRequest(typename HandlerType::Request rpc_request) {
  spdlog::debug("> {} {}", HandlerType::kMethodName, json::SerialiseJSON(rpc_request));
  // Run the event loop until we have a response.
  Optional<RPCResult<typename HandlerType::Response>> response;
  RunRequest<HandlerType>(rpc_request, [&](auto result) { response = result; });
  event_loop.BlockingRunEventLoopUntilTrue([&] { return response.has_value(); });

  if (!response) {
    return RPCError{"timeout"};
  }
  spdlog::debug("< {}: {}", HandlerType::kMethodName, json::SerialiseJSON(*response));
  return *response;
}

}  // namespace api

}  // namespace somnia