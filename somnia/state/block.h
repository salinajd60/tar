#pragma once

#include "somnia/lib/int256.h"
#include "somnia/lib/optional.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/transaction.h"
#include <vector>

namespace somnia {

// Somnia limits the following resources in each data chain block and consensus block. This is to
// avoid over-congestion of the frontend as well as the validation stage.
//
// Note that there is no execution gas limit here. We limit the consumed execution gas in the
// execute stage, as that is the first time we know the consumed gas (not the gas limit) of each
// transaction. See documentation in ExecuteStage::ProcessInput for details.
struct FrontendResources {
  std::uint64_t validation_gas = 0;
  std::uint64_t compressed_bytes = 0;
  std::uint64_t uncompressed_bytes = 0;

  constexpr FrontendResources() = default;
  constexpr FrontendResources(std::uint64_t validation_gas, std::uint64_t compressed_bytes,
                              std::uint64_t uncompressed_bytes)
  : validation_gas{validation_gas}
  , compressed_bytes{compressed_bytes}
  , uncompressed_bytes{uncompressed_bytes} {}

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output, "FrontendResources(validation_gas: {} compressed_bytes: {} uncompressed_bytes: {})",
        validation_gas, compressed_bytes, uncompressed_bytes);
  }

  auto CollectFixedProperties() const {
    return smash::FixedProperties(validation_gas, compressed_bytes, uncompressed_bytes);
  }

  bool operator==(const FrontendResources& other) const = default;
  bool operator!=(const FrontendResources& other) const = default;

  FrontendResources operator+(const FrontendResources& other) const {
    return FrontendResources{validation_gas + other.validation_gas,
                             compressed_bytes + other.compressed_bytes,
                             uncompressed_bytes + other.uncompressed_bytes};
  }

  FrontendResources operator-(const FrontendResources& other) const {
    return FrontendResources{validation_gas - other.validation_gas,
                             compressed_bytes - other.compressed_bytes,
                             uncompressed_bytes - other.uncompressed_bytes};
  }

  // We allow dividing the limits through by a scalar.
  FrontendResources operator/(const std::uint64_t& other) const {
    return FrontendResources{validation_gas / other, compressed_bytes / other,
                             uncompressed_bytes / other};
  }

  FrontendResources& operator+=(const FrontendResources& other) {
    validation_gas += other.validation_gas;
    compressed_bytes += other.compressed_bytes;
    uncompressed_bytes += other.uncompressed_bytes;
    return *this;
  }

  FrontendResources& operator-=(const FrontendResources& other) {
    validation_gas -= other.validation_gas;
    compressed_bytes -= other.compressed_bytes;
    uncompressed_bytes -= other.uncompressed_bytes;
    return *this;
  }

  FrontendResources GetMinimumWith(const FrontendResources& other) const {
    return FrontendResources{std::min(validation_gas, other.validation_gas),
                             std::min(compressed_bytes, other.compressed_bytes),
                             std::min(uncompressed_bytes, other.uncompressed_bytes)};
  }

  bool FitsInLimit(const FrontendResources& limit) const {
    return validation_gas <= limit.validation_gas && compressed_bytes <= limit.compressed_bytes &&
        uncompressed_bytes <= limit.uncompressed_bytes;
  }
};

// Every round of consensus produces a `ConsensusBlock`, which contains all of the data chain
// advancements included in this round.
//
// Each ConsensusBlock contains a link to the parent ConsensusBlock, as well as all
// advancements included in this block. It therefore represents a single ordered list of
// transactions since genesis. This therefore fully represents the full state of the chain, and so
// after a ConsensusBlock is finalised, the entire blockchain is finalised, even though the
// ExecutionBlockHeader has not been calculated yet.
//
// In other words, the ExecutionBlockHeader, and therefore the LedgerBlock, is fully deterministic
// given a ConsensusBlock.
struct ConsensusBlock {
  // This is the ledger block number which this header is for.
  LedgerBlockNumber block_number;
  // The timestamp of this block header, which is used as the timestamp of the ledger block.
  UnixTimestampMillis timestamp;
  // The list of data chain block hashes that are included in this ledger block. These contain all
  // transactions included in this ledger block.
  std::vector<Hash> data_chain_blocks;
  // Every ConsensusBlock, we include the ledger block hash from `block_number -
  // ledger_block_commit_delay`.
  //
  // This is delayed, to allow a pipelined execution which happens after consensus time.
  //
  // If `block_number` is less than `ledger_block_commit_delay`, `delayed_ledger_block_number` is
  // set to 0, and `delayed_ledger_block_hash` is set to ZeroHash().
  LedgerBlockNumber delayed_ledger_block_number;
  Hash delayed_ledger_block_hash;
  // The hash of the previous `ConsensusBlock`.
  Hash parent_consensus_block_hash;
  // The address of the `RequestBatch` proposer.
  Address proposer_address;
  // The total resources in this block.
  FrontendResources block_resources = {};
  // The hash of this `ConsensusBlock`.
  Hash consensus_block_hash;

  auto CollectProperties() const {
    return smash::Properties(
        block_number, timestamp, smash::Tombstone<std::vector<smash::TombstonedStruct>>(),
        delayed_ledger_block_number, delayed_ledger_block_hash, parent_consensus_block_hash,
        consensus_block_hash, proposer_address, smash::Tombstone<uint256>(), data_chain_blocks,
        smash::Tombstone<std::uint64_t>(), smash::Tombstone<smash::TombstonedStruct>(),
        smash::Tombstone<smash::TombstonedStruct>(), block_resources);
  }

  Hash CalculateHash() const {
    return smash::HashMessage<"consensus_block">(
        block_number, timestamp, data_chain_blocks, delayed_ledger_block_number,
        delayed_ledger_block_hash, parent_consensus_block_hash, proposer_address, block_resources);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "ConsensusBlock(block_number {} timestamp {} data_chain_blocks {} "
        "delayed_ledger_block_number {} delayed_ledger_block_hash {} parent_consensus_block_hash "
        "{} consensus_block_hash {} proposer_address {} block_resources {}",
        block_number, timestamp, data_chain_blocks.size(), delayed_ledger_block_number,
        delayed_ledger_block_hash, parent_consensus_block_hash, consensus_block_hash,
        proposer_address, block_resources);
  }

  bool operator==(const ConsensusBlock&) const = default;
};

// Once the transactions in a ConsensusBlock have been executed, we can create an `ExecutionBlock`,
// containing the result of that execution.
struct ExecutionBlock {
  // This is the collective hash of all transaction IDs included in this block.
  Hash transaction_ids_hash;
  // This is the collective hash of all transaction receipts from this block.
  Hash receipts_hash;
  // This is the sum of the execution gas limit in the block.
  std::uint64_t execution_gas_limit;
  // This is the sum of the execution gas used while executing this block.
  std::uint64_t execution_gas_used;
  // This state snapshot is only updated in periodic blocks. `state_snapshot_block_number` holds
  // the block number which this state snapshot was taken in.
  Hash execution_state_snapshot;
  LedgerBlockNumber state_snapshot_block_number;
  // This is the ice operation sequence hash after executing this block. This is a non-cryptographic
  // best-effort commitment to the order of operations on each ice database.
  std::uint64_t operation_sequence_hash;
  // This is the gas price at the time that the block was executed.  An empty value
  // means that the pre hard fock gas price should be used which is found within
  // the ProtocolParameters.
  // TODO(squash): Make this non-optional once we remove the testnet hard fork
  Optional<uint256> execution_gas_price;

  auto CollectProperties() const {
    return smash::Properties(transaction_ids_hash, receipts_hash, execution_gas_used,
                             smash::Tombstone<Hash>(), execution_state_snapshot,
                             state_snapshot_block_number, operation_sequence_hash,
                             execution_gas_limit, execution_gas_price);
  }

  Hash CalculateHash() const {
    if (!execution_gas_price) {
      return smash::HashMessage<"execution_block">(
          transaction_ids_hash, receipts_hash, execution_gas_limit, execution_gas_used,
          execution_state_snapshot, state_snapshot_block_number, operation_sequence_hash);
    } else {
      return smash::HashMessage<"execution_block">(
          transaction_ids_hash, receipts_hash, execution_gas_limit, execution_gas_used,
          execution_state_snapshot, state_snapshot_block_number, operation_sequence_hash,
          *execution_gas_price);
    }
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "ExecutionBlock(transaction_ids_hash {} receipts_hash {} execution_gas_limit {} "
        "execution_gas_used {} execution_state_snapshot {} state_snapshot_block_number {} "
        "operation_sequence_hash {})",
        transaction_ids_hash, receipts_hash, execution_gas_limit, execution_gas_used,
        execution_state_snapshot, state_snapshot_block_number, operation_sequence_hash);
  }

  bool operator==(const ExecutionBlock&) const = default;
};

// Once the ExecutionBlock has been calculated from the ConsensusBlock, we can create a LedgerBlock,
// which is our version of the Ethereum block.
struct LedgerBlock {
  // The consensus header for this ledger block.
  ConsensusBlock consensus_block;
  // The execution header for this ledger block.
  ExecutionBlock execution_block;
  // The `LedgerBlock` hash of the parent ledger block.
  Hash parent_ledger_block_hash;
  // The `LedgerBlock` hash of this block.
  Hash ledger_block_hash;

  // The returned span is valid until the next call to EthereumRLPEncodeBlock.
  ByteSpanConst EthereumRLPEncodeBlock(const ChainParameters& chain_parameters) const;
  // We use the same hash format as Ethereum uses for their blocks (the Keccak256 hash of a specific
  // RLP encoded block format).
  Hash CalculateHash(const ChainParameters& chain_parameters) const;

  auto CollectProperties() const {
    return smash::Properties(consensus_block, execution_block, parent_ledger_block_hash,
                             ledger_block_hash);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output,
                          "LedgerBlock(consensus_block: {} execution_block: {} "
                          "parent_ledger_block_hash: {} ledger_block_hash: {})",
                          consensus_block, execution_block, parent_ledger_block_hash,
                          ledger_block_hash);
  }

  bool operator==(const LedgerBlock&) const = default;
};

}  // namespace somnia