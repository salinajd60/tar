#include "somnia/node/backend_actor.h"

#include "node_actor_manager.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/execution/transaction_executor.h"

namespace somnia {

inline GaugeMetric<std::uint64_t> kNumPendingBlocks{"backend_actor_num_pending_blocks"};
inline HistogramMetric<double> kPendingBlockLatency{
    "backend_actor_load_block_latency",
    {},
    {0.001, 0.01, 0.05, 0.1, 0.3, 0.5, 1.0, 1.5, 2.0, 5.0, 10.0, 15.0, 20.0}};

BackendActor::BackendActor(NodeActorManager& node_actor_manager,
                           const ChainParameters& chain_parameters,
                           StorageDatabase& storage_database, EpochManager& epoch_manager,
                           history::HistoryStateSubscriber& history_state_subscriber,
                           ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
                           WorldState& world_state, const Address& our_address)
: Actor("backend",
        chain_parameters.local_parameters.actor_queue_parameters.max_in_backend_input_queue)
, node_actor_manager{node_actor_manager}
, storage_database{storage_database}
, epoch_manager{epoch_manager}
, history_state_subscriber{history_state_subscriber}
, execution_task_queue{execution_task_queue}
, mempool{mempool}
, world_state{world_state}
, our_address{our_address}
, chain_parameters{chain_parameters}
, protocol_outgoing_router{our_address,
                           node_actor_manager.protocol_network.GetAsyncProtocolNetwork()} {
  SetTickInterval(std::chrono::milliseconds(1));

  // Set a timer to vote on the gas price.
  event_loop.SetRepeatedTimer(
      chain_parameters.local_parameters.gas_price_voting_parameters.gas_price_vote_interval,
      [this] { SubmitGasVoteTransaction(); });

  // Set a timer to update the backend metrics.
  event_loop.SetRepeatedTimer(std::chrono::seconds(1), [this] {
    if (backend_pipeline) {
      backend_pipeline->UpdateMetrics();
    }
  });
}

void BackendActor::Tick() {
  if (!backend_pipeline) {
    // We are not currently running a backend pipeline.
    return;
  }

  // Load as many blocks as we can.
  while (TryProcessNextOperation()) {
  }
  kNumPendingBlocks.Set(pending_operations.size());

  // Process the backend pipeline output ops.
  backend_pipeline->FlushOutputOps([&](backend::BackendOutputOp backend_op) {
    Match(
        std::move(backend_op),
        [&](backend::BackendLedgerBlockFinishedOp op) {
          // Add the latency samples to the gas price voter.
          gas_price_voter.AddExecutionLatencySample(op.backend_latency);

          // And print out this latency if it is above our gas price doubling interval.
          if (op.backend_latency >= chain_parameters.local_parameters.gas_price_voting_parameters
                                        .gas_price_vote_doubling_interval) {
            spdlog::info(
                "Finished executing block {} in {} seconds which will cause an increase to this "
                "nodes gas price vote.",
                op.ledger_block.consensus_block.block_number,
                DurationToDoubleSeconds(op.backend_latency));
          }

          // Mark that we have finished this block.
          last_finished_block = op.ledger_block;

          // And send the finished block to the other actors.
          node_actor_manager.data_chain_proposer_actor.BlockingSend(
              DataChainProposerLedgerBlockExecuted{op.ledger_block});
          node_actor_manager.boostrap_actor.BlockingSend(BootstrapLedgerBlockLocallyFinished{
              op.ledger_block.consensus_block.block_number, op.ledger_block.ledger_block_hash});

          REACHABLE("BackendActor::Tick - ledger block finished");
        },
        [&](backend::BackendEpochFinishedOp op) {
          spdlog::info("BackendPipeline has finished epoch {} with block {}", op.epoch_number,
                       op.final_ledger_block_hash);

          // The epoch has now finished, meaning all blocks have been added to the storage database,
          // as well as the finalised network receipt for this epoch.
          //
          // We force send this message as it is not frequent and the storage database could be
          // backed up from protocol requests, in which case we don't want to block our backend
          // actor thread.
          node_actor_manager.storage_database_actor.ForceNonBlockingSend(
              StorageDatabaseEpochFinishedMessage{op.epoch_number, op.final_ledger_block_hash});

          REACHABLE("BackendActor::Tick - epoch finished");
        },
        [&](backend::BackendFinalisedEpochOp op) {
          spdlog::info("Finalised epoch {} with {} nodes.", op.epoch_number,
                       op.nodes_in_epoch.size());

          // And set this in the epoch manager.
          epoch_manager.SetEpoch(op.epoch_number, op.nodes_in_epoch, op.invalid_nodes_in_epoch);

          REACHABLE("BackendActor::Tick - finalised epoch");
        });
  });
}

void BackendActor::ProcessInput(BackendActorInput&& input) {
  Match(std::move(input), [&](auto&& message) { ProcessInput(std::move(message)); });
}

void BackendActor::ProcessInput(BackendStartFromBlock&& message) {
  // Stop the current backend pipeline, if it exists.
  backend_pipeline.reset();

  // We must start with a ledger block that included a fresh snapshot.
  RELEASE_ASSERT(message.starting_block.execution_block.state_snapshot_block_number ==
                 message.starting_block.consensus_block.block_number);

  // Load the starting snapshot into the world state.
  world_state.LoadSnapshot(storage_database,
                           message.starting_block.execution_block.execution_state_snapshot);

  // Pull out the epoch number we are starting from.
  EpochNumber next_epoch_number;
  if (message.starting_block.consensus_block.block_number == 0) {
    // We are starting from genesis.
    next_epoch_number = 0;
  } else {
    // We are starting from the final block in an epoch.
    RELEASE_ASSERT(chain_parameters.protocol_parameters.IsLastBlockInEpoch(
        message.starting_block.consensus_block.block_number));
    next_epoch_number = chain_parameters.protocol_parameters.GetBlockEpochNumber(
                            message.starting_block.consensus_block.block_number) +
        1;
  }
  spdlog::info("BackendActor {} starting from ledger block {} starting from epoch {}",
               AddressToHexString(our_address),
               HashToShortHexString(message.starting_block.ledger_block_hash), next_epoch_number);

  // This state has been snapshotted immediately after finalising the "FUTURE" epoch in the node
  // committee contract, and then moving to the next epoch. We should therefore load the CURRENT,
  // and NEXT epochs from the node committee contract, as they have both been finalised.
  LoadEpochNodesAtStartup(NodeCommitteeContract::EpochStatus::CURRENT, next_epoch_number);
  LoadEpochNodesAtStartup(NodeCommitteeContract::EpochStatus::NEXT, next_epoch_number + 1);

  if (next_epoch_number > 0) {
    // Notify the storage database that we have finished the epoch we started from.
    node_actor_manager.storage_database_actor.BlockingSend(StorageDatabaseEpochFinishedMessage{
        next_epoch_number - 1, message.starting_block.ledger_block_hash});
  }

  // Then create the new backend pipeline, starting from this block.
  backend_pipeline = std::make_unique<backend::BackendPipeline>(
      chain_parameters, storage_database, history_state_subscriber, execution_task_queue, mempool,
      our_address, message.starting_block, world_state,
      chain_parameters.local_parameters.backend_ring_buffer_size);

  // Then notify Cuthbert that we have started executing.
  node_actor_manager.cuthbert_actor.BlockingSend(
      CuthbertExecutionStarted{message.starting_block.consensus_block.block_number});
}

void BackendActor::ProcessInput(BackendRunConsensusBlock&& block) {
  // Request every data chain block that was included, in case we are missing the data. We request
  // it as soon as possible so that they can arrive in parallel.
  std::vector<StorageKey> data_chain_block_keys;
  for (const Hash& data_chain_block_hash : block.consensus_block.data_chain_blocks) {
    data_chain_block_keys.emplace_back(
        StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, data_chain_block_hash));
  }
  storage_database.RequestProtocolDataBulk(data_chain_block_keys);

  // Then add this block onto our pending operations.
  pending_operations.emplace_back(
      PendingBlockOp{std::move(block.consensus_block), RealClock::now()});
}

void BackendActor::ProcessInput(BackendEpochFinished&& message) {
  // Enqueue onto our pending operations queue, so this messages is ordered with the other blocks.
  pending_operations.emplace_back(EpochFinishedOp{message.epoch_number});
}

void BackendActor::ProcessInput(BackendHangAllExecution&&) {
  spdlog::critical("The BackendActor has been instructed to stop all execution.");
  can_execute = false;
}

bool BackendActor::TryProcessNextOperation() {
  if (pending_operations.empty()) {
    // There is no operation.
    return false;
  }

  if (!can_execute) {
    // We have been told to not execute any more blocks.
    return false;
  }

  if (const EpochFinishedOp* epoch_finished_op =
          std::get_if<EpochFinishedOp>(&pending_operations.front())) {
    // The next operation is an epoch finished op. Notify the backend.
    backend_pipeline->EpochFinished(epoch_finished_op->epoch_number);
    pending_operations.pop_front();
    return true;
  }

  // The next operation is a block to add to the backend.
  RELEASE_ASSERT(std::holds_alternative<PendingBlockOp>(pending_operations.front()));
  const PendingBlockOp& next_block = std::get<PendingBlockOp>(pending_operations.front());

  // Try and load all of the data chain block in this consensus block. These were already requested
  // when the consensus block was added to pending_consensus_blocks. We run this using a bulk load
  // to reduce the latency.
  std::vector<StorageValue> data_chain_blocks;
  {
    std::vector<StorageKey> data_chain_block_keys;
    for (const Hash& data_chain_block_hash : next_block.consensus_block.data_chain_blocks) {
      data_chain_block_keys.emplace_back(
          StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, data_chain_block_hash));
    }
    bool any_block_missing = false;
    data_chain_blocks.resize(next_block.consensus_block.data_chain_blocks.size());
    storage_database.GetDataBulk(
        data_chain_block_keys,
        [&](std::size_t from_index, std::size_t, std::vector<Optional<StorageValue>>& values) {
          for (std::size_t i = 0; i < values.size(); i++) {
            if (!values[i]) {
              // This data chain block is missing.
              any_block_missing = true;
              break;
            } else {
              // Load the value.
              data_chain_blocks[from_index + i] = std::move(*values[i]);
            }
          }
        });
    if (any_block_missing) {
      // We are missing a data chain block.
      return false;
    }
  }

  // Start the block.
  backend_pipeline->AddLedgerBlockStarted(next_block.consensus_block);

  // Add each data chain block onto the backend pipeline.
  for (const StorageValue& serialised_block : data_chain_blocks) {
    DataChain::BlockView data_chain_block =
        smash::DeserialiseFromBufferChecked<DataChain::BlockView>(
            StringViewToByteSpan(serialised_block));
    backend_pipeline->AddDataChainBlock(data_chain_block.data_chain_id, data_chain_block.block_hash,
                                        data_chain_block.data_chain_block_resources,
                                        data_chain_block.data);
  }

  // And finish the block.
  backend_pipeline->AddLedgerBlockFinished();

  if (chain_parameters.protocol_parameters.IsFirstBlockInEpoch(
          next_block.consensus_block.block_number)) {
    // We are sending off the first block in a new epoch, meaning we have finished loading all data
    // chain blocks from the previous epoch. Notify the data chain store that we are now finished
    // with the previous epoch.
    EpochNumber epoch_number = chain_parameters.protocol_parameters.GetBlockEpochNumber(
        next_block.consensus_block.block_number);
    if (epoch_number > 0) {
      node_actor_manager.peer_data_chain_actor.BlockingSend(
          FinishedLoadingDataChainBlocksFromEpochMessage{epoch_number - 1});
    }
  }

  // And observe the latency this block was queued.
  kPendingBlockLatency.Observe(DurationToDoubleSeconds(RealClock::now() - next_block.time_added));
  pending_operations.pop_front();
  return true;
}

void BackendActor::LoadEpochNodesAtStartup(NodeCommitteeContract::EpochStatus epoch_status,
                                           EpochNumber epoch_number) {
  if (epoch_manager.HasEpoch(epoch_number)) {
    // We already have this epoch.
    return;
  }

  // Retrieve the nodes for the next epoch. We allow execution with a small stack (the backend actor
  // default stack size), as we know these transactions do not have heavy recursion.
  TransactionExecutor transaction_executor{chain_parameters, world_state, true};
  auto nodes_in_epoch =
      NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status);

  spdlog::info("Loaded startup epoch {} with {} nodes.", epoch_number,
               nodes_in_epoch.epoch_nodes.size());

  // And set this in the epoch manager.
  epoch_manager.SetEpoch(epoch_number, nodes_in_epoch.epoch_nodes, nodes_in_epoch.invalid_nodes);
}

void BackendActor::SubmitGasVoteTransaction() {
  if (!last_finished_block) {
    // We have not finished any block yet.
    return;
  }

  EpochNumber current_epoch_number = chain_parameters.protocol_parameters.GetBlockEpochNumber(
      last_finished_block->consensus_block.block_number);

  if (!epoch_manager.HasEpoch(current_epoch_number)) {
    // We have not loaded the current epoch yet.
    return;
  }

  if (!epoch_manager.GetEpoch(current_epoch_number).IsInCommittee(our_address)) {
    // We are not currently in the epoch, so should not submit a gas vote.
    return;
  }

  // Calculate the gas price to vote for.
  uint256 gas_price_vote =
      gas_price_voter.GetGasPriceVote(last_finished_block->consensus_block.block_number);

  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          last_finished_block->consensus_block.block_number);
  if (gas_price_vote ==
      GasPriceOracle::GetGasPrice(last_finished_block->execution_block.execution_gas_price,
                                  versioned_parameters)) {
    // The node is voting for exactly the current gas price, so no need to submit a vote. Note that
    // this is by far the most common situation, as nodes almost always vote for the base fee. The
    // price only rises in high latency situations, where we want to vote for the gas price every
    // time.
    spdlog::debug("Node {} not voting for gas price {} as it matches the current gas price.",
                  our_address, gas_price_vote);
    return;
  }

  // The node wants to vote for a gas price which is different to the current gas price. Submit this
  // vote as a transaction.
  spdlog::info("Node {} is submitting vote for gas price {}", our_address, gas_price_vote);
  TransactionOwned transaction = NodeCommitteeContract::CreateGasPriceVoteTransaction(
      our_address, gas_price_vote,
      chain_parameters.local_parameters.gas_price_voting_parameters
          .gas_price_vote_transaction_expiry);
  node_actor_manager.transaction_sender_actor.BlockingSend(
      TransactionSenderSendUnreliableTransaction{std::move(transaction)});
}

}  // namespace somnia