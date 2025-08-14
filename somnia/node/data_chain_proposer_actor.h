#pragma once

#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/data_chains/data_chain_proposer.h"
#include "somnia/node/consensus_actor.h"

namespace somnia {

struct DataChainProposerConsensusBlockReachedConsensus {
  ConsensusBlock consensus_block;
};

struct DataChainProposerLedgerBlockExecuted {
  LedgerBlock ledger_block;
};

struct DataChainProposerMempoolMessage {
  Address from;
  mempool::MempoolMessage message;
};

using DataChainProposerActorInput =
    std::variant<DataChain::ProofOfHeadCommitment, DataChainProposerConsensusBlockReachedConsensus,
                 DataChainProposerLedgerBlockExecuted, EpochStartedMessage,
                 DataChainProposerMempoolMessage>;

// The `DataChainProposerActor` proposes new data chain blocks on this validator's data chain.
struct DataChainProposerActor : public Actor<DataChainProposerActorInput> {
  DataChainProposerActor(NodeActorManager& node_actor_manager,
                         const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                         const crypto::PrivateKeys& our_private_keys, const Address& our_address,
                         const EpochManager& epoch_manager, mempool::Mempool& mempool);

private:
  NodeActorManager& node_actor_manager;
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  const EpochManager& epoch_manager;
  mempool::Mempool& mempool;
  crypto::PrivateKeys our_private_keys;
  ProtocolOutgoingRouter protocol_outgoing_router;
  DataChainCompressor data_chain_compressor{chain_parameters};
  std::unique_ptr<DataChainProposer> data_chain_proposer;
  // This is a token which lets us call proposal thread methods on the mempool. We pass a reference
  // into the data chain proposer as we run the proposer on this actor thread.
  mempool::ProposerThread mempool_proposer_thread;

  virtual void Tick() override;
  virtual void ProcessInput(DataChainProposerActorInput&& input) override;
};

}  // namespace somnia