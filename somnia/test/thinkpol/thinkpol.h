#pragma once

#include "somnia/contracts/enshrined_contracts.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/lib/common.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/test/common.h"
#include "somnia/test/thinkpol/json_test_file.h"

namespace somnia {

// 'Thinkpol' from George Orwell's 1984 (In the book 'Thinkpol' is Newspeak for 'Thought Police') -
// Making sure Somnia doesn't commit thoughtcrime (which in this case is executing things
// incorrectly).
//
// Test files can be generated with the scripts under `./tools/thinkpol`.
struct ThinkpolHarness {
  // We create some resources once per binary invocation, to speed up tests.
  struct StaticResources {
    StorageDatabaseParameters storage_database_parameters = [] {
      StorageDatabaseParameters parameters;
      parameters.local_parameters.enable_compression = false;
      parameters.local_parameters.disable_write_ahead_log = true;
      return parameters;
    }();
    StorageDatabase storage_database{NewTestWorkDir("thinkpol"), storage_database_parameters};
  };
  static StaticResources& GetStaticResources() {
    static StaticResources resources;
    return resources;
  }

  // This is the data loaded from the test file.
  std::string test_file_path;
  JSONTestFile test_file;
  ChainParameters chain_parameters;
  TransactionOwned transaction;
  LedgerBlock block;
  EthereumAccessList access_list;
  std::unique_ptr<WorldState> world_state;
  std::unique_ptr<WorldStateModifier> world_state_modifier;

  ThinkpolHarness(const std::string& test_json_file) : test_file_path{test_json_file} {
    // Load the test file.
    spdlog::info("Loading Thinkpol test from {}", test_json_file);
    std::string serialised_test_file = ReadStringFile(test_json_file);
    json::DeserialiseJSONChecked(serialised_test_file, test_file);
    spdlog::info("Running Thinkpol test {} from {}", test_file.name, test_json_file);
    if (!test_file.trace) {
      spdlog::info("No trace included in the test file. Op-by-op tracing will be disabled.");
    }

    // Setup the chain parameters.
    chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price =
        test_file.block.baseFeePerGas;
    chain_parameters.protocol_parameters.ForEachVersionedParameters(
        [&](VersionedProtocolParameters& versioned_parameters) {
          versioned_parameters.base_execution_gas_price = test_file.block.baseFeePerGas;
        });
    chain_parameters.protocol_parameters.maximum_execution_gas_per_consensus_block =
        test_file.block.gasLimit;

    // Build the transaction.
    transaction.transaction_type = test_file.transaction.to ? TransactionType::STANDARD_TRANSACTION
                                                            : TransactionType::CREATE_CONTRACT;
    transaction.from = test_file.transaction.from;
    transaction.to = test_file.transaction.to.value_or(ZeroAddress());
    transaction.execution_gas_limit = test_file.transaction.gas;
    transaction.nonce = test_file.transaction.nonce;
    transaction.value = test_file.transaction.value;
    transaction.data.assign(test_file.transaction.data.data.begin(),
                            test_file.transaction.data.data.end());
    spdlog::info("Loaded transaction {}", transaction);

    // Build the block.
    block.consensus_block.block_number = test_file.block.number;
    if (test_file.block.hash) {
      block.consensus_block.consensus_block_hash = *test_file.block.hash;
    }
    // Our timestamps are in milliseconds.
    block.consensus_block.timestamp = test_file.block.timestamp * 1000;
    block.consensus_block.proposer_address = test_file.block.miner;
    block.consensus_block.consensus_block_hash = test_file.block.mixHash;
    block.execution_block.execution_gas_price =
        chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price;
    spdlog::info("Loaded block {}", block);

    // Load the access list.
    if (test_file.transaction.accessList) {
      for (const auto& entry : *test_file.transaction.accessList) {
        access_list.addresses.emplace_back(entry.address);
        for (const auto& storage_key : entry.storageKeys) {
          access_list.storage_slots.emplace_back(entry.address, storage_key.value);
        }
      }
    }
  }

  void LoadWorldState() {
    // Create the world state.
    world_state = std::make_unique<WorldState>(chain_parameters);
    world_state_modifier = std::make_unique<WorldStateModifier>(*world_state);
    SingletonKey singleton_key;
    EXPECT(world_state_modifier->singleton_state.CreateValue(singleton_key));

    // Setup the chain state.
    ExecutionChainState::Snapshot chain_state_snapshot;
    chain_state_snapshot.block_number = test_file.block.number;
    // Our timestamps are in milliseconds.
    chain_state_snapshot.block_timestamp = test_file.block.timestamp * 1000;
    chain_state_snapshot.coinbase_address = test_file.block.miner;
    chain_state_snapshot.block_randao_mix = Uint256FromHash(test_file.block.mixHash);
    chain_state_snapshot.block_hash_store_snapshot.current_block_being_executed =
        test_file.block.number;
    if (test_file.previousBlockHashes) {
      // Load the historic block hashes for the BLOCKHASH opcode.
      chain_state_snapshot.block_hash_store_snapshot.all_blocks_before_current_block =
          *test_file.previousBlockHashes;
    }
    chain_state_snapshot.block_hash_store_snapshot.all_blocks_before_current_block.resize(
        std::min<std::size_t>(256, chain_state_snapshot.block_number));
    world_state->chain_state.LoadSnapshot(chain_state_snapshot);
    world_state->chain_state.GetGasPriceOracle().SetGasPriceForNextBlock(
        chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price);

    // Load the pre-state from the test file.
    test_file.LoadPrestate(*world_state);

    // Create the account for the node committee contract to receive the gas refunds.
    EXPECT(world_state_modifier->GetOrCreateAccountHandleView(
        EnshrinedContracts::kNodeCommitteeAddress));
  }
};

}  // namespace somnia
