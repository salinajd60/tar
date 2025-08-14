#pragma once

#include "api_server_actor.h"
#include "backend_actor.h"
#include "bootstrap_actor.h"
#include "consensus_actor.h"
#include "cuthbert_actor.h"
#include "data_chain_proposer_actor.h"
#include "data_network.h"
#include "peer_data_chain_actor.h"
#include "protocol_network.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/node/peer_network_actor.h"
#include "storage_database_actor.h"
#include "transaction_sender_actor.h"

namespace somnia {

struct NodeActorManager : private ActorManager {
public:
  ProtocolNetwork protocol_network;
  DataNetwork data_network;
  StorageDatabase storage_database;

private:
  WorldState world_state;
  history::HistoryStateSubscriber history_state_subscriber;
  ExecutionTaskQueue execution_task_queue;
  mempool::Mempool mempool;

public:
  ConsensusActor consensus_actor;
  PeerDataChainActor peer_data_chain_actor;
  BackendActor backend_actor;
  PeerNetworkActor peer_network_actor;
  DataChainProposerActor data_chain_proposer_actor;
  ApiServerActor api_server_actor;
  StorageDatabaseActor storage_database_actor;
  BootstrapActor boostrap_actor;
  TransactionSenderActor transaction_sender_actor;
  CuthbertActor cuthbert_actor;

  NodeActorManager(const ChainParameters& chain_parameters,
                   const crypto::PrivateKeys& our_private_keys, EpochManager& epoch_manager);
  ~NodeActorManager();
};

}  // namespace somnia