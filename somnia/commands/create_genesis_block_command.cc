#include "somnia/commands/create_genesis_block_command.h"

#include "somnia/crypto/ecdsa.h"
#include "somnia/genesis/eth_genesis_state.h"
#include "somnia/genesis/genesis_state.h"
#include "somnia/lib/address.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "somnia/test/transaction_log_storage.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* CreateGenesisBlockCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("create-genesis-block", "Create a genesis block");

  cmd->add_option("--test-user-set-path", options.test_user_set_path, "Path to test user set file");
  cmd->add_option("--num-test-user-genesis-accounts", options.num_test_user_genesis_accounts,
                  "Number of test user genesis accounts");
  cmd->add_option("--eth-genesis-file", options.eth_genesis_file, "ETH genesis file path");
  cmd->add_option(
      "--transaction-log-hash", options.transaction_log_hash,
      "If set, the transaction log with this hash will be downloaded and replayed into the "
      "genesis block. This can also be a list of comma-separate hashes, in which case each "
      "transaction log will be replayed in the provided order.");
  cmd->add_option("--generate-hash-prefix", options.generate_hash_prefix,
                  "If true, the genesis block will be created with a very special hash prefix");
  cmd->add_option("--include-hardcoded-accounts", options.include_hardcoded_accounts,
                  "If set, the hardcoded accounts will be added to the genesis state.");
  cmd->add_option("--genesis-validator-key-files", options.genesis_validator_key_files,
                  "If set, these key files will be added to the genesis state as validators.");
  cmd->add_option("--fund-genesis-validators", options.fund_genesis_validators,
                  "If set, the genesis validators will be funded.");
  cmd->add_option("--include-contract-development-admin",
                  options.include_contract_development_admin,
                  "If set, the development admin will be added to the staking contract.");
  cmd->add_option("--genesis-delegation-address", options.genesis_delegation_address,
                  "The genesis validators will have their stake delegated from this address. "
                  "Defaults to the zero address.");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int CreateGenesisBlockCommand::Execute(const CLI::App* app) {
  // Load the chain parameters
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Open storage database to get latest snapshot hash from.
  StorageDatabase storage_database{
      chain_parameters.local_parameters.storage_database_directory,
      StorageDatabaseParameters{
          chain_parameters.protocol_parameters.storage_database_protocol_parameters,
          chain_parameters.local_parameters.storage_database_local_parameters}};

  // Load genesis state
  GenesisState genesis_state;
  if (!options.eth_genesis_file.empty()) {
    // Load the genesis state from the ETH JSON genesis file.
    ETHGenesisState eth_genesis_state =
        ETHGenesisState::LoadETHGenesisState(options.eth_genesis_file);
    genesis_state = eth_genesis_state.GetGenesisState();
  }

  // Add genesis hardcoded accounts
  if (options.include_hardcoded_accounts) {
    genesis_state.AddHardcodedAccounts();
    spdlog::info("Added hardcoded accounts to genesis state");
  }

  std::vector<crypto::PublicKeys> genesis_validator_accounts;
  if (options.genesis_validator_key_files.size() > 0) {
    for (const std::string& genesis_validator_key_file : options.genesis_validator_key_files) {
      crypto::KeyFile key_file = crypto::KeyFile::CreateFromFile(genesis_validator_key_file);
      genesis_validator_accounts.push_back(key_file.GetPrivateKeys().GetPublicKeys());
      // Check if the account is already in the state
      if (genesis_state.accounts.find(genesis_validator_accounts.back().GetAddress()) ==
          genesis_state.accounts.end()) {
        // Add accounts to the state to satisfy generation requirements
        // Optionally fund the accounts if requested
        genesis_state.accounts[genesis_validator_accounts.back().GetAddress()].balance =
            options.fund_genesis_validators ? uint256(1) << 200 : 0;
      }
    }
  }
  if (genesis_validator_accounts.size() == 0) {
    spdlog::error("No genesis validator accounts provided");
    return 1;
  }
  for (const crypto::PublicKeys& genesis_validator_account : genesis_validator_accounts) {
    spdlog::info("Loaded genesis validator account: {}", genesis_validator_account.GetAddress());
  }

  if (options.genesis_delegation_address.empty()) {
    spdlog::error("Genesis delegation address is required");
    return 1;
  }

  Address genesis_delegation_address = HexStringToAddress(options.genesis_delegation_address);
  spdlog::info("Using genesis validator delegation address: {}", genesis_delegation_address);

  // Each validator requires 5 million ETH stake, so fund the genesis delegation address with that
  const uint256 genesis_validator_stake = Somi(5000000 * genesis_validator_accounts.size());
  if (genesis_state.accounts.find(genesis_delegation_address) == genesis_state.accounts.end()) {
    if (!options.include_contract_development_admin) {
      spdlog::error(
          "The provided genesis delegation address is not defined in state, and development admin "
          "is not included. Please provide an account that is already sufficiently funded for the "
          "validator stakes.");
      return 1;
    }
    // Fund the genesis delegation address if it is not already in the state
    genesis_state.accounts[genesis_delegation_address].balance = genesis_validator_stake;
    spdlog::info("Funding genesis validator delegation address: {} with {}",
                 genesis_delegation_address, genesis_validator_stake);
  } else {
    // Check if the genesis delegation address has enough balance to cover the validator stakes
    if (genesis_state.accounts[genesis_delegation_address].balance < genesis_validator_stake) {
      spdlog::error(
          "The provided genesis delegation address does not have enough balance to cover "
          "the validator stakes. Needed: {} Available: {}",
          genesis_validator_stake, genesis_state.accounts[genesis_delegation_address].balance);
      return 1;
    }
  }

  // Setup genesis block generator
  GenesisBlockGenerator genesis_block_generator{chain_parameters,
                                                storage_database,
                                                genesis_validator_accounts,
                                                genesis_state,
                                                options.include_contract_development_admin,
                                                genesis_delegation_address};

  if (!options.test_user_set_path.empty()) {
    TestUserSet test_user_set =
        TestUserSet::LoadFromFile(options.test_user_set_path)
            .TestUserSetFromRange(
                {0, static_cast<std::size_t>(options.num_test_user_genesis_accounts)});
    spdlog::info("Loaded {} genesis test users.", test_user_set.NumUsers());

    ERC20TransactionGenerator transaction_generator;
    transaction_generator.ApplyGenesisState(test_user_set, genesis_block_generator);
  }

  if (!options.transaction_log_hash.empty()) {
    std::vector<std::string> transaction_log_hash_strings =
        SplitString(options.transaction_log_hash, ',');
    for (const std::string& transaction_log_hash_string : transaction_log_hash_strings) {
      // Load the transaction log with this hash, allowing failures.
      Hash transaction_log_hash = HexToArray<Hash>(transaction_log_hash_string);
      TransactionLogStorage::ApplyStoredTransactionLog(transaction_log_hash,
                                                       genesis_block_generator, true);
    }
  }

  // Finalize genesis block
  LedgerBlock genesis_block = genesis_block_generator.Finalise(options.generate_hash_prefix);
  spdlog::info("Created genesis block: {}", genesis_block.ledger_block_hash);

  return 0;
}

}  // namespace commands
}  // namespace somnia
