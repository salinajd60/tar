#pragma once

#include "somnia/api/tracing/api_gas_correction_tracer.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/history/history_reader.h"
#include "somnia/lib/common.h"
#include "somnia/state/transaction.h"

namespace somnia::cuthbert {

// Cuthbert is an alternative "naive" implementation of Somnia's transaction execution semantics,
// using third party libraries and with zero optimisations. We run transactions through this
// completely separate implementation, and compare the outputs to Somnia, to make sure Somnia is
// executing transactions correctly, and to the EVM specification.
//
// Somnia does not semantically change the output or state side effects of any EVM operations, but
// it does alter the gas usage of some operations. Cuthbert is given an `APIGasCorrectionTracer`
// trace output which tells it how to _gas correct_ any modified operations, but this only impacts
// the gas usage of each op. The output or semantic behaviour of each EVM op is unchanged.
//
// Cuthbert uses the `evmone` EVM library, with a naive in-memory implementation of a snapshottable
// database.
struct Cuthbert {
  Cuthbert(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
           const SharedWorldState& shared_world_state, bool enable_state_consistency_checks);
  ~Cuthbert();

  // The caller must call `StartExecutingBlock`, followed by `ExecuteTransaction` on all
  // transactions in the block, including priveleged transactions. If `StartExecutingBlock` returns
  // false, this block cannot be executed due to missing previous block hashes. The caller should
  // try future blocks in this case. If `ExecuteTransaction` returns false, a divergence has been
  // detected.
  NO_DISCARD bool StartExecutingBlock(const LedgerBlock& ledger_block,
                                      bool load_previous_block_hashes = true);
  NO_DISCARD bool ExecuteTransaction(const TransactionId& transaction_id,
                                     const TransactionView& transaction,
                                     const TransactionReceipt& expected_receipt,
                                     const WorldStateRecording& recording,
                                     bool privileged_execution);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ExecutionChainState execution_chain_state{chain_parameters};
  std::unique_ptr<WorldStateHistoricalReader> historical_reader;
  std::unique_ptr<TransactionExecutor> transaction_executor;
  std::unique_ptr<struct CuthbertExecutor> executor;
  std::unique_ptr<struct CuthbertDatabase> database;
  Optional<LedgerBlock> current_block;

  void AboutToExecuteInBlock(const LedgerBlock& ledger_block, bool force_execution);
  bool LoadStartingPreviousBlockHashes(LedgerBlockNumber ledger_block_number);
};

}  // namespace somnia::cuthbert