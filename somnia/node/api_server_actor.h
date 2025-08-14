#pragma once

#include "somnia/api/api_server.h"
#include "somnia/execution/execution_task_queue.h"
#include "somnia/mempool/mempool.h"
#include "somnia/node/consensus_actor.h"

namespace somnia {

struct SetNodeIsReadyMessage {
  bool is_ready;
};

// The `ApiServerActor` runs the api::APIServer for this node.
struct ApiServerActor : public Actor<SetNodeIsReadyMessage>, public api::APIHostInterface {
  ApiServerActor(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
                 StorageDatabase& storage_database,
                 history::HistoryStateSubscriber& history_state_subscriber,
                 ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
                 const SharedWorldState& shared_world_state, crypto::PublicKeys node_public_keys);

private:
  ChainParameters chain_parameters;
  NodeActorManager& node_actor_manager;
  api::APIServer api_server;
  bool has_started_api = false;
  std::atomic_bool node_is_ready = false;

  virtual void ProcessInput(SetNodeIsReadyMessage&& message) override;
  virtual bool NodeIsReady() override;
  virtual void ConnectToPeer(const Address& address, const std::string& hostname,
                             std::uint16_t protocol_port, std::uint16_t data_port) override;
};

}  // namespace somnia