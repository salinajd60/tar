#include "somnia/api/handlers/somnia_api_types.h"
#include "somnia/state/block.h"

namespace somnia::api {

APISomniaLedgerBlock APISomniaLedgerBlock::FromLedgerBlock(const LedgerBlock& block) {
  APISomniaLedgerBlock api_ledger_block;
  api_ledger_block.consensus_block =
      APISomniaConsensusBlock::FromConsensusBlock(block.consensus_block);
  api_ledger_block.execution_block =
      APISomniaExecutionBlock::FromExecutionBlock(block.execution_block);
  api_ledger_block.ledger_block_hash = block.ledger_block_hash;
  api_ledger_block.parent_ledger_block_hash = block.parent_ledger_block_hash;
  return api_ledger_block;
}

APISomniaConsensusBlock APISomniaConsensusBlock::FromConsensusBlock(const ConsensusBlock& block) {
  APISomniaConsensusBlock api_consensus_block;
  api_consensus_block.block_number = block.block_number;
  api_consensus_block.block_resources =
      APISomniaFrontendResources::FromFrontendResources(block.block_resources);
  api_consensus_block.timestamp = block.timestamp;
  api_consensus_block.data_chain_blocks = block.data_chain_blocks;
  api_consensus_block.proposer_address = block.proposer_address;
  api_consensus_block.consensus_block_hash = block.consensus_block_hash;
  api_consensus_block.parent_consensus_block_hash = block.parent_consensus_block_hash;
  api_consensus_block.delayed_ledger_block_number = block.delayed_ledger_block_number;
  api_consensus_block.delayed_ledger_block_hash = block.delayed_ledger_block_hash;
  return api_consensus_block;
}

APISomniaExecutionBlock APISomniaExecutionBlock::FromExecutionBlock(const ExecutionBlock& block) {
  APISomniaExecutionBlock api_execution_block;
  api_execution_block.execution_gas_limit = block.execution_gas_limit;
  api_execution_block.execution_gas_used = block.execution_gas_used;
  api_execution_block.execution_state_snapshot = block.execution_state_snapshot;
  api_execution_block.state_snapshot_block_number = block.state_snapshot_block_number;
  api_execution_block.operation_sequence_hash = block.operation_sequence_hash;
  api_execution_block.receipts_hash = block.receipts_hash;
  api_execution_block.transaction_ids_hash = block.transaction_ids_hash;
  return api_execution_block;
}

APISomniaFrontendResources
APISomniaFrontendResources::FromFrontendResources(const FrontendResources& resources) {
  APISomniaFrontendResources api_frontend_resources;
  api_frontend_resources.compressed_bytes = resources.compressed_bytes;
  api_frontend_resources.uncompressed_bytes = resources.uncompressed_bytes;
  api_frontend_resources.validation_gas = resources.validation_gas;
  return api_frontend_resources;
}

APISomniaChainStatistics
APISomniaChainStatistics::FromChainStatistics(const ChainStatistics& chain_statistics) {
  APISomniaChainStatistics api_statistics;
  api_statistics.numSuccessfulTransactions = chain_statistics.num_successful_transactions;
  api_statistics.numRevertedTransactions = chain_statistics.num_reverted_transactions;
  api_statistics.numContractsAdded = chain_statistics.num_contracts_added;
  api_statistics.numAccountsAdded = chain_statistics.num_accounts_added;
  api_statistics.numNewUsedEoaAccounts = chain_statistics.num_new_used_eoa_accounts;
  api_statistics.numNativeTransferTransactions = chain_statistics.num_native_transfer_transactions;
  api_statistics.numGasUnitsSpent = chain_statistics.num_gas_units_spent;
  api_statistics.gasFeeSpent = chain_statistics.gas_fee_spent;
  return api_statistics;
}

}  // namespace somnia::api