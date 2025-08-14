#include "somnia/history/history_writer.h"

namespace somnia::history {

inline PerEnumMetric<TransactionStatus, ThreadUnsafeCounterMetric<std::uint64_t>>
    kExecutedTransactionStatusMetric{"transaction_statuses"};
inline GaugeMetric<std::uint64_t> kLedgerBlockNumber{"ledger_block_number"};
inline GaugeMetric<std::uint64_t> kCurrentGasPrice{"execution_gas_price"};
inline std::vector<std::uint64_t> kGasBuckets = {
    10000,     100000,     1000000,    5000000,    10000000,    50000000,   100000000,
    500000000, 1000000000, 3000000000, 8000000000, 10000000000, 20000000000};
inline HistogramMetric<std::uint64_t> kValidationGasLimitPerBlock{
    "validation_gas_limit_per_block", {}, kGasBuckets};
inline HistogramMetric<std::uint64_t> kExecutionGasLimitPerBlock{
    "execution_gas_limit_per_block", {}, kGasBuckets};
inline HistogramMetric<std::uint64_t> kExecutionGasUsedPerBlock{
    "execution_gas_used_per_block", {}, kGasBuckets};
inline ThreadUnsafeCounterMetric<std::uint64_t> kTotalValidationGasLimit{
    "total_validation_gas_limit_executed", {}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kTotalExecutionGasLimit{
    "total_execution_gas_limit_executed", {}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kTotalExecutionGasUsed{
    "total_execution_gas_used_executed", {}};
inline HistogramMetric<std::uint64_t> kBlockTimeIntervalMs{
    "block_time_interval_ms",
    {},
    {10, 50, 75, 100, 200, 300, 500, 750, 1000, 2000, 5000, 10000, 40000}};
inline HistogramMetric<std::uint64_t> kDataChainBlocksPerBlock{
    "data_chain_blocks_per_block", {}, {1, 3, 5, 10, 15, 20, 40, 60, 80, 100, 150, 200, 500, 1000}};

HistoryWriter::HistoryWriter(const ChainParameters& chain_parameters,
                             StorageDatabase& storage_database, SharedWorldState world_state,
                             HistoryStateSubscriber& state_subscriber,
                             const LedgerBlock& starting_ledger_block)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, world_state{world_state}
, state_subscriber{state_subscriber}
, last_finished_ledger_block{starting_ledger_block} {
  // Add the starting block into the storage database.
  storage_database.SetSmashData(
      StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
                              starting_ledger_block.ledger_block_hash),
      starting_ledger_block);
  storage_database.SetSmashData(
      StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                             starting_ledger_block.consensus_block.block_number),
      starting_ledger_block.ledger_block_hash);

  if (starting_ledger_block.consensus_block.block_number == 0) {
    // We are starting from genesis. Add the historical ledger block into the storage database so
    // that it is available in the API (for nodes running since genesis). Note that we can do this
    // for the genesis block only as we know there are no transaction bundles in the block.
    HistoricalLedgerBlock historical_ledger_block;
    historical_ledger_block.ledger_block = starting_ledger_block;
    storage_database.SetSmashData(StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS,
                                                          starting_ledger_block.ledger_block_hash),
                                  historical_ledger_block);
  }

  // And add the starting ledger block to the chain state.
  world_state.SetFinishedLedgerBlockHash(starting_ledger_block.consensus_block.block_number,
                                         starting_ledger_block.ledger_block_hash);
}

HistoryWriter::~HistoryWriter() {
  // Flush the log bloom filter before shutting down.
  log_bloom_filter.Flush();
}

void HistoryWriter::LedgerBlockStarted(const ConsensusBlock& consensus_block) {
  // Start the block in the log bloom filter.
  log_bloom_filter.AddBlock(consensus_block.block_number);

  // And reset the transaction counts.
  num_paid_transactions_in_current_ledger_block = 0;
  num_logs_in_current_ledger_block = 0;
  cumulative_execution_gas_limit_in_current_ledger_block = 0;
  cumulative_execution_gas_used_in_current_ledger_block = 0;

  // And the transaction and receipts.
  transaction_bundles_in_current_block.clear();
  paid_transaction_ids_in_current_ledger_block.clear();
  receipt_data_for_current_ledger_block.Reset();

  // Load the versioned parameters for this block.
  current_versioned_parameters =
      &chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          consensus_block.block_number);
}

void HistoryWriter::TransactionBundleExecuted(LedgerBlockNumber ledger_block_number,
                                              ByteSpanConst encoded_transaction_bundle,
                                              Span<const TransactionView> transactions,
                                              Span<const TransactionId> transaction_ids,
                                              Span<WorldStateRecording> transaction_recordings,
                                              Span<TransactionReceipt> transaction_receipts) {
  // Count the transaction statuses.
  for (const auto& receipt : transaction_receipts) {
    kExecutedTransactionStatusMetric.Get(receipt.status).Increment();
  }

  // Find the number of transactions in this transaction bundle.
  std::size_t num_transactions =
      TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle);

  // Notify the state subscriber that this transaction bundle has finished, including all of
  // the transactions. We notify all transactions, not just the paid for ones.
  state_subscriber.HistoryThread_TransactionBundleFinished(
      transactions, transaction_ids, transaction_receipts,
      num_paid_transactions_in_current_ledger_block, num_logs_in_current_ledger_block);

  // Create the historical transaction bundle.
  static thread_local HistoricalTransactionBundle historical_bundle;
  historical_bundle.encoded_transaction_bundle.assign(encoded_transaction_bundle.begin(),
                                                      encoded_transaction_bundle.end());
  historical_bundle.transaction_receipts.clear();

  // Add the receipts, and count which transaction atoms were paid for.
  std::uint64_t num_paid_transactions = 0;
  for (std::size_t transaction_index = 0; transaction_index < num_transactions;
       transaction_index++) {
    const auto& transaction = transactions[transaction_index];
    auto& receipt = transaction_receipts[transaction_index];
    if (!receipt.TransactionShouldBeRecorded()) {
      // This transaction receipt should not be recorded as it was not paid for. Add an empty
      // transaction.
      historical_bundle.transaction_receipts.emplace_back(std::nullopt);
      continue;
    }

    // Otherwise create the historical transaction.
    HistoricalTransactionReceipt historical_transaction_receipt;
    historical_transaction_receipt.transaction_sender = transaction.from;
    historical_transaction_receipt.paid_transaction_index_in_block =
        num_paid_transactions_in_current_ledger_block;
    historical_transaction_receipt.first_log_index_in_block = num_logs_in_current_ledger_block;
    historical_transaction_receipt.cumulative_execution_gas_used_in_block =
        cumulative_execution_gas_used_in_current_ledger_block;
    if (chain_parameters.local_parameters.enable_tracing_support) {
      // This node has been configured to enable tracing, so we also add the list of recordings to
      // the historical receipt.
      RELEASE_ASSERT(transaction_index < transaction_recordings.size());
      historical_transaction_receipt.recording =
          std::move(transaction_recordings[transaction_index]);
    }

    // And add this transaction to the block counts.
    num_paid_transactions_in_current_ledger_block++;
    num_logs_in_current_ledger_block += receipt.logs.size();
    cumulative_execution_gas_used_in_current_ledger_block += receipt.execution_gas_consumed;
    cumulative_execution_gas_limit_in_current_ledger_block += transaction.execution_gas_limit;
    paid_transaction_ids_in_current_ledger_block.emplace_back(transaction_ids[transaction_index]);

    // Add the transaction receipt to the current log bloom filter.
    for (const auto& log : receipt.logs) {
      log_bloom_filter.AddKey(ledger_block_number, log.address);
      for (const auto& topic : log.topics) {
        log_bloom_filter.AddKey(ledger_block_number, topic);
      }
    }

    // And add the historical transaction to this bundle.
    historical_transaction_receipt.transaction_receipt = std::move(receipt);
    historical_bundle.transaction_receipts.emplace_back(std::move(historical_transaction_receipt));
    num_paid_transactions++;
  }

  if (num_paid_transactions == 0) {
    // All transaction receipts in this transaction should not be recorded, so we skip the
    // transaction bundle itself.
    return;
  }

  // Then find the transaction bundle ID that we use to store this transaction bundle into the
  // storage database with. This is the first 30 bytes of any of the transaction IDs.
  TransactionBundleId bundle_id =
      TransactionBundleDecoder::GetTransactionBundleIdFromTransactionId(transaction_ids[0]);

  // And create the transaction bundle pointer for this transaction bundle.
  HistoricalTransactionBundlePointer transaction_bundle_pointer;
  transaction_bundle_pointer.block_number = ledger_block_number;
  transaction_bundle_pointer.transaction_bundle_index = transaction_bundles_in_current_block.size();

  // Add the pointer into the storage database.
  if (chain_parameters.local_parameters.save_history_data) {
    storage_database.SetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_TRANSACTION_BUNDLE_POINTERS, bundle_id),
        transaction_bundle_pointer);
  }

  // And add the receipt data to the receipt commitment for this block.
  if (current_versioned_parameters
          ->use_legacy_historical_transaction_bundle_result_in_block_receipts) {
    // We need to include the `LegacyBlockReceiptTransactionBundleResult` as the committed
    // receipt data for this transaction bundle.
    LegacyBlockReceiptTransactionBundleResult legacy_bundle =
        LegacyBlockReceiptTransactionBundleResult::FromHistoricalTransactionBundleResult(
            historical_bundle, ledger_block_number, transaction_bundles_in_current_block.size());
    ByteSpanConst serialised_legacy_bundle = smash::SerialiseToBuffer(legacy_bundle);
    receipt_data_for_current_ledger_block.WriteBytes(serialised_legacy_bundle);
  } else {
    // Otherwise include the transaction receipt's committed format for each recorded receipt.
    for (std::size_t i = 0; i < historical_bundle.transaction_receipts.size(); i++) {
      if (historical_bundle.transaction_receipts[i]) {
        historical_bundle.transaction_receipts[i]->transaction_receipt.EncodeCommittedReceiptData(
            transaction_ids[i], receipt_data_for_current_ledger_block);
      }
    }
  }

  // And add the bundle to the current block's bundles.
  transaction_bundles_in_current_block.emplace_back(std::move(historical_bundle));

  // And then destroy the historical transaction receipts, while the backing memory of the
  // receipts is still alive.
  historical_bundle.transaction_receipts.clear();
}

LedgerBlock HistoryWriter::LedgerBlockFinished(
    const ConsensusBlock& consensus_block,
    ice::IceOperationSequenceHash ice_operation_sequence_hash,
    Optional<Hash> execution_state_snapshot, uint256 execution_gas_price,
    Optional<WorldStateBlockWrites> block_writes,
    const ChainStatistics& cumulative_epoch_statistics,
    std::vector<PrivilegedTransactionReceipt> privileged_transactions) {
  RELEASE_ASSERT(consensus_block.block_number ==
                 last_finished_ledger_block.consensus_block.block_number + 1);

  // Now that the ledger block is finished, we can make a `LedgerBlock`, which we
  // will store in the history database.
  //
  // To do this we first make an execution block header.
  ExecutionBlock execution_block;
  execution_block.transaction_ids_hash =
      smash::HashValue(paid_transaction_ids_in_current_ledger_block);
  execution_block.receipts_hash =
      BLAKE3::HashData(receipt_data_for_current_ledger_block.GetBuffer());
  execution_block.execution_gas_limit = cumulative_execution_gas_limit_in_current_ledger_block;
  execution_block.execution_gas_used = cumulative_execution_gas_used_in_current_ledger_block;
  execution_block.operation_sequence_hash = ice_operation_sequence_hash;
  if (chain_parameters.protocol_parameters.BlockShouldContainSnapshot(
          consensus_block.block_number)) {
    // This block includes a state snapshot.
    RELEASE_ASSERT(execution_state_snapshot);
    execution_block.execution_state_snapshot = *execution_state_snapshot;
    execution_block.state_snapshot_block_number = consensus_block.block_number;
  } else {
    // This block does not include a new state snapshot. Copy over the state snapshot from the
    // previous ledger block.
    RELEASE_ASSERT(consensus_block.block_number ==
                   last_finished_ledger_block.consensus_block.block_number + 1);
    execution_block.execution_state_snapshot =
        last_finished_ledger_block.execution_block.execution_state_snapshot;
    execution_block.state_snapshot_block_number =
        last_finished_ledger_block.execution_block.state_snapshot_block_number;
  }

  // Load the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          consensus_block.block_number);

  if (versioned_parameters.enable_dynamic_gas_price) {
    // We only set the gas price in the block header when dynamic gas price has been enabled, as
    // it changes the hash format of the block.
    execution_block.execution_gas_price = execution_gas_price;
  }

  // Now we have the execution block header we can make the new ledger block.
  LedgerBlock ledger_block;
  ledger_block.consensus_block = consensus_block;
  ledger_block.execution_block = execution_block;
  ledger_block.parent_ledger_block_hash = last_finished_ledger_block.ledger_block_hash;

  // And calculate the ledger block hash.
  ledger_block.ledger_block_hash = ledger_block.CalculateHash(chain_parameters);

  // Add this ledger block to the chain state, so that it can be consumed during execution.
  world_state.SetFinishedLedgerBlockHash(ledger_block.consensus_block.block_number,
                                         ledger_block.ledger_block_hash);

  // Save the LedgerBlock into the storage database, for other nodes to request if needed.
  storage_database.SetSmashData(
      StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
                              ledger_block.ledger_block_hash),
      ledger_block);

  // Add a mapping in the storage database from the ledger block number to the ledger block
  // hash, so that we can lookup blocks by number.
  storage_database.SetSmashData(StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                                                       ledger_block.consensus_block.block_number),
                                ledger_block.ledger_block_hash);

  // Then create a historical ledger block, including all of the transaction bundles executed in
  // this block.
  if (chain_parameters.local_parameters.save_history_data) {
    HistoricalLedgerBlock historical_ledger_block;
    historical_ledger_block.ledger_block = std::move(ledger_block);
    historical_ledger_block.transaction_bundles = std::move(transaction_bundles_in_current_block);
    historical_ledger_block.block_writes = std::move(block_writes);
    historical_ledger_block.cumulative_epoch_statistics = cumulative_epoch_statistics;
    historical_ledger_block.privileged_transactions = std::move(privileged_transactions);
    storage_database.SetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, ledger_block.ledger_block_hash),
        historical_ledger_block);

    // Move the memory back out of the historical ledger block.
    ledger_block = std::move(historical_ledger_block.ledger_block);
    transaction_bundles_in_current_block = std::move(historical_ledger_block.transaction_bundles);
  }

  // And set the entry in the storage database that this is the latest ledger block.
  storage_database.SetSmashData(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER),
      ledger_block.consensus_block.block_number);

  // And notify the history state reader that this ledger block has finished.
  state_subscriber.HistoryThread_BlockFinished(ledger_block,
                                               num_paid_transactions_in_current_ledger_block);

  // Add the block metrics.
  kLedgerBlockNumber.Set(ledger_block.consensus_block.block_number);
  kCurrentGasPrice.Set(execution_gas_price.To64BitTruncated());
  kValidationGasLimitPerBlock.Observe(ledger_block.consensus_block.block_resources.validation_gas);
  kExecutionGasLimitPerBlock.Observe(ledger_block.execution_block.execution_gas_limit);
  kExecutionGasUsedPerBlock.Observe(ledger_block.execution_block.execution_gas_used);
  kTotalValidationGasLimit.Increment(ledger_block.consensus_block.block_resources.validation_gas);
  kTotalExecutionGasLimit.Increment(ledger_block.execution_block.execution_gas_limit);
  kTotalExecutionGasUsed.Increment(ledger_block.execution_block.execution_gas_used);
  kBlockTimeIntervalMs.Observe(ledger_block.consensus_block.timestamp -
                               last_finished_ledger_block.consensus_block.timestamp);
  kDataChainBlocksPerBlock.Observe(ledger_block.consensus_block.data_chain_blocks.size());

  // And update the last finished ledger block.
  last_finished_ledger_block = ledger_block;
  return ledger_block;
}

}  // namespace somnia::history