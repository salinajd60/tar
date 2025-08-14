#pragma once

#include "somnia/consensus/consensus_transaction.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/parameters/parameters.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_types.h"
#include "somnia/protocol/protocol_outgoing_router.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/state/block.h"

namespace somnia {

// This runs at consensus time, and determines which data chain related consensus transactions are
// valid given the current consensus world state, updating the consensus world state for the valid
// transactions.
struct ConsensusDataChainManager {
  ConsensusDataChainManager(ChainParameters chain_parameters, const EpochManager& epoch_manager);

  void EpochStarted(EpochNumber epoch_number);
  pbft::PbftExecutionStatus
  GetTransactionExecutionStatus(const AdvanceDataChainTransaction& transaction);
  void ExecuteTransaction(const AdvanceDataChainTransaction& transaction);
  void FillDataChainBlocksInNextBlock(ConsensusBlock& consensus_block);
  void AddTransactionToMempool(AdvanceDataChainTransaction transaction);
  void ProposeTransactionsFromMempool(
      FunctionView<void(const AdvanceDataChainTransaction&)> propose_transaction);

private:
  struct DataChainMempool {
    // These transactions have not been validated, and are keyed by their data chain height.
    OrderedMap<std::size_t, AdvanceDataChainTransaction> received_advancement_transactions;
  };

  struct CommittedDataChainBlock {
    DataChainBlockNumber block_number;
    Hash block_hash;
    FrontendResources data_chain_block_resources;
    FrontendResources total_resources_committed;
  };

  struct DataChainState {
    std::uint64_t committed_data_chain_height = 0;
    std::uint64_t current_included_chain_height = 0;
    FrontendResources current_included_total_resources = {};
    // When an advancement is committed, we add the blocks to this list. The next ConsensusBlock
    // then takes from these lists.
    std::deque<CommittedDataChainBlock> committed_but_not_included_blocks;
  };

  ChainParameters chain_parameters;
  const EpochManager& epoch_manager;
  UnorderedMap<DataChainId, DataChainMempool> data_chain_mempools;
  Optional<EpochData> current_epoch_data;
  UnorderedMap<DataChainId, DataChainState> data_chains_in_epoch;
  Optional<VersionedProtocolParameters> current_versioned_parameters;

  void ProposeAdvanceTransactionFromMempool(
      FunctionView<void(const AdvanceDataChainTransaction&)> propose_transaction,
      DataChainMempool& data_chain_mempool);
};

}  // namespace somnia