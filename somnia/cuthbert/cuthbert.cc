#include "somnia/cuthbert/cuthbert.h"

#include "somnia/cuthbert/cuthbert_database.h"
#include "somnia/cuthbert/cuthbert_executor.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/json_encoding.h"

namespace somnia::cuthbert {

Cuthbert::Cuthbert(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                   const SharedWorldState& shared_world_state, bool enable_state_consistency_checks)
: chain_parameters{chain_parameters}, storage_database{storage_database} {
  // Create the historical reader, used to run a transaction executor over no world state.
  historical_reader = shared_world_state.CreateHistoricalReader(storage_database);

  // Then create the transaction executor, which is used to collect the gas difference trace for
  // each transaction.
  transaction_executor =
      std::make_unique<TransactionExecutor>(chain_parameters, *historical_reader);

  // Then create the Cuthbert executor.
  executor = std::make_unique<CuthbertExecutor>(chain_parameters);

  if (enable_state_consistency_checks) {
    // Cuthbert is being configured to check the consistency of the state across transactions.
    // Create the database to track this.
    database = std::make_unique<CuthbertDatabase>(
        chain_parameters.local_parameters.cuthbert_parameters, storage_database);
  }

  if (chain_parameters.protocol_parameters.allow_transaction_batches) {
    spdlog::fatal("Cuthbert does not currently support account link transactions.");
  }
}

Cuthbert::~Cuthbert() = default;

bool Cuthbert::StartExecutingBlock(const LedgerBlock& ledger_block,
                                   bool load_previous_block_hashes) {
  // We are executing a new block. Write the previous block(s) into the chain state.
  if (current_block) {
    // We have already executed some block. Write the previous block hash into the chain state, so
    // it is available for the next block's BLOCKHASH ops.
    execution_chain_state.SetLedgerBlockHash(current_block->consensus_block.block_number,
                                             current_block->ledger_block_hash);
  } else if (load_previous_block_hashes) {
    // This is the first block that we are executing. We need to write the previous 256 block
    // hashes into the chain state, so try and pull these out of the storage database.
    if (!LoadStartingPreviousBlockHashes(ledger_block.consensus_block.block_number)) {
      // We could not load the previous block hashes, so we cannot reliably re-execute this block.
      spdlog::warn("Cuthbert skipping block  {} as could not load the previous block hashes.",
                   ledger_block.consensus_block.block_number);
      return false;
    }
  }

  // Then load this new block into the chain state.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          ledger_block.consensus_block.block_number);
  execution_chain_state.SetBlock(
      ledger_block.consensus_block,
      GasPriceOracle::GetGasPrice(ledger_block.execution_block.execution_gas_price,
                                  versioned_parameters));
  current_block = ledger_block;
  return true;
}

bool Cuthbert::ExecuteTransaction(const TransactionId& transaction_id,
                                  const TransactionView& transaction,
                                  const TransactionReceipt& expected_receipt,
                                  const WorldStateRecording& recording, bool privileged_execution) {
  RELEASE_ASSERT(current_block);

  // Clear the transaction executor's local contract cache before every transaction, to avoid it
  // growing and to allow tests to change contract code without it being cached.
  transaction_executor->ClearLocalContractDatabaseCache();

  // Run the transaction through the gas correction tracer, in order to get the required
  // information needed to re-trace the transaction.
  api::APIGasCorrectionTracer gas_correction_trace{recording};
  {
    TransactionExecutor::ExecutionParameters execution_parameters;
    execution_parameters.transaction_tracer = gas_correction_trace;
    execution_parameters.should_simulate = true;
    execution_parameters.privileged_execution = privileged_execution;
    execution_parameters.input_recording = recording;
    execution_parameters.override_chain_state = execution_chain_state;
    TransactionReceipt re_executed_receipt;
    transaction_executor->ExecuteTransaction(transaction, re_executed_receipt,
                                             execution_parameters);

    // These receipts must match.
    if (expected_receipt != re_executed_receipt) {
      spdlog::error(
          "Cuthbert had divergent re-execution receipt for transaction {}. Expected\n{}\n"
          "re-executed\n{}.",
          transaction_id, expected_receipt, re_executed_receipt);
      return false;
    }
  }

  LOG_TRACE("PRE: {}", json::SerialiseJSONPretty(gas_correction_trace.pre_state));
  LOG_TRACE("POST: {}", json::SerialiseJSONPretty(gas_correction_trace.post_state));
  LOG_TRACE("GAS: {}", json::SerialiseJSONPretty(gas_correction_trace.call_frame_gas_corrections));

  // After building the gas divergence trace, we apply the pre-state to the Cuthbert database,
  // to make sure its reading data which is consistent with the current world state. We only do this
  // if the state consistency checks have been enabled (and the database is therefore created).
  if (database && !database->ApplyTransactionDiff(transaction_id, gas_correction_trace)) {
    spdlog::error("Cuthbert failed to apply transaction diff to the database for transaction {}",
                  transaction_id);
    return false;
  }

  // We then run the transaction through the Cuthbert executor, which makes sure the
  // post-state is correctly executed from the transaction and the pre-state.
  if (!executor->ExecuteTransaction(transaction_id, *current_block, transaction, expected_receipt,
                                    gas_correction_trace, execution_chain_state.GetBlockHashStore(),
                                    privileged_execution)) {
    spdlog::error("Cuthbert failed to execute transaction {}", transaction_id);
    return false;
  }

  return true;
}

bool Cuthbert::LoadStartingPreviousBlockHashes(LedgerBlockNumber ledger_block_number) {
  // Calculate the first block number that we need to load.
  LedgerBlockNumber first_old_block_number =
      ledger_block_number > 257 ? ledger_block_number - 257 : 0;

  // Then try and load each block hash.
  for (LedgerBlockNumber block_number = first_old_block_number; block_number < ledger_block_number;
       block_number++) {
    Optional<Hash> block_hash = storage_database.GetSmashData<Hash>(
        StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, block_number));
    if (!block_hash) {
      // We do not locally have this block, so cannot load the previous block hashes.
      return false;
    }

    // Set this block hash into the chain state.
    execution_chain_state.SetLedgerBlockHash(block_number, *block_hash);
  }

  return true;
}

}  // namespace somnia::cuthbert