#include "somnia/commands/test/remove_test_validator_command.h"

#include "somnia/api/api_client.h"
#include "somnia/contracts/staking_contract.h"
#include "somnia/state/block.h"
#include "somnia/state/execution_state.h"
#include "somnia/state/transaction.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* RemoveTestValidatorCommand::Configure(CLI::App& app) {
  auto* cmd =
      app.add_subcommand("remove-test-validator", "Removes a test validator from the committee");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url,
                  "The WebSocket RPC URL of the network to remove this validator from.");
  cmd->add_option("--validator-key-file", options.validator_key_file,
                  "The private keys of the validator to remove.");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int RemoveTestValidatorCommand::Execute(const CLI::App* app) {
  // Load the validator account.
  crypto::PrivateKeys validator_account =
      crypto::KeyFile::CreateFromFile(options.validator_key_file).GetPrivateKeys();
  spdlog::info("Removing test validator {} from network on {}", validator_account.GetAddress(),
               options.rpc_websocket_url);

  // Create the production chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Create an API client to send the transactions.
  event_loop::EventLoop event_loop{"client"};
  api::APIClientParameters parameters;
  api::APIClient api_client{parameters, event_loop, options.rpc_websocket_url};

  // Then create the transaction to allow instant removal of this validator.
  TransactionOwned emergency_unstake_transaction =
      StakingContract::CreateEmergencyUnstakeRequestTransaction(validator_account.GetAddress());

  // And submit this using the API client.
  api::RPCResult<api::APIEthTransactionReceipt> receipt = api_client.BlockingSendTransaction(
      chain_parameters, StakingContract::kDeveloperAdminPrivateKey, emergency_unstake_transaction);
  if (!receipt || receipt->status.value == 0) {
    spdlog::fatal("Sending transaction failed: {}", receipt);
    return 1;
  } else {
    spdlog::info("Successfully removed unstake window for {} in transaction {}",
                 validator_account.GetAddress(), receipt->transactionHash);
  }

  // Then create another transaction from the validator itself to leave the committee.
  TransactionOwned leave_transaction =
      StakingContract::CreateLeaveCommitteeTransaction(validator_account.GetAddress());

  // And submit this using the API client.
  receipt = api_client.BlockingSendTransaction(
      chain_parameters, validator_account.GetECDSAPrivateKey(), leave_transaction);
  if (!receipt || receipt->status.value == 0) {
    spdlog::fatal("Sending transaction failed: {}", receipt);
    return 1;
  } else {
    spdlog::info("Validator {} successfully left committee in transaction {}",
                 validator_account.GetAddress(), receipt->transactionHash);
  }

  return 0;
}

}  // namespace commands
}  // namespace somnia
