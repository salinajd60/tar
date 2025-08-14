#pragma once

#include "common.h"
#include "somnia/data_chains/data_chain_id.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/execution/execution_task_queue.h"
#include "somnia/history/state_subscriber.h"
#include "somnia/lib/blocking_mpmc_queue.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/mempool/mempool.h"

namespace somnia::backend {

struct BackendPipelineInterface {
  // Gets the block number that is currently being executed by the execute stage.
  virtual LedgerBlockNumber GetExecuteStageBlockNumber() = 0;
};

struct BackendPipeline : BackendPipelineInterface {
  BackendPipeline(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                  history::HistoryStateSubscriber& history_state_subscriber,
                  ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
                  const Address& our_address, const LedgerBlock& starting_ledger_block,
                  WorldState& world_state, std::size_t ring_size_bytes);
  virtual ~BackendPipeline();

  void AddLedgerBlockStarted(ConsensusBlock consensus_block);
  void AddDataChainBlock(DataChainId data_chain_id, const Hash& data_chain_block_hash,
                         FrontendResources data_chain_block_resources, ByteSpanConst block_data);
  void AddLedgerBlockFinished();
  void EpochFinished(EpochNumber epoch_number);

  template <typename Func>
  void FlushOutputOps(Func&& func) {
    BackendOutputOp op;
    while (output_op_queue.try_dequeue(op)) {
      func(std::move(op));
    }
  }

  void UpdateMetrics();

  virtual LedgerBlockNumber GetExecuteStageBlockNumber() override;

private:
  moodycamel::ConcurrentQueue<BackendOutputOp> output_op_queue;
  CompressedDisruptor compressed_disruptor;
  TransactionDisruptor transaction_disruptor;
  ReceiptDisruptor receipt_disruptor;
  std::unique_ptr<struct DecodeStage> decode_stage;
  std::unique_ptr<struct ValidateStage> validate_stage;
  std::unique_ptr<struct ExecuteStage> execute_stage;
  std::unique_ptr<struct HistoryStage> history_stage;
  LedgerBlockNumber current_ledger_block_number;
};

}  // namespace somnia::backend