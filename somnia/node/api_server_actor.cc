#include "somnia/node/api_server_actor.h"

#include "node_actor_manager.h"

namespace somnia {

ApiServerActor::ApiServerActor(NodeActorManager& node_actor_manager,
                               const ChainParameters& chain_parameters,
                               StorageDatabase& storage_database,
                               history::HistoryStateSubscriber& history_state_subscriber,
                               ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
                               const SharedWorldState& shared_world_state,
                               crypto::PublicKeys node_public_keys)
: Actor("api_server", 0)
, chain_parameters{chain_parameters}
, node_actor_manager{node_actor_manager}
, api_server{event_loop,           chain_parameters, storage_database,   history_state_subscriber,
             execution_task_queue, mempool,          shared_world_state, *this,
             node_public_keys} {
  if (!chain_parameters.local_parameters.delay_api_start_until_ready) {
    // Start the API server immediately.
    api_server.Start(chain_parameters.local_parameters.api_http_port,
                     chain_parameters.local_parameters.api_websocket_port);
    has_started_api = true;
  }
}

void ApiServerActor::ProcessInput(SetNodeIsReadyMessage&& message) {
  node_is_ready = message.is_ready;

  if (message.is_ready && !has_started_api) {
    // The node is now ready, and we haven't started the API yet. Start it now.
    api_server.Start(chain_parameters.local_parameters.api_http_port,
                     chain_parameters.local_parameters.api_websocket_port);
    has_started_api = true;
  }
}

bool ApiServerActor::NodeIsReady() {
  return node_is_ready;
}

void ApiServerActor::ConnectToPeer(const Address& address, const std::string& hostname,
                                   std::uint16_t protocol_port, std::uint16_t data_port) {
  node_actor_manager.peer_network_actor.BlockingSend(
      ExplicitConnectToPeerMessage{address, hostname, protocol_port, data_port});
}

}  // namespace somnia