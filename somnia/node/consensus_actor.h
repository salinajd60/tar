#pragma once

#include "somnia/consensus/consensus_manager.h"
#include "somnia/consensus/consensus_transaction.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/actor.h"

namespace somnia {

struct NodeActorManager;

struct EpochStartedMessage {
  EpochNumber epoch_number;
};

struct ConsensusStartFromBlock {
  LedgerBlock ledger_block;
};

struct ConsensusSendTransaction {
  AdvanceDataChainTransaction consensus_transaction;
};

struct ConsensusStopAllVoting {};

using ConsensusActorInput = std::variant<ConsensusStartFromBlock, ConsensusSendTransaction,
                                         ConsensusManagerMessage, ConsensusStopAllVoting>;

// The ConsensusActor reaches consensus on advancements of each data chain. It outputs committed
// consensus blocks.
struct ConsensusActor : public Actor<ConsensusActorInput>, public ConsensusManager::Interface {
  ConsensusActor(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
                 StorageDatabase& storage_database, const Address& our_address,
                 const crypto::PrivateKeys& our_private_keys, EpochManager& epoch_manager);

private:
  NodeActorManager& node_actor_manager;
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  crypto::PrivateKeys our_private_keys;
  EpochManager& epoch_manager;
  ProtocolOutgoingRouter protocol_outgoing_router;
  std::unique_ptr<ConsensusManager> consensus_manager;
  Optional<MonotonicClock::time_point> last_tick_time;
  bool has_stopped_all_voting = false;

  virtual void Tick() override;
  virtual void ProcessInput(ConsensusActorInput&& input) override;
  virtual void EpochStarted(EpochNumber epoch_number) override;
  virtual void ConsensusBlockCommitted(const ConsensusBlock& consensus_block) override;
  virtual void EpochFinished(EpochNumber epoch_number) override;
  virtual void VotePeersAsInactive(const std::vector<Address>& peers) override;
};

}  // namespace somnia