#pragma once

#include "somnia/data_chains/data_chain_store.h"
#include "somnia/lib/common_basic.h"
#include "somnia/node/consensus_actor.h"

namespace somnia {

struct DataChainBlockReceived {
  std::vector<std::uint8_t> serialised_block;
};

struct FinishedLoadingDataChainBlocksFromEpochMessage {
  EpochNumber epoch_number;
};

using PeerDataChainActorInput =
    std::variant<DataChain::DataChainHeartbeat, DataChain::DataChainBlockRequest,
                 DataChainBlockReceived, FinishedLoadingDataChainBlocksFromEpochMessage>;

// The `PeerDataChainActor` manages all data chains on the network. It receives committed blocks
// from the consensus actor, loads the appropriate data chain data and sends them on to the
// DecodeActor.
//
// This actor is sharded by data chain owner.
struct PeerDataChainActorShard : public Actor<PeerDataChainActorInput> {
  PeerDataChainActorShard(const std::string& actor_name, NodeActorManager& node_actor_manager,
                          StorageDatabase& storage_database,
                          const ChainParameters& chain_parameters,
                          const crypto::PrivateKeys& our_private_keys, const Address& our_address,
                          const EpochManager& epoch_manager);

private:
  NodeActorManager& node_actor_manager;
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ProtocolOutgoingRouter protocol_outgoing_router;
  DataChainStore data_chain_store;
  Address our_address;

  virtual void Tick() override;
  virtual void ProcessInput(PeerDataChainActorInput&& input) override;
};

struct PeerDataChainActor : public ShardedActor<PeerDataChainActorShard> {
  PeerDataChainActor(NodeActorManager& node_actor_manager, StorageDatabase& storage_database,
                     const ChainParameters& chain_parameters,
                     const crypto::PrivateKeys& our_private_keys, const Address& our_address,
                     const EpochManager& epoch_manager);

  virtual Optional<std::size_t> GetShardIndex(const PeerDataChainActorInput& input) override;
};

}  // namespace somnia