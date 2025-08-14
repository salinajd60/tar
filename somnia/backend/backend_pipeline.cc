#include "backend_pipeline.h"
#include "decode_stage.h"
#include "execute_stage.h"
#include "history_stage.h"
#include "somnia/backend/common.h"
#include "somnia/lib/common_basic.h"
#include "validate_stage.h"

namespace somnia::backend {

inline GaugeMetric<std::uint64_t> kBackendPipelineRingBufferSizeCompressed{
    "backend_pipeline_ring_buffer_size", {{"type", "compressed"}}};
inline GaugeMetric<std::uint64_t> kBackendPipelineRingBufferSizeTransactions{
    "backend_pipeline_ring_buffer_size", {{"type", "transactions"}}};
inline GaugeMetric<std::uint64_t> kBackendPipelineRingBufferSizeReceipts{
    "backend_pipeline_ring_buffer_size", {{"type", "receipts"}}};
inline GaugeMetric<std::uint64_t> kBackendPipelineRingBufferConsumableExecution{
    "backend_pipeline_ring_buffer_size", {{"type", "consumable_execution"}}};
inline GaugeMetric<std::uint64_t> kBackendPipelineRingBufferConsumableHistory{
    "backend_pipeline_ring_buffer_size", {{"type", "consumable_history"}}};
inline GaugeMetric<std::uint64_t> kBackendPipelineNumInFlightBlocks{
    "backend_pipeline_num_inflight_blocks"};

BackendPipeline::BackendPipeline(const ChainParameters& chain_parameters,
                                 StorageDatabase& storage_database,
                                 history::HistoryStateSubscriber& history_state_subscriber,
                                 ExecutionTaskQueue& execution_task_queue,
                                 mempool::Mempool& mempool, const Address& our_address,
                                 const LedgerBlock& starting_ledger_block, WorldState& world_state,
                                 std::size_t ring_size_bytes)
: compressed_disruptor{ring_size_bytes}
, transaction_disruptor{ring_size_bytes}
, receipt_disruptor{ring_size_bytes}
, current_ledger_block_number{starting_ledger_block.consensus_block.block_number} {
  // Create the stages.
  decode_stage =
      std::make_unique<DecodeStage>(chain_parameters, compressed_disruptor, transaction_disruptor);
  validate_stage = std::make_unique<ValidateStage>(chain_parameters, mempool, transaction_disruptor,
                                                   world_state, *this);
  execute_stage = std::make_unique<ExecuteStage>(
      chain_parameters, storage_database, execution_task_queue, mempool, our_address,
      output_op_queue, transaction_disruptor, receipt_disruptor, starting_ledger_block, world_state,
      *validate_stage);
  history_stage = std::make_unique<HistoryStage>(
      chain_parameters, storage_database, world_state, history_state_subscriber, output_op_queue,
      transaction_disruptor, receipt_disruptor, starting_ledger_block, *execute_stage);

  // Then start the stages.
  decode_stage->Start();
  validate_stage->Start();
  execute_stage->Start();
  history_stage->Start();
}

BackendPipeline::~BackendPipeline() {
  // Schedule a shutdown message to know when the pipeline has been fully flushed.
  compressed_disruptor.GetProducer().BlockingQueueObject(ShutdownPipeline{});

  // Then wait until the history stage has processed this message, which means all data currently in
  // the pipeline has been fully processed.
  while (!history_stage->HistoryStageHasReceivedShutdownMessage()) {
    std::this_thread::yield();
  }

  // Stop all of the consumers in each of the disruptors.
  compressed_disruptor.StopConsumers();
  transaction_disruptor.StopConsumers();
  receipt_disruptor.StopConsumers();

  // Then stop all of the background threads of all stages in reverse order of dependency.
  history_stage->Stop();
  execute_stage->Stop();
  validate_stage->Stop();
  decode_stage->Stop();

  // Then destroy all the stages.
  history_stage.reset();
  execute_stage.reset();
  validate_stage.reset();
  decode_stage.reset();
}

void BackendPipeline::AddLedgerBlockStarted(ConsensusBlock consensus_block) {
  // Start this block.
  current_ledger_block_number = consensus_block.block_number;
  LedgerBlockStarted message{std::move(consensus_block)};
  compressed_disruptor.GetProducer().BlockingQueueObject(std::move(message));
}

void BackendPipeline::AddDataChainBlock(DataChainId data_chain_id,
                                        const Hash& data_chain_block_hash,
                                        FrontendResources data_chain_block_resources,
                                        ByteSpanConst block_data) {
  // Add this as a compressed block, to be sent to the decode stage.
  compressed_disruptor.GetProducer().BlockingAllocateObject(
      [&](auto& output_message, disruptor::DisruptorSlabAllocator& allocator) {
        // Create the compressed data chain block message, copying the block data onto the
        // disruptor.
        CompressedDataChainBlock message;
        message.data_chain_id = data_chain_id;
        message.data_chain_block_hash = data_chain_block_hash;
        message.data_chain_block_resources = data_chain_block_resources;
        message.data_chain_block_data.assign(allocator, block_data);
        output_message = std::move(message);
      });
}

void BackendPipeline::AddLedgerBlockFinished() {
  LedgerBlockFinished message;
  message.block_number = current_ledger_block_number;
  message.latency_metrics.time_added_to_pipeline = RealClock::now();
  compressed_disruptor.GetProducer().BlockingQueueObject(message);
}

void BackendPipeline::EpochFinished(EpochNumber epoch_number) {
  compressed_disruptor.GetProducer().BlockingQueueObject(EpochFinishedMessage{epoch_number});
}

void BackendPipeline::UpdateMetrics() {
  kBackendPipelineRingBufferSizeCompressed.Set(compressed_disruptor.GetNumUsedBytesInRingBuffer());
  kBackendPipelineRingBufferSizeTransactions.Set(
      transaction_disruptor.GetNumUsedBytesInRingBuffer());
  kBackendPipelineRingBufferSizeReceipts.Set(receipt_disruptor.GetNumUsedBytesInRingBuffer());
  kBackendPipelineRingBufferConsumableExecution.Set(
      execute_stage->GetTransactionConsumer().GetNumConsumableBytes());
  kBackendPipelineRingBufferConsumableHistory.Set(
      history_stage->GetTransactionConsumer().GetNumConsumableBytes());
  kBackendPipelineNumInFlightBlocks.Set(
      static_cast<std::int64_t>(current_ledger_block_number) -
      static_cast<std::int64_t>(history_stage->GetLastFinishedLedgerBlockNumber()));
}

LedgerBlockNumber BackendPipeline::GetExecuteStageBlockNumber() {
  return execute_stage->GetCurrentBlockNumber();
}

}  // namespace somnia::backend