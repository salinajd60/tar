#pragma once

#include "somnia/api/api_host_interface.h"
#include "somnia/event_loop/event_loop.h"
#include "somnia/execution/execution_task_queue.h"
#include "somnia/history/historical_state_executor.h"
#include "somnia/history/history_reader.h"
#include "somnia/history/state_subscriber.h"
#include "somnia/mempool/mempool.h"
#include "somnia/parameters/parameters.h"

namespace somnia::api {

// This is the outer class, which runs an HTTP and WS server, owns the APIDispatcher, etc.
struct APIServer {
  APIServer(event_loop::EventLoop& event_loop, const ChainParameters& chain_parameters,
            StorageDatabase& storage_database,
            history::HistoryStateSubscriber& history_state_subscriber,
            ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
            const SharedWorldState& shared_world_state, struct APIHostInterface& host_interface,
            crypto::PublicKeys node_public_keys);
  ~APIServer();

  NON_COPYABLE_OR_MOVABLE(APIServer);

  void Start(std::uint16_t http_port, std::uint16_t websocket_port);

private:
  ChainParameters chain_parameters;
  event_loop::EventLoop& event_loop;
  ServerConnectionTracker server_connection_tracker;
  history::HistoryReader history_reader;
  history::HistoricalStateExecutor historical_state_executor;
  std::unique_ptr<struct APISubscriber> subscriber;
  std::unique_ptr<struct APIFilterManager> filter_manager;
  std::unique_ptr<struct APISharedResources> shared_resources;
  std::unique_ptr<struct APIProxy> proxy;
  std::unique_ptr<struct APIShardedDispatcher> api_sharded_dispatcher;
  std::unique_ptr<struct APIHTTPServer> http_server;
  std::unique_ptr<struct APIWebsocketServer> websocket_server;

  void Tick();
};

}  // namespace somnia::api