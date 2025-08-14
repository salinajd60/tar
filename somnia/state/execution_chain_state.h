#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/state/block.h"
#include "somnia/state/gas_price_oracle.h"

namespace somnia {

// The BlockHashStore stores 256 of the most recent ledger block hashes. The history backend stage
// generates the ledger block, and the execution stage reads the ledger block hashes during
// execution, so this class is made thread-safe to support this.
//
// If the execution tries to read a block hash which the history stage has not written yet, the
// execution thread will wait until the hash is present.
struct BlockHashStore {
  struct Snapshot {
    LedgerBlockNumber current_block_being_executed = 0;

    // This will contain all `kNumRequiredBlocks` blocks before the current executed block. If the
    // current block is under `kNumRequiredBlocks`, only the existing blocks are included.
    // `all_blocks_before_current_block[0]` is the block before the current block.
    std::vector<Hash> all_blocks_before_current_block;

    auto CollectProperties() const {
      return smash::Properties(current_block_being_executed, all_blocks_before_current_block);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(
          output, "Snapshot(current_block_being_executed {} all_blocks_before_current_block {})",
          current_block_being_executed, all_blocks_before_current_block);
    }

    bool operator==(const Snapshot&) const = default;
  };

  void Reset() {
    // Take a lock on the state.
    std::lock_guard guard{lock};
    next_block_to_be_added.reset();
    current_block_being_executed.reset();
    current_blocks.clear();
  }

  // This is the only method which can be called on the non-execution thread.
  void SetBlockHash(LedgerBlockNumber ledger_block_number, Hash ledger_block_hash) {
    // Take a lock on the state.
    std::lock_guard guard{lock};

    // This must be the next block to be added.
    RELEASE_ASSERT(!next_block_to_be_added || *next_block_to_be_added == ledger_block_number);

    // Add this block.
    current_blocks.emplace(ledger_block_number, ledger_block_hash);

    // And expect the next block.
    next_block_to_be_added = ledger_block_number + 1;
  }

  void StartExecutingBlock(LedgerBlockNumber ledger_block_number) {
    // Take a lock on the state.
    std::lock_guard guard{lock};

    // This must be the expected block.
    RELEASE_ASSERT(!current_block_being_executed ||
                   *current_block_being_executed + 1 == ledger_block_number);

    // Prune any blocks that are no longer required to be kept.
    LedgerBlockNumber minimum_required_block_number = 0;
    if (ledger_block_number > kNumRequiredBlocks) {
      minimum_required_block_number = ledger_block_number - kNumRequiredBlocks;
    }
    while (!current_blocks.empty() &&
           current_blocks.begin()->first < minimum_required_block_number) {
      current_blocks.erase(current_blocks.begin());
    }

    // And update the current block being executed
    current_block_being_executed = ledger_block_number;
  }

  Snapshot TakeSnapshot() {
    Snapshot snapshot;

    // Add the next block to be executed under its own lock, as we also take the lock later when
    // retrieving the blocks. This is never called asynchronously to the other execution methods,
    // so there will not be any concurrent race conditions here.
    {
      std::lock_guard guard{lock};
      // If no block has been started, we use the genesis block.
      snapshot.current_block_being_executed = current_block_being_executed.value_or(0);
    }

    // Then include all required blocks.
    for (std::int64_t ledger_block_number =
             static_cast<std::int64_t>(snapshot.current_block_being_executed) - 1;
         ledger_block_number >= 0 &&
         snapshot.all_blocks_before_current_block.size() < kNumRequiredBlocks;
         ledger_block_number--) {
      // This will block until the ledger block has been added.
      snapshot.all_blocks_before_current_block.emplace_back(GetBlock(ledger_block_number));
    }

    return snapshot;
  }

  void LoadSnapshot(const Snapshot& snapshot) {
    std::lock_guard guard{lock};

    // When the snapshot is loaded, we should load all included blocks, and then expect to get the
    // current executed block being added.
    current_block_being_executed = snapshot.current_block_being_executed;
    next_block_to_be_added = snapshot.current_block_being_executed;

    // Make sure we have the correct number of blocks.
    if (snapshot.current_block_being_executed >= kNumRequiredBlocks) {
      RELEASE_ASSERT(snapshot.all_blocks_before_current_block.size() == kNumRequiredBlocks);
    } else {
      RELEASE_ASSERT(snapshot.all_blocks_before_current_block.size() ==
                     snapshot.current_block_being_executed);
    }

    // And add all of the blocks.
    for (std::size_t i = 0; i < snapshot.all_blocks_before_current_block.size(); i++) {
      LedgerBlockNumber ledger_block_number = snapshot.current_block_being_executed - 1 - i;
      current_blocks.emplace(ledger_block_number, snapshot.all_blocks_before_current_block[i]);
    }
  }

  // This will return zero hash if the request is outside of the range of BLOCKHASH. It will block
  // the thread until the required block hash has been added by the history stage.
  Hash GetBlock(LedgerBlockNumber ledger_block_number) const {
    // Try and find the block once.
    Optional<Hash> block_hash = TryGetBlock(ledger_block_number);
    if (LIKELY(block_hash)) {
      return *block_hash;
    }

    // The block has not been added yet. Yield until we have it, logging every second that we are
    // stuck here.
    auto next_log_time = MonotonicClock::now() + std::chrono::seconds(1);
    while (true) {
      // Yield.
      std::this_thread::yield();

      // And check again.
      block_hash = TryGetBlock(ledger_block_number);
      if (block_hash) {
        return *block_hash;
      }

      if (MonotonicClock::now() >= next_log_time) {
        std::lock_guard guard{lock};
        spdlog::warn(
            "BlockHashCache is stuck waiting for block {}. Next block to be added is {}. Current "
            "block being executed is {}.",
            ledger_block_number, next_block_to_be_added, current_block_being_executed);
        next_log_time = MonotonicClock::now() + std::chrono::seconds(1);
      }
    }
  }

private:
  static constexpr std::size_t kNumRequiredBlocks = 256;

  // Store a map of added blocks.
  OrderedMap<LedgerBlockNumber, Hash> current_blocks;

  // Store the next block number to be added.
  Optional<std::uint64_t> next_block_to_be_added;

  // Store the current block being executed.
  Optional<std::uint64_t> current_block_being_executed;

  // And keep a lock for all reads and writes to this data structure.
  mutable FastLock lock;

  // This will return nullopt if the block has not locally been added yet, and ZeroHash if the
  // block is outside of the valid range to request.
  Optional<Hash> TryGetBlock(LedgerBlockNumber ledger_block_number) const {
    // Take a lock on the state.
    std::lock_guard guard{lock};

    // Some block must have been executed.
    RELEASE_ASSERT(current_block_being_executed);

    // Verify that the block is within the acceptable range, which is from the previous block to
    // kNumRequiredBlocks ago.
    if (ledger_block_number >= *current_block_being_executed) {
      return ZeroHash();
    }

    LedgerBlockNumber minimum_ledger_block_number = 0;
    if (*current_block_being_executed > kNumRequiredBlocks) {
      minimum_ledger_block_number = *current_block_being_executed - kNumRequiredBlocks;
    }
    if (ledger_block_number < minimum_ledger_block_number) {
      return ZeroHash();
    }

    // This is within range. See if we have the block.
    auto it = current_blocks.find(ledger_block_number);
    if (it != current_blocks.end()) {
      return it->second;
    } else {
      // This block has not been locally added yet.
      return std::nullopt;
    }
  }
};

// The chain statistics are global statistics that the execution stage adds to during execution.
// These are locally stored in the world state, and saved into each history block by the history
// writer. These are reset at the beginning of every epoch.
struct ChainStatistics {
  std::uint64_t num_successful_transactions = 0;
  std::uint64_t num_reverted_transactions = 0;
  std::uint64_t num_contracts_added = 0;
  std::uint64_t num_accounts_added = 0;
  std::uint64_t num_new_used_eoa_accounts = 0;
  std::uint64_t num_native_transfer_transactions = 0;
  std::uint64_t num_gas_units_spent = 0;
  uint256 gas_fee_spent = 0;

  ChainStatistics& operator+=(const ChainStatistics& other) {
    num_successful_transactions += other.num_successful_transactions;
    num_reverted_transactions += other.num_reverted_transactions;
    num_contracts_added += other.num_contracts_added;
    num_accounts_added += other.num_accounts_added;
    num_new_used_eoa_accounts += other.num_new_used_eoa_accounts;
    num_native_transfer_transactions += other.num_native_transfer_transactions;
    num_gas_units_spent += other.num_gas_units_spent;
    gas_fee_spent += other.gas_fee_spent;
    return *this;
  }

  ChainStatistics& operator-=(const ChainStatistics& other) {
    num_successful_transactions -= other.num_successful_transactions;
    num_reverted_transactions -= other.num_reverted_transactions;
    num_contracts_added -= other.num_contracts_added;
    num_accounts_added -= other.num_accounts_added;
    num_new_used_eoa_accounts -= other.num_new_used_eoa_accounts;
    num_native_transfer_transactions -= other.num_native_transfer_transactions;
    num_gas_units_spent -= other.num_gas_units_spent;
    gas_fee_spent -= other.gas_fee_spent;
    return *this;
  }

  bool operator==(const ChainStatistics&) const = default;
  bool operator!=(const ChainStatistics&) const = default;

  auto CollectProperties() const {
    return smash::Properties(num_successful_transactions, num_reverted_transactions,
                             num_contracts_added, num_accounts_added, num_new_used_eoa_accounts,
                             num_native_transfer_transactions, num_gas_units_spent, gas_fee_spent);
  }
};

// The ExecutionChainState provides the execution with access to metadata pertaining to the latest
// execute block.
struct ExecutionChainState {
  struct Snapshot {
    std::uint64_t block_number = 0;
    UnixTimestampMillis block_timestamp = 0;
    Address coinbase_address = ZeroAddress();
    uint256 block_randao_mix = 0;
    BlockHashStore::Snapshot block_hash_store_snapshot;
    Optional<GasPriceOracle::Snapshot> gas_price_oracle_snapshot;

    auto CollectProperties() const {
      return smash::Properties(block_number, block_timestamp, coinbase_address, block_randao_mix,
                               block_hash_store_snapshot, gas_price_oracle_snapshot);
    }

    static consteval std::uint64_t
    GetSmashPropertySetPrefixSizeForPrefixVersion(ExecutionChainStateSnapshotVersion version) {
      switch (version) {
      case ExecutionChainStateSnapshotVersion::GENESIS:
        return 5;
      case ExecutionChainStateSnapshotVersion::DYNAMIC_GAS:
        return 6;
      }
    }

    bool operator==(const Snapshot&) const = default;

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(
          output,
          "Snapshot(block_number {} block_timestamp {} coinbase_address {} "
          "block_randao_mix {} block_hash_store_snapshot {} gas_price_oracle_snapshot {})",
          block_number, block_timestamp, coinbase_address, block_randao_mix,
          block_hash_store_snapshot, gas_price_oracle_snapshot);
    }
  };

  ExecutionChainState(const ChainParameters& chain_parameters_)
  : chain_parameters{chain_parameters_} {}

  Snapshot TakeSnapshot() {
    Snapshot snapshot;
    snapshot.block_number = block_number;
    snapshot.block_timestamp = block_timestamp;
    snapshot.coinbase_address = coinbase_address;
    snapshot.block_randao_mix = block_randao_mix;
    snapshot.block_hash_store_snapshot = block_hash_store.TakeSnapshot();
    snapshot.gas_price_oracle_snapshot = gas_price_oracle.TakeSnapshot();
    return snapshot;
  }

  void LoadSnapshot(const Snapshot& snapshot) {
    block_number = snapshot.block_number;
    block_timestamp = snapshot.block_timestamp;
    coinbase_address = snapshot.coinbase_address;
    block_randao_mix = snapshot.block_randao_mix;
    block_hash_store.LoadSnapshot(snapshot.block_hash_store_snapshot);
    const ProtocolParameters& parameters = chain_parameters.protocol_parameters;
    cached_versioned_protocol_parameters =
        parameters.GetVersionedParametersForBlock(snapshot.block_number);

    if (snapshot.gas_price_oracle_snapshot) {
      gas_price_oracle.LoadSnapshot(*snapshot.gas_price_oracle_snapshot);
    }
  }

  static uint256 GetRANDAOMixForBlock(const ConsensusBlock& consensus_block) {
    // We  use the `ConsensusBlock` hash as a proxy of RANDAO, as it is an unpredictable random
    // number.
    return Uint256FromHash(consensus_block.consensus_block_hash);
  }

  const GasPriceOracle& GetGasPriceOracle() const {
    return gas_price_oracle;
  }

  GasPriceOracle& GetGasPriceOracle() {
    return gas_price_oracle;
  }

  std::uint64_t BlockNumber() const {
    return block_number;
  }

  Hash BlockHash(LedgerBlockNumber ledger_block_number) {
    return block_hash_store.GetBlock(ledger_block_number);
  }

  const Address& CoinbaseAddress() const {
    return coinbase_address;
  }

  UnixTimestampMillis Timestamp() const {
    return block_timestamp;
  }

  uint256 RANDAOMix() const {
    return block_randao_mix;
  }

  const VersionedProtocolParameters& CurrentVersionedParameters() const {
    return cached_versioned_protocol_parameters;
  }

  // These are local-only statistics that are reset whenever the first block in an epoch is loaded.
  ChainStatistics& GetCurrentEpochStatistics() {
    return current_epoch_statistics;
  }

  void SetBlock(const ConsensusBlock& consensus_block, uint256 gas_price) {
    block_number = consensus_block.block_number;
    coinbase_address = consensus_block.proposer_address;
    block_timestamp = consensus_block.timestamp;
    block_randao_mix = GetRANDAOMixForBlock(consensus_block);
    block_hash_store.StartExecutingBlock(consensus_block.block_number);
    gas_price_oracle.SetGasPriceForNextBlock(gas_price);
    cached_versioned_protocol_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            consensus_block.block_number);
    if (chain_parameters.protocol_parameters.IsFirstBlockInEpoch(consensus_block.block_number)) {
      // Reset the epoch statistics.
      current_epoch_statistics = ChainStatistics{};
    }
  }

  void ResetBlockHashStore() {
    block_hash_store.Reset();
  }

  // This can be called from the history thread which creates the ledger blocks. It is fully
  // thread safe.
  void SetLedgerBlockHash(LedgerBlockNumber ledger_block_number, Hash ledger_block_hash) {
    return block_hash_store.SetBlockHash(ledger_block_number, ledger_block_hash);
  }

  const BlockHashStore& GetBlockHashStore() const {
    return block_hash_store;
  }

private:
  ChainParameters chain_parameters;
  std::uint64_t block_number = 0;
  UnixTimestampMillis block_timestamp = 0;
  Address coinbase_address = ZeroAddress();
  uint256 block_randao_mix = 0;
  BlockHashStore block_hash_store;
  // This is not part of the snapshot, but is cached every time a block is loaded for more
  // efficient access during execution.
  VersionedProtocolParameters cached_versioned_protocol_parameters;
  GasPriceOracle gas_price_oracle;
  ChainStatistics current_epoch_statistics;
};
}  // namespace somnia