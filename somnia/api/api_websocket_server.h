#pragma once

#include "api_dispatcher.h"
#include "somnia/api/api_sharded_dispatcher.h"
#include "somnia/api/api_shared_resources.h"
#include "somnia/transport/http_server.h"

namespace somnia::api {

// This runs a websocket server which forwards JSON requests to the APIDispatcher, and also supports
// any RPCs that require pushed events (such as eth_subscribe).
struct APIWebsocketServer {
  APIWebsocketServer(const APIParameters& in_parameters, event_loop::EventLoop& event_loop,
                     ServerConnectionTracker& server_connection_tracker,
                     APIShardedDispatcher& in_api_dispatcher,
                     APISharedResources& in_api_shared_resources)
  : parameters{in_parameters}
  , api_dispatcher{in_api_dispatcher}
  , api_shared_resources{in_api_shared_resources} {
    // Create the websocket server.
    websocket_server = std::make_unique<ws::Server>(event_loop, server_connection_tracker);

    // The API sends JSON over websocket, so we want to send TEXT frames.
    websocket_server->EnableTextFrames(true);

    // Listen to connections opening, so we can allocate a request index
    websocket_server->SetOnOpenHandler([this](ws::ServerConnectionId connection_id) {
      RELEASE_ASSERT(!connections.count(connection_id));

      // Create the connection.
      ConnectionData& connection =
          connections.emplace(connection_id, ConnectionData{}).first->second;
      connection.connection_id = connection_id;
    });

    // Listen to websocket messages.
    websocket_server->SetMessageHandler([this](ws::ServerConnectionId ws_connection_id,
                                               ByteSpanConst message) {
      // Lookup the connection.
      ConnectionData& connection = connections.at(ws_connection_id);

      // Collect request details, including allocating a request index.
      RequestDetails request_details;
      request_details.protocol = RequestDetails::Protocol::WS;
      request_details.connection_id = ws_connection_id.unique_id;
      request_details.request_index = connection.next_request_index++;

      if (parameters.log_websocket_requests) {
        spdlog::debug("API WebSocket server received request {}: {}",
                      request_details.GetRequestId(), ByteSpanToStringView(message));
      }

      // Handle each message as an encoded JSON request.
      APIDispatcher::JSONRPCParameters json_rpc_parameters;
      json_rpc_parameters.encoded_request = ByteSpanToStringView(message);
      json_rpc_parameters.request_details = std::move(request_details);
      json_rpc_parameters.on_response = [this, request_details, ws_connection_id](
                                            std::string_view encoded_response, http::HTTPStatus) {
        // Respond. If the connection has since closed, this message will be dropped.
        websocket_server->SendMessage(ws_connection_id, StringViewToByteSpan(encoded_response));

        if (parameters.log_websocket_requests) {
          spdlog::debug("API WebSocket server sending response for {}: {}",
                        request_details.GetRequestId(), encoded_response);
        }
      };
      json_rpc_parameters.on_subscriber_event = [this,
                                                 ws_connection_id](std::string_view encoded_event) {
        // This RPC is emitting an event. Send it to the connection. If the connection has since
        // closed, this message will be dropped.
        websocket_server->SendMessage(ws_connection_id, StringViewToByteSpan(encoded_event));

        if (parameters.log_websocket_requests) {
          spdlog::debug("API WebSocket server sending event: {}", encoded_event);
        }
      };
      api_dispatcher.HandleJSONRequest(std::move(json_rpc_parameters));
    });

    // Listen to connections closing, so we can clean up their subscriptions.
    websocket_server->SetOnCloseHandler([this](ws::ServerConnectionId connection_id) {
      api_shared_resources.Modify([&](APISharedResources::State& state) {
        state.subscriber.ConnectionClosed(connection_id.unique_id);
        state.filter_manager.ConnectionClosed(connection_id.unique_id);
        api_dispatcher.ConnectionClosed(connection_id.unique_id);
        RELEASE_ASSERT(connections.count(connection_id));
        connections.erase(connection_id);
      });
    });
  }

  NON_COPYABLE_OR_MOVABLE(APIWebsocketServer);

  void Start(const std::string& listen_hostname, std::uint16_t port) {
    websocket_server->StartServer(listen_hostname, port);
  }

private:
  struct ConnectionData {
    ws::ServerConnectionId connection_id;
    std::uint64_t next_request_index = 0;
  };

  APIParameters parameters;
  APIShardedDispatcher& api_dispatcher;
  APISharedResources& api_shared_resources;
  UnorderedMap<ws::ServerConnectionId, ConnectionData> connections;
  std::unique_ptr<ws::Server> websocket_server;
};

}  // namespace somnia::api