#pragma once

#include "consensus_actor.h"
#include "somnia/backend/backend_pipeline.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/cuthbert/cuthbert.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/lib/actor.h"

namespace somnia {

struct NodeActorManager;

struct CuthbertExecutionStarted {
  LedgerBlockNumber starting_block_number;
};

using CuthbertActorInput = std::variant<CuthbertExecutionStarted>;

// The CuthbertActor runs Cuthbert on all blocks being executed.
struct CuthbertActor : public Actor<CuthbertActorInput> {
  CuthbertActor(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
                StorageDatabase& storage_database, const SharedWorldState& shared_world_state);

private:
  NodeActorManager& node_actor_manager;
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  Optional<cuthbert::Cuthbert> cuthbert;
  Optional<LedgerBlockNumber> last_processed_block_number;

  virtual void Tick() override;
  virtual void ProcessInput(CuthbertActorInput&& input) override;
  bool ExecuteBlock(const history::HistoricalLedgerBlock& block);
};

}  // namespace somnia