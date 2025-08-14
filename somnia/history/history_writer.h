#pragma once

#include "log_bloom_filter.h"
#include "somnia/history/types.h"
#include "somnia/state/execution_state.h"
#include "somnia/state/transaction_encoding.h"
#include "state_subscriber.h"

namespace somnia::history {

// This class is told about executed transactions, and is responsible for building the
// `LedgerBlock`s given this information, as well as storing them into the storage database for the
// `history::HistoryReader` to read.
struct HistoryWriter {
  HistoryWriter(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                SharedWorldState world_state, HistoryStateSubscriber& state_subscriber,
                const LedgerBlock& starting_ledger_block);
  ~HistoryWriter();

  void LedgerBlockStarted(const ConsensusBlock& consensus_block);
  void TransactionBundleExecuted(LedgerBlockNumber ledger_block_number,
                                 ByteSpanConst encoded_transaction_bundle,
                                 Span<const TransactionView> transactions,
                                 Span<const TransactionId> transaction_ids,
                                 Span<WorldStateRecording> transaction_recordings,
                                 Span<TransactionReceipt> transaction_receipts);
  LedgerBlock
  LedgerBlockFinished(const ConsensusBlock& consensus_block,
                      ice::IceOperationSequenceHash ice_operation_sequence_hash,
                      Optional<Hash> execution_state_snapshot, uint256 execution_gas_price,
                      Optional<WorldStateBlockWrites> block_writes,
                      const ChainStatistics& cumulative_epoch_statistics,
                      std::vector<PrivilegedTransactionReceipt> privileged_transactions);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  SharedWorldState world_state;
  HistoryStateSubscriber& state_subscriber;
  LogBloomFilter log_bloom_filter{storage_database};
  const VersionedProtocolParameters* current_versioned_parameters = nullptr;
  LedgerBlock last_finished_ledger_block;
  std::uint64_t num_paid_transactions_in_current_ledger_block = 0;
  std::uint64_t num_logs_in_current_ledger_block = 0;
  std::uint64_t cumulative_execution_gas_limit_in_current_ledger_block = 0;
  std::uint64_t cumulative_execution_gas_used_in_current_ledger_block = 0;
  std::vector<smash::LazilyDeserialised<HistoricalTransactionBundle>>
      transaction_bundles_in_current_block;
  std::vector<TransactionId> paid_transaction_ids_in_current_ledger_block;
  smash::CanonicalSmashEncoder receipt_data_for_current_ledger_block;
};

}  // namespace somnia::history