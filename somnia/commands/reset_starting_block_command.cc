#include "somnia/commands/reset_starting_block_command.h"
#include "somnia/storage/storage_database.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* ResetStartingBlockCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("reset-starting-block",
                                 "Reset the latest block which the node will start from.");

  cmd->add_option("--block-number", options.block_number,
                  "The block number to reset to. This must be a startable block number.")
      ->required();
  cmd->add_option("--block-hash", options.block_hash, "The hash of the given block number.")
      ->required();

  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int ResetStartingBlockCommand::Execute(const CLI::App* app) {
  // Load the chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Parse the parameters.
  Hash block_hash = HexToArray<Hash>(options.block_hash);
  if (!chain_parameters.protocol_parameters.CanStartFromBlock(options.block_number)) {
    spdlog::fatal(
        "The node cannot start from block {}. Please choose a startable block (either block 0 or "
        "the final block in an epoch).",
        options.block_number);
  }

  // Load a writable storage database so we can overwrite the latest block keys.
  StorageDatabase storage_database{
      chain_parameters.local_parameters.storage_database_directory,
      StorageDatabaseParameters{
          chain_parameters.protocol_parameters.storage_database_protocol_parameters,
          chain_parameters.local_parameters.storage_database_local_parameters}};

  // Then reset `LATEST_LEDGER_BLOCK_NUMBER` which is what the API considers the latest block.
  storage_database.SetSmashData(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), options.block_number);

  // And reset `LATEST_STARTABLE_LEDGER_BLOCK` which will cause the bootstrapping logic to start
  // from this block.
  storage_database.SetSmashData<std::pair<LedgerBlockNumber, Hash>>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK),
      {options.block_number, block_hash});

  spdlog::info("Reset starting block to {} {}", options.block_number, block_hash);
  return 0;
}

}  // namespace commands
}  // namespace somnia
