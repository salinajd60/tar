#pragma once

#include "somnia/data_chains/data_chain_id.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/history/types.h"
#include "somnia/lib/common.h"
#include "somnia/state/block.h"
#include "somnia/state/transaction_batch.h"

namespace somnia::backend {

struct BackendSampledLatency {
  Optional<RealClock::time_point> time_added_to_pipeline;
  Optional<RealClock::time_point> time_finished_decoding;
  Optional<RealClock::time_point> time_finished_validating;
  Optional<RealClock::time_point> time_finished_executing;
  Optional<RealClock::time_point> time_finished_history;
};

struct LedgerBlockStarted {
  ConsensusBlock consensus_block;
};

struct LedgerBlockFinished {
  LedgerBlockNumber block_number;
  BackendSampledLatency latency_metrics;
  // This is filled in every block.
  Optional<ice::IceOperationSequenceHash> ice_operation_sequence_hash;
  // This is filled in in periodic block numbers.
  Optional<Hash> execution_state_snapshot;
  // The gas price when the block was executed.
  Optional<uint256> execution_gas_price;
  // This contains all writes made during this block. It is only filled in if
  // `enable_historical_state_indices` is true.
  Optional<WorldStateBlockWrites> block_writes;
  // This contains any non-simulated protocol-level privileged transactions that were executed at
  // the end of this block, for example moving to the next epoch in the node committee contract.
  std::vector<history::PrivilegedTransactionReceipt> privileged_transactions;
  ChainStatistics cumulative_epoch_statistics;
};

// We send a message to signify that an epoch has finished, so that it can be ordered with the
// blocks being created. Note that this is different to the final block in an epoch being processed,
// as the consensus manager still waits for the finalised network receipt before it declares an
// epoch to be finished.
struct EpochFinishedMessage {
  EpochNumber epoch_number;
};

// When the backend pipeline gets destroyed, we flush all data currently in the pipeline fully
// through the entire pipeline, instead of shutting down each stage with pending data left. This is
// due to blocking dependencies between each stage which can block shutdown. On destruction, we send
// this message through the pipeline to know when it has finished.
struct ShutdownPipeline {};

// There are three disruptors, each one containing differently sized information about transactions
// as they flow through the backend.
//
// 1. Compressed disruptor. This is the input disruptor, and holds the compressed data chain block
//    bytes, to be decompressed.
//
// 2. Transaction disruptor. This contains the transactions from each data chain block, as well as
//    ordering information about the relevent blocks.
//
// 3. Receipt disruptor. This disruptor contains the transaction receipts for each of the
//    transactions in the transaction disruptor, in the same order.
//
struct CompressedDataChainBlock {
  DataChainId data_chain_id;
  Hash data_chain_block_hash;
  FrontendResources data_chain_block_resources;
  DynamicSlab<std::uint8_t> data_chain_block_data;
};
using CompressedDisruptor = disruptor::DynamicDisruptor<
    std::variant<CompressedDataChainBlock, LedgerBlockStarted, LedgerBlockFinished,
                 EpochFinishedMessage, ShutdownPipeline>>;

struct DecodedDataChainBlock {
  DataChainId data_chain_id;
  Hash data_chain_block_hash;

  // These are the encoded transactions in the data chain block. They are smash encoded byte spans.
  DynamicSlab<std::uint8_t> encoded_transaction_bundles;

  // These are the transaction atoms which need to be executed in this data chain block, for all
  // included transactions. These are only filled in during validation.
  DynamicSlab<TransactionView> transactions;

  // These are the transaction IDs for each transaction. These are only filled in during validation.
  DynamicSlab<Hash> transaction_ids;

  // This is set by the validation stage.
  Optional<bool> validate_result;
};
using TransactionDisruptor = disruptor::DynamicDisruptor<
    std::variant<DecodedDataChainBlock, LedgerBlockStarted, LedgerBlockFinished,
                 EpochFinishedMessage, ShutdownPipeline>>;

struct ExecutedDataChainBlock {
  // These are the receipts after executing the transactions.
  DynamicSlab<TransactionReceipt> transaction_receipts;

  // These will contain the recording for each transaction. This is only filled in if
  // `enable_historical_state_indices` is true.
  DynamicSlab<WorldStateRecording> transaction_recordings;
};
using ReceiptDisruptor = disruptor::DynamicDisruptor<ExecutedDataChainBlock>;

// Each stage can then output operations to the owner of the backend pipeline.
struct BackendLedgerBlockFinishedOp {
  LedgerBlock ledger_block;
  // This is the full latency this block had in the backend, including being queued behind other
  // blocks.
  RealClock::duration backend_latency;
};

struct BackendFinalisedEpochOp {
  EpochNumber epoch_number;
  std::vector<EpochNode> nodes_in_epoch;
  std::vector<Address> invalid_nodes_in_epoch;
};

struct BackendEpochFinishedOp {
  EpochNumber epoch_number;
  Hash final_ledger_block_hash;
};

using BackendOutputOp =
    std::variant<BackendLedgerBlockFinishedOp, BackendFinalisedEpochOp, BackendEpochFinishedOp>;

}  // namespace somnia::backend