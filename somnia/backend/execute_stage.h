#pragma once

#include "somnia/backend/common.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/state/block.h"
#include "somnia/state/contract_storage.impl.h"
#include "validate_stage.h"

namespace somnia::backend {
struct ExecuteStage {
  ExecuteStage(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
               ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
               const Address& our_address,
               moodycamel::ConcurrentQueue<BackendOutputOp>& output_op_queue,
               TransactionDisruptor& transaction_disruptor, ReceiptDisruptor& receipt_disruptor,
               const LedgerBlock& starting_ledger_block, WorldState& world_state,
               ValidateStage& validate_stage)
  : chain_parameters{chain_parameters}
  , storage_database{storage_database}
  , execution_task_queue{execution_task_queue}
  , mempool{mempool}
  , our_address{our_address}
  , output_op_queue{output_op_queue}
  , consumer{transaction_disruptor.CreateConsumer("execute_consumer", false)}
  , producer{receipt_disruptor.GetProducer()}
  , world_state{world_state} {
    // Make our consumer dependent on the validate stage finishing.
    validate_stage.ForEachWorkerConsumer([&](TransactionDisruptor::Consumer& validate_consumer) {
      consumer.AddDependency(validate_consumer);
    });

    // Initialise our current block number.
    current_block_number = starting_ledger_block.consensus_block.block_number;
  }

  void Start() {
    background_thread = std::make_unique<BackgroundThread>(
        "execute_stage",
        [this](const IsRunningFlag& running) {
          // Try to pin the execution core to core 0.
          if (!PinThreadToCores({0})) {
            spdlog::warn("Failed to pin execution thread to core 0.");
          }

          // Create the TransactionExecutor, which will check that this thread has the correct stack
          // size.
          transaction_executor =
              std::make_unique<TransactionExecutor>(chain_parameters, world_state);

          // Then run the execute thread.
          while (running) {
            // Process as many batches as we can. We use a custom yield function, which "pumps" the
            // ice snapshot instead of yielding the thread. This makes use of the empty execution
            // time in order to make the ice snapshots faster.
            consumer.BlockingDequeueObjects(
                [&](auto& message) { Match(message, [&](auto& m) { ProcessInput(m); }); },
                std::nullopt, [this] { DisruptorYield(); });
          }
        },
        kExecutionThreadStackSize);
  }

  void Stop() {
    background_thread.reset();
  }

  TransactionDisruptor::Consumer& GetTransactionConsumer() {
    return consumer;
  }

  // This is called from other threads.
  LedgerBlockNumber GetCurrentBlockNumber() {
    return current_block_number;
  }

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ExecutionTaskQueue& execution_task_queue;
  mempool::Mempool& mempool;
  Address our_address;
  moodycamel::ConcurrentQueue<BackendOutputOp>& output_op_queue;
  TransactionDisruptor::Consumer& consumer;
  ReceiptDisruptor::Producer& producer;
  WorldState& world_state;
  std::unique_ptr<TransactionExecutor> transaction_executor;
  std::size_t num_finished_blocks_in_epoch = 0;
  std::size_t execution_gas_consumed_in_current_block = 0;
  std::size_t total_num_accounts_before_current_block = 0;
  uint256 rewards_paid_in_current_epoch{};
  std::unique_ptr<BackgroundThread> background_thread;
  Optional<std::pair<uint256, UnixTimestampMillis>> current_gas_price_in_epoch;
  std::atomic<LedgerBlockNumber> current_block_number = 0;
  // This is a token which lets us call execution thread methods on the mempool.
  mempool::ExecutionThread mempool_execution_thread;

  void ProcessInput(DecodedDataChainBlock& decoded_block) {
    RELEASE_ASSERT(decoded_block.validate_result);

    // Start a frame on our output disruptor, so we can allocate the transaction receipts.
    producer.BlockingAllocateObject([&](ExecutedDataChainBlock& executed_block,
                                        disruptor::DisruptorSlabAllocator& allocator) {
      // Resize to the number of transactions we are executing.
      executed_block.transaction_receipts.resize(allocator, decoded_block.transactions.size());

      if (chain_parameters.local_parameters.enable_tracing_support) {
        // The node has been configured to support tracing, so allocate space for the recordings
        // which we need to store to do this.
        executed_block.transaction_recordings.resize(allocator, decoded_block.transactions.size());
      }

      if (!*decoded_block.validate_result) {
        // This was an invalid batch. Fail all transaction receipts.
        for (std::size_t i = 0; i < executed_block.transaction_receipts.size(); i++) {
          executed_block.transaction_receipts[i].status =
              TransactionStatus::INVALID_DATA_CHAIN_BLOCK;
        }
      } else {
        // This was a valid batch. Run the transactions.
        DEBUG_ASSERT(decoded_block.transactions.size() ==
                     executed_block.transaction_receipts.size());

        // Setup the parameters for execution.
        TransactionExecutor::ExecutionParameters execution_parameters;
        execution_parameters.slab_allocator = allocator;

        std::size_t execution_gas_consumed_in_data_chain_block = 0;
        for (std::size_t transaction_index = 0;
             transaction_index < decoded_block.transactions.size(); transaction_index++) {
          if (transaction_index + 1 < decoded_block.transactions.size()) {
            // We prefetch the transaction one ahead of what we are executing.
            transaction_executor->PrefetchTransaction(
                decoded_block.transactions[transaction_index + 1]);
          }

          // Load the transaction to be executed.
          const TransactionView& transaction = decoded_block.transactions[transaction_index];
          TransactionReceipt& receipt = executed_block.transaction_receipts[transaction_index];

          // Set the recording to be filled in if we are enabling tracing.
          if (chain_parameters.local_parameters.enable_tracing_support) {
            execution_parameters.output_recording =
                executed_block.transaction_recordings[transaction_index];
          }

          // Ethereum has a gas block limit. The total number of _consumed_ gas units cannot
          // exceed 30 million. It can enforce this limit in a block, because execution happens
          // during the proposal and validation of the block itself.
          //
          // Somnia, on the other hand, is "pipelined". At the point of consensus, there is no
          // knowledge of the result of execution, including the total amount of consumed gas.
          // Somnia cannot, therefore, enforce a consumed gas limit in its block. It could
          // enforce a limit on the total gas _limit_ of the transactions, but a user could
          // quite easily fill this up with a gas limit that does not then get consumed (and
          // therefore not payed for).
          //
          // The execution block limit is really there to control latency in the case of extreme
          // load. One solution would be to have simply no execution limit. Under extreme load,
          // all transactions could still be submitted, but the latency of execution could
          // become large (this would end up back-pressuring onto consensus, which would
          // eventually drop the throughput coming in). Another solution is to limit the total
          // consumed gas at execution time, and drop all transactions after the limit is
          // exceeded. This limits the block's latency, favouring rejecting the transaction
          // instead.
          //
          // While technically rejecting transactions and asking client's to retry doesn't
          // globally reduce your latency (as the client's still need to retry!), it is a
          // favourable UX as it lets the client deal with rate limiting and back-pressuring
          // appropriately.
          //
          // We therefore do the latter, limiting the consumed gas at execution time (this is
          // generally the approach taken on other pipelined chains).
          //
          // We also guarantee that every data chain block can execute at least some relatively
          // small amount of gas. This is so that validators can still prioritise and guarantee the
          // execution of protocol transactions such as gas price adjustments, even under high
          // load.
          //
          if (execution_gas_consumed_in_current_block + transaction.execution_gas_limit >
                  chain_parameters.protocol_parameters.maximum_execution_gas_per_consensus_block &&
              execution_gas_consumed_in_data_chain_block + transaction.execution_gas_limit >
                  world_state.chain_state.CurrentVersionedParameters()
                      .maximum_guaranteed_execution_gas_per_data_chain_block) {
            receipt.status = TransactionStatus::TRANSACTION_RATE_LIMITED;
            continue;
          }

          // Then execute this transaction.
          transaction_executor->ExecuteTransaction(transaction, receipt, execution_parameters);

          // Add the consumed gas to the current gas counters.
          execution_gas_consumed_in_data_chain_block += receipt.execution_gas_consumed;
          execution_gas_consumed_in_current_block += receipt.execution_gas_consumed;

          // Update the epoch statistics with this transaction, iff it is going to be recorded.
          if (LIKELY(receipt.TransactionShouldBeRecorded())) {
            ChainStatistics& epoch_statistics = world_state.chain_state.GetCurrentEpochStatistics();
            if (LIKELY(receipt.status == TransactionStatus::SUCCESS)) {
              epoch_statistics.num_successful_transactions++;
            } else if (LIKELY(receipt.status == TransactionStatus::ERROR_REVERTED)) {
              epoch_statistics.num_reverted_transactions++;
            }
            if (transaction.value != 0) {
              epoch_statistics.num_native_transfer_transactions++;
            }
            if (UNLIKELY(transaction.nonce == 0)) {
              // This is the first transaction from this EOA.
              epoch_statistics.num_new_used_eoa_accounts++;
            }
          }
        }
      }

      if (decoded_block.data_chain_id.data_chain_owner == our_address) {
        // This was our data chain. Notify the mempool with the execution results of this data chain
        // block.
        mempool.OnOurDataChainBlockExecuted(
            mempool_execution_thread, decoded_block.data_chain_block_hash,
            decoded_block.encoded_transaction_bundles, decoded_block.transactions,
            executed_block.transaction_receipts);
      }
    });

    // We tick the mempool after every data chain block to regularly make sure it has the chance to
    // create a new data chain block if needed.
    mempool.TickExecutionCore(mempool_execution_thread, world_state, false);
  }

  void ProcessInput(LedgerBlockStarted& message) {
    // Update our current block number (for the validate stage to read).
    current_block_number = message.consensus_block.block_number;

    // Remember the total number of accounts before this block was executed.
    total_num_accounts_before_current_block =
        world_state.singleton_state.GetWithoutModifyingDatabase({})->GetTotalNumAccounts();

    // Load the execution gas price for this next block.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            message.consensus_block.block_number);
    uint256 gas_price;
    if (current_gas_price_in_epoch &&
        message.consensus_block.timestamp < current_gas_price_in_epoch->second +
                versioned_parameters.gas_price_update_interval_ms) {
      // We only update the gas price every N milliseconds, as the call to `GetCurrentGasPrice` is
      // relatively expensive. Re-use the last checked gas price.
      gas_price = current_gas_price_in_epoch->first;
    } else {
      // We need a new gas price, see if we should load it dynamically from the node committee
      // contract.
      if (versioned_parameters.enable_dynamic_gas_price) {
        gas_price =
            NodeCommitteeContract::GetCurrentGasPrice(versioned_parameters, *transaction_executor);
        world_state.chain_state.GetGasPriceOracle().SetGasPriceForNextBlock(gas_price);
      } else {
        gas_price = versioned_parameters.base_execution_gas_price;
      }

      // And update that we have loaded a new gas price.
      current_gas_price_in_epoch.emplace(gas_price, message.consensus_block.timestamp);
    }

    // Update the block data in the chain state.
    world_state.chain_state.SetBlock(message.consensus_block, gas_price);

    // Tick the execution world state.
    world_state.Tick(storage_database, message.consensus_block);
  }

  void ProcessInput(LedgerBlockFinished& message) {
    num_finished_blocks_in_epoch++;

    // Add the latency sample for the execution.
    message.latency_metrics.time_finished_executing = RealClock::now();

    // Add the execution gas price that the block we just executed had.
    message.execution_gas_price = world_state.chain_state.GetGasPriceOracle().ExecutionGasPrice();

    // Add to the rewards from the current epoch.
    uint256 rewards_from_block = world_state.chain_state.GetGasPriceOracle().ExecutionGasPrice() *
        execution_gas_consumed_in_current_block;
    rewards_paid_in_current_epoch += rewards_from_block;

    // Add the gas consumed to the epoch statistics.
    ChainStatistics& epoch_statistics = world_state.chain_state.GetCurrentEpochStatistics();
    epoch_statistics.num_gas_units_spent += execution_gas_consumed_in_current_block;
    epoch_statistics.gas_fee_spent += rewards_from_block;

    // And add any accounts created during this block to the epoch statistics.
    std::uint64_t num_accounts_after_block =
        world_state.singleton_state.GetWithoutModifyingDatabase({})->GetTotalNumAccounts();
    RELEASE_ASSERT(num_accounts_after_block >= total_num_accounts_before_current_block);
    epoch_statistics.num_accounts_added +=
        num_accounts_after_block - total_num_accounts_before_current_block;

    // And send the current epoch statistics to the history stage.
    message.cumulative_epoch_statistics = epoch_statistics;

    if (chain_parameters.protocol_parameters.IsLastBlockInEpoch(message.block_number)) {
      // Calculate the epoch number which we have just finished.
      EpochNumber finished_epoch_number =
          chain_parameters.protocol_parameters.GetBlockEpochNumber(message.block_number);

      // When an epoch ends, we first finalise the "FUTURE" epoch in the node committee interface,
      // and then move to the "NEXT" epoch. The "FUTURE" epoch is the epoch after the next one.
      message.privileged_transactions.emplace_back(
          NodeCommitteeFinaliseEpoch(finished_epoch_number + 2));

      // Then move to the next epoch, which will process the rewards from the gas spent in this
      // epoch.
      message.privileged_transactions.emplace_back(
          NodeCommitteeMoveToNextEpoch(rewards_paid_in_current_epoch));

      // And reset the counters for the epoch.
      rewards_paid_in_current_epoch = {};
      num_finished_blocks_in_epoch = 0;
      current_gas_price_in_epoch.reset();
    }

    if (chain_parameters.local_parameters.enable_historical_state_indices) {
      // The node is configured to index historical state, so we need to add all committed writes
      // made in this block into the history data. Flush these writes out of the transaction
      // executor, after executing the transactions above.
      message.block_writes.emplace(transaction_executor->FlushBlockWrites());
    }

    if (chain_parameters.protocol_parameters.BlockShouldContainSnapshot(message.block_number)) {
      // At periodic blocks, we include a state snapshot of the world state. Add the snapshot hash
      // to the message.
      message.execution_state_snapshot = world_state.TakeSnapshot(storage_database);
    }

    // After every block, we include the ice operation hash as a best-effort detection of
    // divergences between Ice snapshots.
    message.ice_operation_sequence_hash = world_state.GetIceOperationSequenceHash();

    // Reset the gas consumed in this block
    execution_gas_consumed_in_current_block = 0;

    // Notify the mempool that this block has finished executing.
    mempool.LedgerBlockExecuted(mempool_execution_thread, message.block_number);
  }

  void ProcessInput(EpochFinishedMessage&) {
    // The execution stage doesn't need to respond to an epoch finishing.
  }

  void ProcessInput(ShutdownPipeline&) {
    // The execution stage doesn't need to respond to a shutdown.
  }

  history::PrivilegedTransactionReceipt
  NodeCommitteeMoveToNextEpoch(const uint256& rewards_paid_in_epoch) {
    // Call the enshrined transaction to move to the next epoch.
    return NodeCommitteeContract::MoveToNextEpoch(*transaction_executor, rewards_paid_in_epoch);
  }

  history::PrivilegedTransactionReceipt
  NodeCommitteeFinaliseEpoch(EpochNumber epoch_number_being_finalised) {
    // Finalise the "FUTURE" epoch in the node committee contract.
    auto privileged_receipt = NodeCommitteeContract::FinaliseEpoch(*transaction_executor);

    // And then collect the nodes for this "FUTURE" epoch which we have just finalised.
    auto finalised_nodes = NodeCommitteeContract::GetFinalisedNodes(
        *transaction_executor, NodeCommitteeContract::EpochStatus::FUTURE);

    // Output these nodes in an output op.
    output_op_queue.enqueue(BackendFinalisedEpochOp{epoch_number_being_finalised,
                                                    std::move(finalised_nodes.epoch_nodes),
                                                    std::move(finalised_nodes.invalid_nodes)});

    return privileged_receipt;
  }

  void DisruptorYield() {
    // When there are no blocks to process, the disruptor implementation "yields" until there is.
    // The default implementation calls std::this_thread::yield, which just asks Linux if any other
    // thread is waiting.
    //
    // On the execution core, we instead use this time to do "useful" work in order to waste time.
    // We process any API tasks that require access to the world state, we run the mempool, and we
    // "pump" the ice snapshots, which runs incremental snapshotting logic to make the actual
    // TakeSnapshot faster. Note that we are still prioritising actual execution here, we are
    // running this function instead of "wasting" time waiting for more blocks.
    //
    // First run any API tasks.
    bool did_work =
        execution_task_queue.ExecutionCoreDrainTaskQueue(world_state, *transaction_executor);

    // Then pump the ice snapshot. IceDB::PumpSnapshot also does not impact the snapshot hash,
    // so nodes do not need to call it the same number of times, which is why this is safe.
    //
    // We only do this within num_blocks_to_pump_snapshot blocks of the end of the epoch, as there
    // is a better chance the slot will not be modified since.
    if (num_finished_blocks_in_epoch +
            chain_parameters.local_parameters.num_blocks_to_pump_snapshot >=
        chain_parameters.protocol_parameters.ledger_blocks_per_epoch) {
      did_work = world_state.contract_storage_state.PumpSnapshot(storage_database) || did_work;
      did_work = world_state.account_state.PumpSnapshot(storage_database) || did_work;

      if (did_work) {
        // When we are in the final blocks of the epoch, we prioritise pumping this snapshot during
        // our yield, over working through the mempool. Note that executable transactions can still
        // get submitted through the mempool during this time.
        return;
      }
    }

    // Then run the mempool.
    did_work = mempool.TickExecutionCore(mempool_execution_thread, world_state, true) || did_work;

    if (!did_work) {
      // No work was done in this yield, so actually yield the thread to avoid a hot loop.
      std::this_thread::yield();
    }
  }
};
}  // namespace somnia::backend
