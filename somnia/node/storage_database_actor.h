#pragma once

#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/data_chains/data_chain_store.h"
#include "somnia/node/consensus_actor.h"

namespace somnia {

struct StorageDatabaseEpochFinishedMessage {
  EpochNumber epoch_number;
  Hash final_ledger_block_hash;
};

using StorageDatabaseActorInput = std::variant<StorageDatabaseEpochFinishedMessage>;

struct StorageDatabaseActor : Actor<StorageDatabaseActorInput>,
                              StorageDatabaseProtocolSharingMessageSender {
  StorageDatabaseActor(NodeActorManager& node_actor_manager,
                       const ChainParameters& chain_parameters, const Address& our_address,
                       StorageDatabase& storage_database);

private:
  StorageDatabase& storage_database;
  std::vector<std::unique_ptr<StorageDatabaseValidator>> protocol_validators;

  virtual void Tick() override;
  virtual void ProcessInput(StorageDatabaseActorInput&& input) override;
  virtual void SendMessageToPeer(ProtocolOutgoingRouter& protocol_outgoing_router,
                                 const Address& peer,
                                 const StorageDatabaseProtocolSharingMessage& message) override;
  virtual void SendMessageToPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                                  const std::vector<Address>& peers,
                                  const StorageDatabaseProtocolSharingMessage& message) override;
  virtual void
  BroadcastMessageToAllPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                             const StorageDatabaseProtocolSharingMessage& message) override;
};

}  // namespace somnia