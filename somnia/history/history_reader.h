#pragma once

#include "somnia/history/log_bloom_filter.h"
#include "somnia/history/types.h"
#include "somnia/lib/lru_cache.h"

namespace somnia::history {

// This class is able to read historical data from the storage database. It is mainly used by the
// API to respond to RPCs. All methods are fully thread-safe.
struct HistoryReader {
  HistoryReader(const ChainParameters& chain_parameters, StorageDatabase& storage_database);
  NON_COPYABLE_OR_MOVABLE(HistoryReader)

  Result<Hash> LoadBlockHashFromNumber(LedgerBlockNumber ledger_block_number) const;
  Result<HistoricalLedgerBlock>
  LoadLedgerBlockFromNumber(LedgerBlockNumber ledger_block_number) const;
  Result<HistoricalLedgerBlock> LoadLedgerBlockFromHash(const Hash& ledger_block_hash) const;
  LedgerBlockNumber GetLatestBlockNumber() const;
  Result<void> LoadTransaction(const TransactionId& transaction_id, LedgerBlock& block,
                               HistoricalTransactionBundle& transaction_bundle,
                               TransactionView& transaction,
                               HistoricalTransactionReceipt& transaction_receipt) const;
  // This will load the 256 block hashes before the given ledger block, caching the result. If
  // an error, the hashes could not be loaded.
  Result<OrderedMap<LedgerBlockNumber, Hash>>
  LoadPreviousBlockHashes(LedgerBlockNumber ledger_block_number);
  // This will attempt to load the chain statistics that were added between two block numbers
  // inclusive.
  Result<ChainStatistics> GetChainStatisticsBetweenBlocks(LedgerBlockNumber from_block_number,
                                                          LedgerBlockNumber to_block_number) const;
  // This will load blocks from from_block_number up to to_block_number, not including
  // to_block_number. It will return an error if any block in the range failed to load.
  Result<void> ForEachBlockInRange(LedgerBlockNumber from_block_number,
                                   LedgerBlockNumber to_block_number,
                                   FunctionView<void(const HistoricalLedgerBlock&)> callback) const;
  // This will load all logs from from_block_number to to_block_number _inclusive_, that match the
  // given log filter. It will return an error if any block in the range failed to load.
  Result<void> ForEachLogInBlockRange(
      LedgerBlockNumber from_block_number, LedgerBlockNumber to_block_number,
      const LogFilter& log_filter,
      FunctionView<void(const HistoricalLedgerBlock&, const HistoricalTransactionBundle&,
                        const TransactionId&, const TransactionView&,
                        const HistoricalTransactionReceipt&, std::size_t)>
          callback);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  // We keep a cache of the recent block hashes, for the `LoadPreviousBlockHashes` call.
  UnorderedMap<LedgerBlockNumber, Hash> ledger_block_hash_cache;
  FastLock ledger_block_hash_cache_lock;
  // We keep a limited number of deserialised blocks cached in the history reader, as most
  // transaction reads are for a small set of blocks, and large blocks can be expensive to
  // deserialise.
  mutable LRUCache<LedgerBlockNumber, HistoricalLedgerBlock> block_cache;
  mutable FastLock block_cache_lock;
  // We store all successfully loaded chain statistics for each full epoch.
  mutable UnorderedMap<EpochNumber, ChainStatistics> cached_epoch_chain_statistics;
  mutable FastLock cached_epoch_chain_statistics_lock;

  template <typename Func>
  auto LookupCachedLedgerBlock(LedgerBlockNumber ledger_block_number, Func callback) const;
};

}  // namespace somnia::history