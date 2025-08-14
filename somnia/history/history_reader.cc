#include "somnia/history/history_reader.h"
#include "somnia/lib/metrics.h"
#include "somnia/parameters/protocol_parameters.h"

namespace somnia::history {

inline static ThreadUnsafeCounterMetric<std::uint64_t> kHistoryReaderBlockCacheHit{
    "history_reader_block_cache_hit"};

inline static ThreadSafeCounterMetric<std::uint64_t> kHistoryReaderBlockCacheMiss{
    "history_reader_block_cache_miss"};

HistoryReader::HistoryReader(const ChainParameters& chain_parameters,
                             StorageDatabase& storage_database)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, block_cache{chain_parameters.local_parameters.history_parameters.max_cached_blocks} {}

template <typename Func>
auto HistoryReader::LookupCachedLedgerBlock(LedgerBlockNumber ledger_block_number,
                                            Func callback) const {
  // Lookup the block in the block cache, aquiring the block cache lock for the lookup.
  {
    std::lock_guard guard{block_cache_lock};
    Optional<HistoricalLedgerBlock&> cached_block = block_cache.Get(ledger_block_number);
    if (cached_block) {
      // The block was already cached. Run the callback on the cached block.
      kHistoryReaderBlockCacheHit.Increment();
      return callback(Result<const HistoricalLedgerBlock&>{*cached_block});
    }
  }

  // The block is not cached. Load the block hash for this block, without holding the block cache
  // lock.
  kHistoryReaderBlockCacheMiss.Increment();
  Optional<Hash> block_hash = storage_database.GetSmashData<Hash>(
      StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, ledger_block_number));
  if (!block_hash) {
    return callback(ResultError{});
  }

  // Then load the `HistoricalLedgerBlock`.
  Optional<HistoricalLedgerBlock> block = storage_database.GetSmashData<HistoricalLedgerBlock>(
      StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, *block_hash));
  if (!block) {
    return callback(ResultError{});
  }

  // And add this to the block cache, under the block cache lock.
  {
    std::lock_guard guard{block_cache_lock};
    HistoricalLedgerBlock& added_block = block_cache.Add(ledger_block_number, std::move(*block));
    return callback(Result<const HistoricalLedgerBlock&>{added_block});
  }
}

Result<Hash> HistoryReader::LoadBlockHashFromNumber(LedgerBlockNumber ledger_block_number) const {
  return LookupCachedLedgerBlock(
      ledger_block_number, [](Result<const HistoricalLedgerBlock&> block) {
        return block.map([](const auto& b) { return b.ledger_block.ledger_block_hash; });
      });
}

Result<HistoricalLedgerBlock>
HistoryReader::LoadLedgerBlockFromNumber(LedgerBlockNumber ledger_block_number) const {
  return LookupCachedLedgerBlock(ledger_block_number,
                                 [](Result<const HistoricalLedgerBlock&> block) {
                                   return block.map_to<HistoricalLedgerBlock>();
                                 });
}

Result<HistoricalLedgerBlock>
HistoryReader::LoadLedgerBlockFromHash(const Hash& ledger_block_hash) const {
  return storage_database.TryGetSmashData<HistoricalLedgerBlock>(
      StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, ledger_block_hash));
}

LedgerBlockNumber HistoryReader::GetLatestBlockNumber() const {
  LedgerBlockNumber block_number;
  bool found = storage_database.GetSmashData(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), block_number);
  if (!found) {
    // We have not started any block.
    return 0;
  } else {
    return block_number;
  }
}

Result<void>
HistoryReader::LoadTransaction(const TransactionId& transaction_id, LedgerBlock& output_block,
                               HistoricalTransactionBundle& transaction_bundle,
                               TransactionView& transaction,
                               HistoricalTransactionReceipt& transaction_receipt) const {
  // Find the bundle ID that contains this transaction.
  TransactionBundleId bundle_id =
      TransactionBundleDecoder::GetTransactionBundleIdFromTransactionId(transaction_id);

  // Each transaction can only have been executed in a single block/bundle, but the same
  // transaction bundle can appear in multiple blocks.
  //
  // For example, if a transaction batch has two transactions, A and B. The batch was submitted in
  // block 10, but only transaction A's sender had enough money for its transaction, so only
  // transaction A is recorded in the bundle result created for block 10. Then later, at block 20,
  // the same transaction batch is submitted but this time the sender of B can pay for that
  // transaction, so another `HistoricalTransactionBundlePointer` for block 20, containing the
  // receipt for B, is written into the storage database, with the same bundle ID.
  //
  // If we naively read the `HISTORICAL_TRANSACTION_BUNDLE_POINTERS` value for this bundle ID, we
  // would miss out on the receipt for transaction A. We therefore need to load all of the
  // different `HistoricalTransactionBundlePointer` values that were ever written for this bundle
  // ID, and find the one which contains our transaction receipt of interest.
  //
  // StorageDatabase::ForEachVersionOfData lets us iterate through all writes to this bundle ID,
  // from newest to oldest. Iterate until we find the bundle containing our transaction.
  //
  bool transaction_was_found = false;
  storage_database.ForEachVersionOfData(
      StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_TRANSACTION_BUNDLE_POINTERS, bundle_id),
      [&](const StorageValue& serialised_pointer) {
        // Deserialise the pointer, which must succeed.
        HistoricalTransactionBundlePointer pointer =
            smash::DeserialiseFromBufferChecked<HistoricalTransactionBundlePointer>(
                StringViewToByteSpan(serialised_pointer));

        // Then lookup the block in the block cache. We cache these blocks as most transaction
        // requests are for a similar range of blocks.
        return LookupCachedLedgerBlock(
            pointer.block_number, [&](Result<const HistoricalLedgerBlock&> block) {
              if (!block) {
                // The block could not be loaded. Stop looking.
                return false;
              }

              // Load the versioned parameters for this block.
              const VersionedProtocolParameters& versioned_parameters =
                  chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
                      pointer.block_number);

              // Then deserialise the historical transaction bundle.
              transaction_bundle = block.value()
                                       .transaction_bundles[pointer.transaction_bundle_index]
                                       .GetAssumingValid();

              // Then see if this bundle contains our transaction.
              if (transaction_bundle.GetTransaction(chain_parameters, versioned_parameters,
                                                    transaction_id, transaction,
                                                    transaction_receipt)) {
                // This is the correct bundle. Stop searching.
                transaction_was_found = true;
                output_block = block.value().ledger_block;
                return false;
              } else {
                // This bundle does not contain our transaction. Carry on looking for more bundles
                // with this bundle ID.
                return true;
              }
            });
      });

  if (transaction_was_found) {
    return ResultOk{};
  } else {
    return ResultError{};
  }
}

Result<OrderedMap<LedgerBlockNumber, Hash>>
HistoryReader::LoadPreviousBlockHashes(LedgerBlockNumber ledger_block_number) {
  // Calculate the first block number that we need to load.
  LedgerBlockNumber first_old_block_number =
      ledger_block_number > 257 ? ledger_block_number - 257 : 0;

  // Then load each block.
  OrderedMap<LedgerBlockNumber, Hash> result;
  for (LedgerBlockNumber block_number = first_old_block_number; block_number < ledger_block_number;
       block_number++) {
    // First check the ledger block hash, behind a tight lock.
    {
      std::lock_guard guard{ledger_block_hash_cache_lock};
      auto it = ledger_block_hash_cache.find(block_number);
      if (it != ledger_block_hash_cache.end()) {
        // This block hash is in the cache.
        result[block_number] = it->second;
        continue;
      }
    }

    // The block is not in the cache, lookup the block hash now that we do not hold the lock.
    Hash ledger_block_hash = TRY(LoadBlockHashFromNumber(block_number));

    // Add this trace to the result.
    result[block_number] = ledger_block_hash;

    // And add this trace to the cache for future traces.
    {
      std::lock_guard guard{ledger_block_hash_cache_lock};
      ledger_block_hash_cache.emplace(block_number, ledger_block_hash);
      if (ledger_block_hash_cache.size() > 32 * 1024) {
        // The cache has grown too big. Clear it.
        ledger_block_hash_cache.clear();
      }
    }
  }

  return result;
}

Result<ChainStatistics>
HistoryReader::GetChainStatisticsBetweenBlocks(LedgerBlockNumber from_block_number,
                                               LedgerBlockNumber to_block_number) const {
  // The node has stored the cumulative chain statistics from each block in the historical block
  // data. Use this to work out the chain statistics between these two blocks by loading the full
  // chain statistics for all full epochs from the from block up to the beginning of the to block's
  // epoch, and then correcting the statistics based on how far through their epochs the from and to
  // blocks are.
  //
  // First load the statistics of all full epochs between the from block's epoch and before the to
  // block's epoch.
  std::int64_t from_epoch_number = static_cast<std::int64_t>(
      chain_parameters.protocol_parameters.GetBlockEpochNumber(from_block_number));
  std::int64_t to_epoch_number =
      static_cast<std::int64_t>(
          chain_parameters.protocol_parameters.GetBlockEpochNumber(to_block_number)) -
      1;
  ChainStatistics total_statistics;
  for (std::int64_t epoch_number = from_epoch_number; epoch_number <= to_epoch_number;
       epoch_number++) {
    // First see if the chain statistics for this epoch is cached, under the cache lock.
    {
      std::lock_guard guard{cached_epoch_chain_statistics_lock};
      auto it = cached_epoch_chain_statistics.find(epoch_number);
      if (it != cached_epoch_chain_statistics.end()) {
        // This result was in the cache.
        total_statistics += it->second;
        continue;
      }
    }

    // The chain statistics for this epoch were not in the cache. Try and load the final block in
    // this epoch.
    LedgerBlockNumber final_block_in_epoch =
        chain_parameters.protocol_parameters.GetLastBlockInEpoch(epoch_number);
    HistoricalLedgerBlock block = TRY(LoadLedgerBlockFromNumber(final_block_in_epoch));

    // Add the chain statistics for this epoch to the cache.
    {
      std::lock_guard guard{cached_epoch_chain_statistics_lock};
      cached_epoch_chain_statistics.emplace(epoch_number, block.cumulative_epoch_statistics);
    }

    // And add in the statistics to our count.
    total_statistics += block.cumulative_epoch_statistics;
  }

  // And add the statistics from the end block's epoch, up to the end block.
  {
    HistoricalLedgerBlock block = TRY(LoadLedgerBlockFromNumber(to_block_number));
    total_statistics += block.cumulative_epoch_statistics;
  }

  // We then need to subtract the statistics included in the first epoch, up to before the starting
  // block.
  if (chain_parameters.protocol_parameters.GetBlockIndexInEpoch(from_block_number) > 0) {
    LedgerBlockNumber block_before_starting_block =
        chain_parameters.protocol_parameters.GetBlockNumberFromIndexInEpoch(
            from_epoch_number,
            chain_parameters.protocol_parameters.GetBlockIndexInEpoch(from_block_number) - 1);
    HistoricalLedgerBlock block = TRY(LoadLedgerBlockFromNumber(block_before_starting_block));
    total_statistics -= block.cumulative_epoch_statistics;
  }

  return total_statistics;
}

Result<void> HistoryReader::ForEachBlockInRange(
    LedgerBlockNumber from_block_number, LedgerBlockNumber to_block_number,
    FunctionView<void(const HistoricalLedgerBlock&)> callback) const {
  // We lookup all block data using a bulk read of the storage database, to hide the IO latency.
  static constexpr std::size_t kBlockLookupBatchSize = 256;
  for (LedgerBlockNumber block_number_group_start = from_block_number;
       block_number_group_start < to_block_number;
       block_number_group_start += kBlockLookupBatchSize) {
    // Load the block hashes of the blocks in this group.
    std::size_t num_blocks_in_group =
        std::min<std::size_t>(kBlockLookupBatchSize, to_block_number - block_number_group_start);
    static thread_local std::vector<StorageKey> bulk_storage_keys;
    bulk_storage_keys.resize(num_blocks_in_group);
    for (std::size_t i = 0; i < num_blocks_in_group; i++) {
      bulk_storage_keys[i] = StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                                                    block_number_group_start + i);
    }
    static thread_local std::vector<Optional<Hash>> block_hashes;
    block_hashes.resize(num_blocks_in_group);
    storage_database.GetSmashDataBulk<Hash>(bulk_storage_keys, block_hashes);

    // See if we are missing any hashes.
    for (std::size_t i = 0; i < num_blocks_in_group; i++) {
      if (!block_hashes[i]) {
        return ResultError{};
      }
    }

    // For each present block, load the ledger block.
    for (std::size_t i = 0; i < num_blocks_in_group; i++) {
      RELEASE_ASSERT(block_hashes[i]);
      bulk_storage_keys[i] =
          StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, *block_hashes[i]);
    }
    static thread_local std::vector<Optional<HistoricalLedgerBlock>> ledger_blocks;
    ledger_blocks.resize(num_blocks_in_group);
    storage_database.GetSmashDataBulk<HistoricalLedgerBlock>(bulk_storage_keys, ledger_blocks);

    // Then fire the callback for each block, until we have any block missing.
    for (std::size_t i = 0; i < num_blocks_in_group; i++) {
      if (!ledger_blocks[i]) {
        // We could not load the ledger block from the storage database. Stop.
        return ResultError{};
      }

      callback(*ledger_blocks[i]);
    }
  }

  return ResultOk{};
}

Result<void> HistoryReader::ForEachLogInBlockRange(
    LedgerBlockNumber from_block_number, LedgerBlockNumber to_block_number,
    const LogFilter& log_filter,
    FunctionView<void(const HistoricalLedgerBlock&, const HistoricalTransactionBundle&,
                      const TransactionId&, const TransactionView&,
                      const HistoricalTransactionReceipt&, std::size_t)>
        callback) {
  auto process_block = [&](const HistoricalLedgerBlock& ledger_block) {
    // Filter and add each of the logs.
    ledger_block.ForEachTransaction(
        chain_parameters,
        [&](const HistoricalTransactionBundle& bundle, const TransactionId& transaction_id,
            const TransactionView& transaction,
            const HistoricalTransactionReceipt& transaction_receipt) {
          // Check all of the logs in this transaction.
          for (std::size_t log_index = 0;
               log_index < transaction_receipt.transaction_receipt.logs.size(); log_index++) {
            if (log_filter.MatchesLog(transaction_receipt.transaction_receipt.logs[log_index])) {
              // This log matches the filter.
              callback(ledger_block, bundle, transaction_id, transaction, transaction_receipt,
                       log_index);
            }
          }
        });
  };

  // Load the saved bloom filter to quickly filter ranges of blocks that can be exclude
  // from the getLogs.
  LogBloomFilter bloom_filter{storage_database};

  // Use the logs bloom filter to collect all blocks which may contain our logs of interest.
  bool any_read_failed = false;
  LedgerBlockNumber block_after_last_filter = from_block_number;
  bloom_filter.ForEachUntil(from_block_number, to_block_number,
                            [&](const LogBloomFilter::BlockRangeBloomFilter& filter, auto) {
                              block_after_last_filter = filter.range.end_block_number + 1;

                              if (!log_filter.CouldMatchFilter(filter.filter)) {
                                // This block range does not contain any logs which match this
                                // filter.
                                return false;
                              }

                              // The logs may be in this block range. Look up the full block
                              // range, which will load the blocks in parallel.
                              LedgerBlockNumber from_block =
                                  std::max(from_block_number, filter.range.start_block_number);
                              LedgerBlockNumber to_block =
                                  std::min(to_block_number + 1, filter.range.end_block_number + 1);
                              if (!ForEachBlockInRange(from_block, to_block, process_block)) {
                                any_read_failed = true;
                              }
                              return false;
                            });
  if (any_read_failed) {
    return ResultError{};
  }

  // The bloom filter isn't guaranteed to be up to date with the latest block.
  // Fallback to the original block by block processing for the rest of the blocks.
  if (block_after_last_filter <= to_block_number) {
    TRY(ForEachBlockInRange(block_after_last_filter, to_block_number + 1, process_block));
  }

  return ResultOk{};
}

}  // namespace somnia::history