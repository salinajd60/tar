#pragma once

#include "somnia/backend/common.h"
#include "somnia/backend/execute_stage.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/data_chains/data_chain_id.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/history/history_writer.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"
#include "somnia/state/block.h"
#include "somnia/state/transaction.h"

#include <optional>

namespace somnia::backend {

static std::vector<std::uint64_t> kLatencyBuckets = {10000,      100000,     1000000,    10000000,
                                                     100000000,  300000000,  500000000,  1000000000,
                                                     3000000000, 5000000000, 15000000000};
inline HistogramMetric<std::uint64_t> kBackendPipelineLatencyTotal{
    "backend_pipeling_latency_ns", {{"stage", "total"}}, kLatencyBuckets};
inline HistogramMetric<std::uint64_t> kBackendPipelineLatencyDecode{
    "backend_pipeling_latency_ns", {{"stage", "decode"}}, kLatencyBuckets};
inline HistogramMetric<std::uint64_t> kBackendPipelineLatencyValidate{
    "backend_pipeling_latency_ns", {{"stage", "validate"}}, kLatencyBuckets};
inline HistogramMetric<std::uint64_t> kBackendPipelineLatencyExecute{
    "backend_pipeling_latency_ns", {{"stage", "execute"}}, kLatencyBuckets};
inline HistogramMetric<std::uint64_t> kBackendPipelineLatencyHistory{
    "backend_pipeling_latency_ns", {{"stage", "history"}}, kLatencyBuckets};

struct HistoryStage {
  HistoryStage(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
               SharedWorldState world_state,
               history::HistoryStateSubscriber& history_state_subscriber,
               moodycamel::ConcurrentQueue<BackendOutputOp>& output_op_queue,
               TransactionDisruptor& transaction_disruptor, ReceiptDisruptor& receipt_disruptor,
               const LedgerBlock& starting_ledger_block, ExecuteStage& execute_stage)
  : chain_parameters{chain_parameters}
  , storage_database{storage_database}
  , world_state{world_state}
  , output_op_queue{output_op_queue}
  , transaction_consumer{transaction_disruptor.CreateConsumer("history_transaction_consumer", true)}
  , receipt_consumer{receipt_disruptor.CreateConsumer("history_receipt_consumer", true)}
  , history_writer{chain_parameters, storage_database, world_state, history_state_subscriber,
                   starting_ledger_block}
  , last_finished_ledger_block_number{starting_ledger_block.consensus_block.block_number}
  , last_finished_ledger_block_hash{starting_ledger_block.ledger_block_hash} {
    // Make the history consumer dependent on the execution consumer finishing execution.
    transaction_consumer.AddDependency(execute_stage.GetTransactionConsumer());
  }

  void Start() {
    background_thread =
        std::make_unique<BackgroundThread>("history_stage", [this](const IsRunningFlag& running) {
          while (running) {
            // Process as many batches as we can, with a timeout, so that we can process any state
            // reader requests, even if we are not processing any batches.
            transaction_consumer.BlockingDequeueObjects(
                [&](auto& message) { Match(message, [&](auto& m) { ProcessInput(m); }); },
                std::chrono::milliseconds(5));
          }
        });
  }

  void Stop() {
    background_thread.reset();
  }

  TransactionDisruptor::Consumer& GetTransactionConsumer() {
    return transaction_consumer;
  }

  LedgerBlockNumber GetLastFinishedLedgerBlockNumber() const {
    return last_finished_ledger_block_number;
  }

  bool HistoryStageHasReceivedShutdownMessage() const {
    return received_shutdown_message;
  }

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  SharedWorldState world_state;
  moodycamel::ConcurrentQueue<BackendOutputOp>& output_op_queue;
  TransactionDisruptor::Consumer& transaction_consumer;
  ReceiptDisruptor::Consumer& receipt_consumer;
  history::HistoryWriter history_writer;
  Optional<ConsensusBlock> current_consensus_block;
  std::atomic<LedgerBlockNumber> last_finished_ledger_block_number;
  Hash last_finished_ledger_block_hash;
  std::atomic_bool received_shutdown_message = false;
  std::unique_ptr<BackgroundThread> background_thread;

  void ProcessInput(DecodedDataChainBlock& decoded_block) {
    DEBUG_ASSERT(current_consensus_block);

    // This data chain block has been executed, and the transaction receipts have been placed
    // onto the receipt disruptor. Dequeue the receipts.
    receipt_consumer.BlockingDequeueSingleObject([&](ExecutedDataChainBlock& executed_block) {
      DEBUG_ASSERT(decoded_block.transactions.size() == executed_block.transaction_receipts.size());

      // And notify the history writer about each executed transaction bundle.
      smash::SmashDecoder transaction_bundle_decoder{decoded_block.encoded_transaction_bundles};
      ByteSpanConst encoded_transaction_bundle;
      std::uint64_t num_decoded_transactions = 0;
      while (transaction_bundle_decoder.TryRead(encoded_transaction_bundle)) {
        // Find the number of transactions in this transaction bundle.
        std::size_t num_transactions =
            TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle);

        // Then find the span of transactions, and receipts, for this encoded bundle.
        std::uint64_t first_transaction_index = num_decoded_transactions;
        RELEASE_ASSERT(first_transaction_index + num_transactions <=
                       executed_block.transaction_receipts.size());
        Span<TransactionView> transactions(&decoded_block.transactions[first_transaction_index],
                                           num_transactions);
        Span<TransactionId> transaction_ids(&decoded_block.transaction_ids[first_transaction_index],
                                            num_transactions);
        Span<WorldStateRecording> transaction_recordings;
        if (chain_parameters.local_parameters.enable_tracing_support) {
          // The recordings were only written if tracing is enabled.
          transaction_recordings = {&executed_block.transaction_recordings[first_transaction_index],
                                    num_transactions};
        }
        Span<TransactionReceipt> transaction_receipts(
            &executed_block.transaction_receipts[first_transaction_index], num_transactions);
        num_decoded_transactions += num_transactions;

        // And notify the history writer about this transaction bundle.
        history_writer.TransactionBundleExecuted(
            current_consensus_block->block_number, encoded_transaction_bundle, transactions,
            transaction_ids, transaction_recordings, transaction_receipts);
      }
      RELEASE_ASSERT(num_decoded_transactions == decoded_block.transactions.size());
    });
  }

  void ProcessInput(LedgerBlockStarted& message) {
    // Set the current block data.
    RELEASE_ASSERT(!current_consensus_block);
    current_consensus_block = message.consensus_block;

    // And notify the history writer.
    history_writer.LedgerBlockStarted(message.consensus_block);
  }

  void ProcessInput(LedgerBlockFinished& message) {
    RELEASE_ASSERT(current_consensus_block);
    LedgerBlock ledger_block = history_writer.LedgerBlockFinished(
        *current_consensus_block, message.ice_operation_sequence_hash.value_checked(),
        message.execution_state_snapshot, message.execution_gas_price.value_checked(),
        std::move(message.block_writes), message.cumulative_epoch_statistics,
        std::move(message.privileged_transactions));

    // Add the history latency metrics.
    message.latency_metrics.time_finished_history = RealClock::now();

    // And add the latency measurements.
    kBackendPipelineLatencyTotal.Observe(
        DurationToUnixNanos(RealClock::now() - *message.latency_metrics.time_added_to_pipeline));
    kBackendPipelineLatencyDecode.Observe(
        DurationToUnixNanos(*message.latency_metrics.time_finished_decoding -
                            *message.latency_metrics.time_added_to_pipeline));
    kBackendPipelineLatencyValidate.Observe(
        DurationToUnixNanos(*message.latency_metrics.time_finished_validating -
                            *message.latency_metrics.time_finished_decoding));
    kBackendPipelineLatencyExecute.Observe(
        DurationToUnixNanos(*message.latency_metrics.time_finished_executing -
                            *message.latency_metrics.time_finished_validating));
    kBackendPipelineLatencyHistory.Observe(
        DurationToUnixNanos(*message.latency_metrics.time_finished_history -
                            *message.latency_metrics.time_finished_executing));

    // Notify the output that this ledger block has finished.
    RealClock::duration block_latency =
        RealClock::now() - message.latency_metrics.time_added_to_pipeline.value_checked();
    output_op_queue.enqueue(BackendLedgerBlockFinishedOp{ledger_block, block_latency});

    // And update the last finished ledger block.
    last_finished_ledger_block_number = ledger_block.consensus_block.block_number;
    last_finished_ledger_block_hash = ledger_block.ledger_block_hash;
    current_consensus_block.reset();
  }

  void ProcessInput(EpochFinishedMessage& message) {
    // Output an operation containing the finished epoch and the last ledger block hash. This lets
    // the user of the backend pipeline process the epoch finishing in order with each block
    // finishing.
    RELEASE_ASSERT(
        chain_parameters.protocol_parameters.IsLastBlockInEpoch(last_finished_ledger_block_number));
    RELEASE_ASSERT(message.epoch_number ==
                   chain_parameters.protocol_parameters.GetBlockEpochNumber(
                       last_finished_ledger_block_number));
    output_op_queue.enqueue(
        BackendEpochFinishedOp{message.epoch_number, last_finished_ledger_block_hash});
  }

  void ProcessInput(ShutdownPipeline&) {
    RELEASE_ASSERT(!received_shutdown_message);
    received_shutdown_message = true;
  }
};

}  // namespace somnia::backend