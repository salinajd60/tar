#include "somnia/consensus/consensus_data_chain_manager.h"

namespace somnia {

inline ThreadSafeCounterMetric<std::uint64_t> kValidationGasCommitted{
    "consensus_frontend_validation_gas_committed"};
inline ThreadSafeCounterMetric<std::uint64_t> kUncompressedBytesCommitted{
    "consensus_frontend_uncompressed_bytes_committed"};
inline ThreadSafeCounterMetric<std::uint64_t> kCompressedBytesCommitted{
    "consensus_frontend_compressed_bytes_committed"};
inline ThreadSafeCounterMetric<std::uint64_t> kValidationGasLimit{
    "consensus_frontend_validation_gas_limit"};
inline ThreadSafeCounterMetric<std::uint64_t> kUncompressedBytesLimit{
    "consensus_frontend_uncompressed_bytes_limit"};
inline ThreadSafeCounterMetric<std::uint64_t> kCompressedBytesLimit{
    "consensus_frontend_compressed_bytes_limit"};

ConsensusDataChainManager::ConsensusDataChainManager(ChainParameters chain_parameters,
                                                     const EpochManager& epoch_manager)
: chain_parameters{chain_parameters}, epoch_manager{epoch_manager} {}

void ConsensusDataChainManager::EpochStarted(EpochNumber epoch_number) {
  RELEASE_ASSERT(epoch_manager.HasEpoch(epoch_number));
  current_epoch_data = epoch_manager.GetEpoch(epoch_number);

  // The data chains reset for each epoch.
  data_chains_in_epoch.clear();

  // We version hard forks on block numbers, but in consensus we use fixed versioned parameters for
  // each epoch, so pull in the versioned parameters for the first block in the epoch.
  current_versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          chain_parameters.protocol_parameters.GetBlockNumberFromIndexInEpoch(epoch_number, 0));
}

pbft::PbftExecutionStatus ConsensusDataChainManager::GetTransactionExecutionStatus(
    const AdvanceDataChainTransaction& transaction) {
  RELEASE_ASSERT(current_epoch_data);
  RELEASE_ASSERT(current_versioned_parameters);

  if (!current_versioned_parameters->allow_non_validator_data_chains &&
      !current_epoch_data->IsInCommittee(
          transaction.head_commitment.data_chain_id.data_chain_owner)) {
    // The owner of this data chain is not in this epoch, so this advancement can never be executed.
    return pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
  }

  if (transaction.head_commitment.data_chain_id.data_chain_epoch_number !=
      current_epoch_data->epoch_number) {
    // This is an advancement for a data chain in the wrong epoch.
    return pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
  }

  if (data_chains_in_epoch.count(transaction.head_commitment.data_chain_id)) {
    // This data chain has already had an advancement.
    const DataChainState& data_chain_state =
        data_chains_in_epoch.at(transaction.head_commitment.data_chain_id);

    if (transaction.head_commitment.data_chain_height <=
        data_chain_state.committed_data_chain_height) {
      // This does not advance this data chain.
      return pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
    }

    if (transaction.head_commitment.data_chain_height >
        data_chain_state.committed_data_chain_height +
            chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks) {
      // This advances the data chain too far, and the data chain proposer should not have proposed
      // this far beyond what they have locally committed and executed.
      return pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
    }

    // This does advance this data chain.
    return pbft::PbftExecutionStatus::CAN_BE_EXECUTED;
  } else {
    // This data chain does not have an advancement yet, so any non zero advancement under
    // maximum_advanceable_data_chain_blocks blocks is valid.
    if (transaction.head_commitment.data_chain_height >= 1 &&
        transaction.head_commitment.data_chain_height <=
            chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks) {
      return pbft::PbftExecutionStatus::CAN_BE_EXECUTED;
    } else {
      return pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
    }
  }
}

void ConsensusDataChainManager::ExecuteTransaction(const AdvanceDataChainTransaction& transaction) {
  if (GetTransactionExecutionStatus(transaction) != pbft::PbftExecutionStatus::CAN_BE_EXECUTED) {
    // This transaction cannot be executed.
    return;
  }

  // Get or create the data chain state.
  DataChainState& data_chain_state =
      data_chains_in_epoch[transaction.head_commitment.data_chain_id];

  // Add the new data chain blocks.
  RELEASE_ASSERT(transaction.head_commitment.head_blocks.size() <=
                 chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks);
  RELEASE_ASSERT(transaction.head_commitment.data_chain_height <=
                 data_chain_state.committed_data_chain_height +
                     chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks);
  for (DataChainBlockNumber new_block_number = data_chain_state.committed_data_chain_height;
       new_block_number < transaction.head_commitment.data_chain_height; new_block_number++) {
    // Get the included head blocks.
    std::size_t index_from_head =
        transaction.head_commitment.data_chain_height - 1 - new_block_number;
    RELEASE_ASSERT(index_from_head < transaction.head_commitment.head_blocks.size());
    const auto& block =
        transaction.head_commitment
            .head_blocks[transaction.head_commitment.head_blocks.size() - 1 - index_from_head];

    // And add to our pending blocks.
    data_chain_state.committed_but_not_included_blocks.emplace_back(
        CommittedDataChainBlock{new_block_number, block.block_hash,
                                block.data_chain_block_resources, block.total_resources_committed});
  }

  // And update the data chain height.
  data_chain_state.committed_data_chain_height = transaction.head_commitment.data_chain_height;

  // This transaction must now not be executable.
  RELEASE_ASSERT(GetTransactionExecutionStatus(transaction) ==
                 pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
}

void ConsensusDataChainManager::FillDataChainBlocksInNextBlock(ConsensusBlock& consensus_block) {
  consensus_block.data_chain_blocks.clear();
  consensus_block.block_resources = {};

  // Collect all of the data chains which would be able to advance given an infinite block
  // limit.
  std::vector<DataChainId> advanceable_data_chains;
  for (const auto& [data_chain_id, data_chain] : data_chains_in_epoch) {
    if (data_chain.committed_but_not_included_blocks.empty()) {
      // This data chain has been fully executed.
      continue;
    }

    advanceable_data_chains.emplace_back(data_chain_id);
  }

  if (advanceable_data_chains.empty()) {
    // There are no advancements, so there are no data chain blocks.
    return;
  }

  // And sort these data chain IDs, so that they are processed in a deterministic but not easily
  // predictable order. To do this, we sort by the XOR of the data chain owner with the parent
  // consensus block hash.
  //
  // We change this ordering every block, and make the order unpredictable, so that a node cannot
  // consistently execute their transactions first by choosing an address starting with many zeros.
  //
  // We XOR each owner address so that every sortable address is guaranteed to be unique if the
  // owner addresses are unique (which is the case in advanceable_data_chains).
  auto get_sortable_address = [&](const Address& address) {
    Address xored_address;
    static_assert(sizeof(Address) <= sizeof(Hash));
    for (std::size_t i = 0; i < address.size(); i++) {
      xored_address[i] = address[i] ^ consensus_block.parent_consensus_block_hash[i];
    }
    return xored_address;
  };
  std::sort(advanceable_data_chains.begin(), advanceable_data_chains.end(),
            [&](const DataChainId& a, const DataChainId& b) {
              return get_sortable_address(a.data_chain_owner) <
                  get_sortable_address(b.data_chain_owner);
            });

  // And rate limit these data chain advancements to be under the block limit. If we are over the
  // limit, we allow resources to be included in proportion to the weighted stake of nodes in the
  // epoch. This guarantees that under load, and assuming non-Byzantine nodes only include
  // transactions which can likely be paid for (likely because the balance could have been spent
  // between publication and execution), then 2/3rds of resources is for legitimate transactions.
  //
  // This bounds the abuse vector of a node's data chain including garbage transactions which can
  // never be paid for.
  //
  // This logic must be fully deterministic so it can be agreed on by all nodes.
  std::vector<FrontendResources> allowed_resources_per_data_chain;
  FrontendResources max_resources_per_consensus_block{
      chain_parameters.protocol_parameters.maximum_validation_gas_per_consensus_block,
      chain_parameters.protocol_parameters.maximum_compressed_bytes_per_consensus_block,
      chain_parameters.protocol_parameters.maximum_uncompressed_bytes_per_consensus_block};
  {
    // Assign resources weighted by stake, and keep track of any surplus resources which has not
    // been spent as it was under this limit.
    FrontendResources total_used_resources_in_weighted_split = {};
    std::vector<FrontendResources> requested_resources_per_data_chain;
    for (const DataChainId& data_chain_id : advanceable_data_chains) {
      // Get the data chain state.
      RELEASE_ASSERT(data_chains_in_epoch.count(data_chain_id));
      const DataChainState& data_chain_state = data_chains_in_epoch.at(data_chain_id);

      // Calculate the requested resources, if we allowed to fully advance the data chain.
      RELEASE_ASSERT(data_chain_state.current_included_total_resources.FitsInLimit(
          data_chain_state.committed_but_not_included_blocks.back().total_resources_committed));
      FrontendResources requested_resources =
          data_chain_state.committed_but_not_included_blocks.back().total_resources_committed -
          data_chain_state.current_included_total_resources;
      requested_resources_per_data_chain.emplace_back(requested_resources);

      // Calculate the maximum limit for this node. Note that each node is guaranteed to have only
      // one data chain active in this epoch, as the data chain ID is (node_address, epoch_number),
      // and each data chain only has one advancement.
      FrontendResources node_resource_limit = {};
      RELEASE_ASSERT(current_epoch_data);
      if (current_epoch_data->IsInCommittee(data_chain_id.data_chain_owner)) {
        // A node's resource limit is proportional to its stake. Calculate in 256 bits to avoid
        // overflow.
        auto scale_resource_by_voting_share = [&](std::uint64_t maximum_resource) {
          uint256 max_resource_scaled = uint256{maximum_resource} *
              current_epoch_data->GetNumVotes(data_chain_id.data_chain_owner) /
              kTotalCommitteeVotes;
          RELEASE_ASSERT(max_resource_scaled.FitsIn64Bit());
          return max_resource_scaled.To64BitUnsafe();
        };
        node_resource_limit.validation_gas = scale_resource_by_voting_share(
            chain_parameters.protocol_parameters.maximum_validation_gas_per_consensus_block);
        node_resource_limit.compressed_bytes = scale_resource_by_voting_share(
            chain_parameters.protocol_parameters.maximum_compressed_bytes_per_consensus_block);
        node_resource_limit.uncompressed_bytes = scale_resource_by_voting_share(
            chain_parameters.protocol_parameters.maximum_uncompressed_bytes_per_consensus_block);
      } else {
        // This data chain owner is not in the current epoch. This should only be possible if we are
        // allowing this.
        RELEASE_ASSERT(current_versioned_parameters->allow_non_validator_data_chains);
      }

      // Set the allowed resources to be the minimum of the requested resources and the limit.
      FrontendResources allowed_resources = requested_resources.GetMinimumWith(node_resource_limit);
      allowed_resources_per_data_chain.emplace_back(allowed_resources);
      total_used_resources_in_weighted_split += allowed_resources;
    }

    // Calculate the surplus resources after applying the weighted split.
    RELEASE_ASSERT(
        total_used_resources_in_weighted_split.FitsInLimit(max_resources_per_consensus_block));
    FrontendResources surplus_resources =
        max_resources_per_consensus_block - total_used_resources_in_weighted_split;

    // We then spend the surplus resources evenly across all data chains.
    FrontendResources surplus_resources_per_advancement =
        surplus_resources / advanceable_data_chains.size();
    for (std::size_t i = 0; i < advanceable_data_chains.size(); i++) {
      allowed_resources_per_data_chain[i] =
          (allowed_resources_per_data_chain[i] + surplus_resources_per_advancement)
              .GetMinimumWith(requested_resources_per_data_chain[i]);
    }
  }
  RELEASE_ASSERT(allowed_resources_per_data_chain.size() == advanceable_data_chains.size());

  // Then load the data chain blocks, up to the resource limit per node.
  for (std::size_t data_chain_index = 0; data_chain_index < advanceable_data_chains.size();
       data_chain_index++) {
    const DataChainId& data_chain_id = advanceable_data_chains[data_chain_index];
    FrontendResources allowed_resources = allowed_resources_per_data_chain[data_chain_index];

    // Get the data chain state.
    DataChainState& data_chain_state = data_chains_in_epoch.at(data_chain_id);

    // Add the current total resources to the resources allowed in this block, to get the total
    // allowed resources.
    FrontendResources allowed_total_resources =
        data_chain_state.current_included_total_resources + allowed_resources;

    // Add data chain blocks until we go over the allowed total resources.
    while (!data_chain_state.committed_but_not_included_blocks.empty()) {
      const auto& data_chain_block = data_chain_state.committed_but_not_included_blocks.front();
      if (!data_chain_block.total_resources_committed.FitsInLimit(allowed_total_resources)) {
        // This is over this data chain's limit. Don't add the data chain block.
        break;
      }

      // This block is under the limit. Add to the consensus block.
      consensus_block.data_chain_blocks.emplace_back(data_chain_block.block_hash);
      consensus_block.block_resources += data_chain_block.data_chain_block_resources;
      data_chain_state.current_included_total_resources +=
          data_chain_block.data_chain_block_resources;
      data_chain_state.current_included_chain_height++;
      data_chain_state.committed_but_not_included_blocks.pop_front();
    }
  }

  // Then add data chain blocks until we are over the block limit, adding from all data chains
  // evenly.
  std::size_t next_index_to_add = consensus_block.block_number % advanceable_data_chains.size();
  while (true) {
    // Move to the next index with a block to add.
    bool can_add_data_chain_block = false;
    for (std::size_t i = 0; i < advanceable_data_chains.size(); i++) {
      next_index_to_add = (next_index_to_add + 1) % advanceable_data_chains.size();
      const DataChainState& data_chain_state =
          data_chains_in_epoch.at(advanceable_data_chains[next_index_to_add]);
      if (data_chain_state.committed_but_not_included_blocks.empty()) {
        // This data chain has no more blocks to include.
        continue;
      }

      const CommittedDataChainBlock& next_block =
          data_chain_state.committed_but_not_included_blocks.front();
      if (!(consensus_block.block_resources + next_block.data_chain_block_resources)
               .FitsInLimit(max_resources_per_consensus_block)) {
        // This data chain block would take us over the consensus block limit.
        continue;
      }

      // We can add from this data chain.
      can_add_data_chain_block = true;
      break;
    }

    if (!can_add_data_chain_block) {
      // No data chain has any more blocks that fit. Stop.
      break;
    }

    // Add the next block.
    DataChainState& data_chain_state =
        data_chains_in_epoch.at(advanceable_data_chains[next_index_to_add]);
    RELEASE_ASSERT(!data_chain_state.committed_but_not_included_blocks.empty());

    // Add this next block.
    const CommittedDataChainBlock& block_to_add =
        data_chain_state.committed_but_not_included_blocks.front();
    consensus_block.data_chain_blocks.emplace_back(block_to_add.block_hash);
    consensus_block.block_resources += block_to_add.data_chain_block_resources;
    data_chain_state.current_included_total_resources += block_to_add.data_chain_block_resources;
    data_chain_state.current_included_chain_height++;
    data_chain_state.committed_but_not_included_blocks.pop_front();
  }
  RELEASE_ASSERT(consensus_block.block_resources.FitsInLimit(max_resources_per_consensus_block));

  // Add to the metrics for the consumed frontend resources, and the consumed resources if we were
  // at the limit.
  kValidationGasCommitted.Increment(consensus_block.block_resources.validation_gas);
  kUncompressedBytesCommitted.Increment(consensus_block.block_resources.uncompressed_bytes);
  kCompressedBytesCommitted.Increment(consensus_block.block_resources.compressed_bytes);
  kValidationGasLimit.Increment(max_resources_per_consensus_block.validation_gas);
  kUncompressedBytesLimit.Increment(max_resources_per_consensus_block.uncompressed_bytes);
  kCompressedBytesLimit.Increment(max_resources_per_consensus_block.compressed_bytes);
}

void ConsensusDataChainManager::AddTransactionToMempool(AdvanceDataChainTransaction transaction) {
  if (GetTransactionExecutionStatus(transaction) ==
      pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED) {
    // We will never be able to execute this transaction.
    return;
  }

  // Look up the mempool for this data chain.
  DataChainMempool& data_chain_mempool =
      data_chain_mempools[transaction.head_commitment.data_chain_id];

  if (data_chain_mempool.received_advancement_transactions.count(
          transaction.head_commitment.data_chain_height)) {
    // There is already an advancement transaction for this height.
    const auto& existing_advancement = data_chain_mempool.received_advancement_transactions.at(
        transaction.head_commitment.data_chain_height);

    if (existing_advancement == transaction) {
      // We already have this exact transaction.
      return;
    } else if (existing_advancement.Verify(*current_epoch_data)) {
      // The transaction we already have is valid, so we should not replace it with this one.
      return;
    } else {
      // The transaction we already have is invalid. It will be replaced below.
    }
  }

  // Set this transaction for this data chain height.
  data_chain_mempool
      .received_advancement_transactions[transaction.head_commitment.data_chain_height] =
      std::move(transaction);
}

void ConsensusDataChainManager::ProposeTransactionsFromMempool(
    FunctionView<void(const AdvanceDataChainTransaction&)> propose_transaction) {
  UnorderedSet<DataChainId> data_chains_to_remove;
  for (auto& [data_chain_id, data_chain_mempool] : data_chain_mempools) {
    // Propose an advancement in this mempool.
    ProposeAdvanceTransactionFromMempool(propose_transaction, data_chain_mempool);

    if (data_chain_mempool.received_advancement_transactions.empty()) {
      // The mempool is now empty.
      data_chains_to_remove.emplace(data_chain_id);
    }
  }
  for (const auto& data_chain_id : data_chains_to_remove) {
    data_chain_mempools.erase(data_chain_id);
  }
}

void ConsensusDataChainManager::ProposeAdvanceTransactionFromMempool(
    FunctionView<void(const AdvanceDataChainTransaction&)> propose_transaction,
    DataChainMempool& data_chain_mempool) {
  if (data_chain_mempool.received_advancement_transactions.empty()) {
    // We don't currently have an advance transaction.
    return;
  }

  // Iterate through the advancements we do have, and add the highest valid advancement we have.
  UnorderedSet<std::uint64_t> advancements_to_remove;
  for (auto it = data_chain_mempool.received_advancement_transactions.rbegin();
       it != data_chain_mempool.received_advancement_transactions.rend(); ++it) {
    const AdvanceDataChainTransaction& advancement = it->second;

    // Find it's current execution status.
    pbft::PbftExecutionStatus execution_status = GetTransactionExecutionStatus(advancement);

    if (execution_status == pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED) {
      // This transaction can never be executed, so it should be skipped (and will be removed at the
      // end of this function).
      continue;
    }

    // Verify the advancement.
    if (!advancement.Verify(*current_epoch_data)) {
      // This advancement is not valid, so it should be skipped (and will be removed at the end of
      // this function).
      continue;
    }

    // This transaction is executable. Propose it.
    propose_transaction(advancement);

    // And then stop.
    break;
  }

  // We have now proposed the best possible advancements, so remove all of them.
  data_chain_mempool.received_advancement_transactions.clear();
}

}  // namespace somnia