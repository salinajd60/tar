#pragma once

#include "consensus_actor.h"
#include "somnia/backend/backend_pipeline.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/lib/actor.h"

namespace somnia {

struct NodeActorManager;

struct BackendStartFromBlock {
  LedgerBlock starting_block;
};

struct BackendRunConsensusBlock {
  ConsensusBlock consensus_block;
};

struct BackendEpochFinished {
  EpochNumber epoch_number;
};

struct BackendHangAllExecution {};

using BackendActorInput = std::variant<BackendStartFromBlock, BackendRunConsensusBlock,
                                       BackendEpochFinished, BackendHangAllExecution>;

// The BackendActor takes the compressed data chain data from each Somnia block, and runs it through
// the backend pipeline.
struct BackendActor : public Actor<BackendActorInput> {
  BackendActor(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
               StorageDatabase& storage_database, EpochManager& epoch_manager,
               history::HistoryStateSubscriber& history_state_subscriber,
               ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
               WorldState& world_state, const Address& our_address);

private:
  struct PendingBlockOp {
    ConsensusBlock consensus_block;
    RealClock::time_point time_added;
  };

  struct EpochFinishedOp {
    EpochNumber epoch_number;
  };

  using Op = std::variant<PendingBlockOp, EpochFinishedOp>;

  NodeActorManager& node_actor_manager;
  StorageDatabase& storage_database;
  EpochManager& epoch_manager;
  history::HistoryStateSubscriber& history_state_subscriber;
  ExecutionTaskQueue& execution_task_queue;
  mempool::Mempool& mempool;
  WorldState& world_state;
  Address our_address;
  ChainParameters chain_parameters;
  ProtocolOutgoingRouter protocol_outgoing_router;
  std::unique_ptr<backend::BackendPipeline> backend_pipeline;
  std::deque<Op> pending_operations;
  Optional<LedgerBlock> last_finished_block;
  GasPriceVoter gas_price_voter{chain_parameters};
  bool can_execute = true;

  virtual void Tick() override;
  virtual void ProcessInput(BackendActorInput&& input) override;
  void ProcessInput(BackendStartFromBlock&& message);
  void ProcessInput(BackendRunConsensusBlock&& message);
  void ProcessInput(BackendEpochFinished&& message);
  void ProcessInput(BackendHangAllExecution&& message);
  bool TryProcessNextOperation();
  void LoadEpochNodesAtStartup(NodeCommitteeContract::EpochStatus epoch_status,
                               EpochNumber epoch_number);
  void SubmitGasVoteTransaction();
};

}  // namespace somnia