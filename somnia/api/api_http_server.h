#pragma once

#include "api_dispatcher.h"
#include "api_sharded_dispatcher.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/transport/http_parser.h"
#include "somnia/transport/http_server.h"
#include <chrono>

namespace somnia::api {

// This is an HTTP server which sends encoded JSON requests to the APIDispatcher. HTTP 1/1 requires
// the response order to match the request order, and requests get answered asynchronously, so most
// of the complexity here is storing results so that we can answer in order.
struct APIHTTPServer {
  APIHTTPServer(const APIParameters& in_parameters, event_loop::EventLoop& event_loop,
                ServerConnectionTracker& server_connection_tracker,
                APIShardedDispatcher& in_api_dispatcher,
                APISharedResources& in_api_shared_resources)
  : parameters{in_parameters}
  , api_dispatcher{in_api_dispatcher}
  , api_shared_resources{in_api_shared_resources} {
    // Create the HTTP server.
    http_server = std::make_unique<http::Server>(event_loop, server_connection_tracker);

    // Open the auth file if one is provided.
    if (parameters.protected_rpc_auth_file) {
      protected_rpc_auth_file = std::ifstream{*parameters.protected_rpc_auth_file};
    }

    // Listen to HTTP connections.
    http_server->SetOnOpenHandler([this](http::ServerConnectionId connection_id) {
      RELEASE_ASSERT(!connections.count(connection_id));

      // Create the connection.
      ConnectionData& connection =
          connections.emplace(connection_id, ConnectionData{}).first->second;
      connection.connection_id = connection_id;
    });

    http_server->SetOnCloseHandler([this](http::ServerConnectionId connection_id) {
      api_shared_resources.Modify([&](APISharedResources::State& state) {
        state.subscriber.ConnectionClosed(connection_id.unique_id);
        state.filter_manager.ConnectionClosed(connection_id.unique_id);
        api_dispatcher.ConnectionClosed(connection_id.unique_id);
        RELEASE_ASSERT(connections.count(connection_id));
        connections.erase(connection_id);
      });
    });

    // Listen to HTTP requests.
    http_server->SetRequestHandler([this](http::ServerConnectionId http_connection_id,
                                          const http::HTTPRequest& request) {
      // Lookup the connection.
      ConnectionData& connection = connections.at(http_connection_id);

      // Allocate a request index for this request.
      std::uint64_t request_index = connection.next_request_index++;

      // Add an in-flight request.
      InFlightRequest in_flight_request;
      in_flight_request.request_index = request_index;
      in_flight_request.request_verb = request.verb;
      connection.in_flight_requests.emplace_back(in_flight_request);

      // Collect request details.
      RequestDetails request_details;
      request_details.protocol = RequestDetails::Protocol::HTTP;
      request_details.connection_id = http_connection_id.unique_id;
      request_details.request_index = request_index;

      if (parameters.log_http_requests) {
        spdlog::debug("[{}] [{}] [{}] API HTTP server received request {}",
                      request_details.GetRequestId(), VerbToString(request.verb), request.path,
                      fmt::streamed(request));
      }

      // OPTIONS requests should be responded without a response body.
      if (request.verb == http::HTTPVerb::OPTIONS) {
        OnResponse(http_connection_id, request_index, Response{"", 204});
        return;
      }

      APIDispatcher::JSONRPCParameters json_rpc_parameters;
      json_rpc_parameters.request_details = request_details;
      json_rpc_parameters.on_response = [this, http_connection_id,
                                         request_details](std::string_view encoded_response,
                                                          http::HTTPStatus http_status) {
        if (parameters.log_http_requests) {
          spdlog::debug("[{}] [{}] API HTTP server sending response {}",
                        request_details.GetRequestId(), http_status, encoded_response);
        }

        OnResponse(http_connection_id, request_details.request_index,
                   Response{std::string{encoded_response}, http_status});
      };

      if (request.headers.contains("authorization")) {
        json_rpc_parameters.is_authorised = CheckAuthorised(request.headers.at("authorization"));
      } else {
        json_rpc_parameters.is_authorised = false;
      }

      auto make_is_ready_request = [&](const std::string& method) {
        json_rpc_parameters.encoded_request =
            "{\"jsonrpc\":\"2.0\",\"method\":\"" + method + "\",\"params\":[],\"id\":0}";
      };

      if (request.verb == http::HTTPVerb::GET && request.path == "/ready") {
        // TODO: instead of hard-coding this here, we should probably just support JSON-RPC with
        // GET see https://www.jsonrpc.org/historical/json-rpc-over-http.html#get
        make_is_ready_request("somnia_isReady");
      } else if (request.verb == http::HTTPVerb::GET && request.path == "/readyWithErrorCode") {
        // TODO: instead of hard-coding this here, we should probably just support JSON-RPC with
        // GET see https://www.jsonrpc.org/historical/json-rpc-over-http.html#get
        make_is_ready_request("somnia_isReadyWithErrorCode");
      } else {
        json_rpc_parameters.encoded_request = ByteSpanToStringView(request.body);
      }

      // Execute the JSON request using the API dispatcher.
      api_dispatcher.HandleJSONRequest(std::move(json_rpc_parameters));
    });
  }

  NON_COPYABLE_OR_MOVABLE(APIHTTPServer);

  void Start(const std::string& listen_hostname, std::uint16_t port) {
    http_server->StartServer(listen_hostname, port);
  }

private:
  struct Response {
    std::string encoded_response;
    http::HTTPStatus http_status;
  };

  struct InFlightRequest {
    std::uint64_t request_index;
    http::HTTPVerb request_verb;
    Optional<Response> response;
  };

  struct ConnectionData {
    http::ServerConnectionId connection_id;
    std::uint64_t next_request_index = 0;
    std::deque<InFlightRequest> in_flight_requests;
  };

  APIParameters parameters;
  APIShardedDispatcher& api_dispatcher;
  APISharedResources& api_shared_resources;
  UnorderedMap<http::ServerConnectionId, ConnectionData> connections;
  std::unique_ptr<http::Server> http_server;
  std::ifstream protected_rpc_auth_file;

  bool CheckAuthorised(std::string auth_header) {
    if (!protected_rpc_auth_file) {
      // Node does not support protected RPCs.
      return false;
    }

    const std::string auth_scheme = "basic ";
    if (ToLowerCase(auth_header.substr(0, auth_scheme.size())) != auth_scheme) {
      // Unsupported authorization header scheme.
      return false;
    }

    std::vector<uint8_t> decoded_authorization;
    DecodeBase64Data(auth_header.substr(auth_scheme.size()), decoded_authorization);
    if (decoded_authorization.empty()) {
      // Request data was not valid base64, return to avoid unnecessarily searching the entire auth
      // file.
      return false;
    }

    std::string line;
    while (std::getline(protected_rpc_auth_file, line)) {
      if (BytesToString(decoded_authorization) == line) {
        return true;
      }
    }
    return false;
  }

  void OnResponse(http::ServerConnectionId connection_id, std::uint64_t request_index,
                  Response response) {
    // Lookup the connection.
    auto connection_it = connections.find(connection_id);
    if (connection_it == connections.end()) {
      // This connection has been closed. Drop the response.
      return;
    }
    ConnectionData& connection_data = connection_it->second;

    // This should only be called for connections with in-flight requests.
    RELEASE_ASSERT(!connection_data.in_flight_requests.empty());

    // The request indices are strictly increasing `in_flight_requests`, so given this request
    // index to know the index into `in_flight_requests`.
    RELEASE_ASSERT(request_index >= connection_data.in_flight_requests.front().request_index);
    std::size_t index = request_index - connection_data.in_flight_requests.front().request_index;
    RELEASE_ASSERT(index < connection_data.in_flight_requests.size());

    // Fill in the response.
    InFlightRequest& in_flight_request = connection_data.in_flight_requests[index];
    RELEASE_ASSERT(!in_flight_request.response);
    in_flight_request.response = std::move(response);

    // And then see if this allows us to respond to the connection.
    TryRespondToConnection(connection_data);
  }

  void TryRespondToConnection(ConnectionData& connection_data) {
    // Cache the ID in case connection_data is invalidated.
    http::ServerConnectionId connection_id = connection_data.connection_id;

    // We need to respond to the requests in order, so flush as many responses as we can.
    while (!connection_data.in_flight_requests.empty()) {
      if (!connection_data.in_flight_requests.front().response) {
        // The next request has no response yet, so we cannot send anything.
        break;
      }

      // Send the next response.
      const auto& request = connection_data.in_flight_requests.front();
      const auto& api_response = *request.response;

      http::HTTPResponse response;

      // Add CORS headers to the respond. This is purposefully made very lenient.
      // TODO: reconsider our CORS policy?
      response.headers = kCorsHeaders;

      // Add the content type.
      response.headers["Content-Type"] = "application/json";

      if (request.request_verb == http::HTTPVerb::OPTIONS) {
        // OPTIONS responses without content.
        response.status_code = static_cast<std::int64_t>(api_response.http_status) == 200
            ? 204
            : static_cast<std::int64_t>(api_response.http_status);
      } else {
        response.status_code = static_cast<std::int64_t>(api_response.http_status);
        response.body = StringViewToByteSpan(api_response.encoded_response);
      }

      http_server->SendResponse(connection_data.connection_id, response);
      if (!*connection_id.socket_is_alive) {
        // The socket got closed while we were sending the response.
        // We're done, and connection_data may be invalid.
        spdlog::warn("API HTTP server connection {} closed while sending response",
                     connection_id.unique_id);
        return;
      }
      connection_data.in_flight_requests.pop_front();
    }
  }

  static UnorderedMap<std::string, std::string> GetCorsHeaders() {
    UnorderedMap<std::string, std::string> headers;
    headers["Access-Control-Allow-Origin"] = "*";
    headers["Access-Control-Allow-Methods"] = "GET,POST,HEAD,PUT,DELETE,PATCH";
    headers["Access-Control-Allow-Headers"] = "*";
    return headers;
  }

  inline static const auto kCorsHeaders = GetCorsHeaders();
};

}  // namespace somnia::api