#include "api_server.h"
#include "api_http_server.h"
#include "api_proxy.h"
#include "api_sharded_dispatcher.h"
#include "api_websocket_server.h"

namespace somnia::api {

APIServer::APIServer(event_loop::EventLoop& event_loop, const ChainParameters& chain_parameters,
                     StorageDatabase& storage_database,
                     history::HistoryStateSubscriber& history_state_subscriber,
                     ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
                     const SharedWorldState& shared_world_state, APIHostInterface& host_interface,
                     crypto::PublicKeys node_public_keys)
: chain_parameters{chain_parameters}
, event_loop{event_loop}
, server_connection_tracker{chain_parameters.local_parameters.api_parameters
                                .api_connection_tracker_parameters}
, history_reader{chain_parameters, storage_database}
, historical_state_executor{chain_parameters, history_reader, storage_database,
                            shared_world_state} {
  // Create the components.
  subscriber = std::make_unique<APISubscriber>(history_state_subscriber);
  filter_manager = std::make_unique<APIFilterManager>(chain_parameters, *subscriber);
  shared_resources = std::make_unique<APISharedResources>(
      chain_parameters, host_interface, history_state_subscriber, execution_task_queue, *subscriber,
      *filter_manager, mempool, history_reader, historical_state_executor, shared_world_state);
  proxy = std::make_unique<APIProxy>(chain_parameters.local_parameters.api_parameters);
  api_sharded_dispatcher = std::make_unique<APIShardedDispatcher>(
      chain_parameters, storage_database, execution_task_queue, *shared_resources, node_public_keys,
      *proxy);
  http_server = std::make_unique<APIHTTPServer>(chain_parameters.local_parameters.api_parameters,
                                                event_loop, server_connection_tracker,
                                                *api_sharded_dispatcher, *shared_resources);
  websocket_server = std::make_unique<APIWebsocketServer>(
      chain_parameters.local_parameters.api_parameters, event_loop, server_connection_tracker,
      *api_sharded_dispatcher, *shared_resources);

  // Create the tick timer.
  event_loop.SetRepeatedTimer(std::chrono::milliseconds(1), [this]() { Tick(); });
}

APIServer::~APIServer() = default;

void APIServer::Start(std::uint16_t http_port, std::uint16_t websocket_port) {
  spdlog::info("Starting APIServer with HTTP port {} and websocket port {}", http_port,
               websocket_port);

  // Start the HTTP server.
  http_server->Start(chain_parameters.local_parameters.api_listen_address, http_port);

  // Start the websocket server.
  websocket_server->Start(chain_parameters.local_parameters.api_listen_address, websocket_port);
}

void APIServer::Tick() {
  shared_resources->Modify([](APISharedResources::State& state) {
    // Tick the subscriber.
    state.subscriber.Tick();

    // Tick the filter manager.
    state.filter_manager.Tick();
  });

  // Tick the sharded dispatcher.
  api_sharded_dispatcher->Tick();

  // Update the server connection metrics.
  server_connection_tracker.UpdateMetrics();
}

}  // namespace somnia::api