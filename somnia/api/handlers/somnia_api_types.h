#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/json.h"
#include "somnia/state/block.h"
#include "somnia/state/execution_chain_state.h"

namespace somnia::api {

struct APISomniaFrontendResources {
  json::Quantity<std::uint64_t> validation_gas = 0;
  json::Quantity<std::uint64_t> compressed_bytes = 0;
  json::Quantity<std::uint64_t> uncompressed_bytes = 0;

  static APISomniaFrontendResources FromFrontendResources(const FrontendResources& resources);
};

struct APISomniaConsensusBlock {
  json::Quantity<LedgerBlockNumber> block_number;
  json::Quantity<UnixTimestampMillis> timestamp;
  std::vector<Hash> data_chain_blocks;
  json::Quantity<LedgerBlockNumber> delayed_ledger_block_number;
  Hash delayed_ledger_block_hash;
  Hash parent_consensus_block_hash;
  Address proposer_address;
  APISomniaFrontendResources block_resources = {};
  Hash consensus_block_hash;

  static APISomniaConsensusBlock FromConsensusBlock(const ConsensusBlock& block);
};

struct APISomniaExecutionBlock {
  Hash transaction_ids_hash;
  Hash receipts_hash;
  json::Quantity<std::uint64_t> execution_gas_limit;
  json::Quantity<std::uint64_t> execution_gas_used;
  Hash execution_state_snapshot;
  json::Quantity<LedgerBlockNumber> state_snapshot_block_number;
  json::Quantity<std::uint64_t> operation_sequence_hash;

  static APISomniaExecutionBlock FromExecutionBlock(const ExecutionBlock& block);
};

struct APISomniaLedgerBlock {
  APISomniaConsensusBlock consensus_block;
  APISomniaExecutionBlock execution_block;
  Hash parent_ledger_block_hash;
  Hash ledger_block_hash;

  static APISomniaLedgerBlock FromLedgerBlock(const LedgerBlock& block);
};

struct APISomniaChainStatistics {
  json::Quantity<std::uint64_t> numSuccessfulTransactions = 0;
  json::Quantity<std::uint64_t> numRevertedTransactions = 0;
  json::Quantity<std::uint64_t> numContractsAdded = 0;
  json::Quantity<std::uint64_t> numAccountsAdded = 0;
  json::Quantity<std::uint64_t> numNewUsedEoaAccounts = 0;
  json::Quantity<std::uint64_t> numNativeTransferTransactions = 0;
  json::Quantity<std::uint64_t> numGasUnitsSpent = 0;
  json::Quantity<uint256> gasFeeSpent = uint256{0};

  static APISomniaChainStatistics FromChainStatistics(const ChainStatistics& chain_statistics);
};

}  // namespace somnia::api
