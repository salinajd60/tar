#include "somnia/commands/test/add_test_validator_command.h"

#include "somnia/api/api_client.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/contracts/contract_loader.h"
#include "somnia/contracts/enshrined_contracts.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/contracts/staking_contract.h"
#include "somnia/lib/keccak.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* AddTestValidatorCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("add-test-validator", "Adds a test validator to the committee");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url,
                  "The WebSocket RPC URL of the network to add this validator to.");
  cmd->add_option("--validator-key-file", options.validator_key_file,
                  "The private keys of the validator to add.");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int AddTestValidatorCommand::Execute(const CLI::App* app) {
  // Load the validator account.
  crypto::PrivateKeys validator_account =
      crypto::KeyFile::CreateFromFile(options.validator_key_file).GetPrivateKeys();
  spdlog::info("Adding test validator {} to network on {}", validator_account.GetAddress(),
               options.rpc_websocket_url);

  // Create the production chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Create an API client to send the transactions.
  event_loop::EventLoop event_loop{"client"};
  api::APIClientParameters api_client_parameters;
  api::APIClient api_client{api_client_parameters, event_loop, options.rpc_websocket_url};

  // Check if the validator already has the STAKER_ROLE (indicating they're already staked).
  api::APIEthTransactionRequest has_role_transaction_request{};
  has_role_transaction_request.to = EnshrinedContracts::kStakingContractAddress;
  has_role_transaction_request.data.emplace();
  const auto role_hash = Keccak256::HashData(StringViewToByteSpan("STAKER_ROLE"));
  StakingContract::GetContract().EncodeFunctionCall(has_role_transaction_request.data->data,
                                                    "hasRole", role_hash,
                                                    validator_account.GetAddress());
  api::RPCResult<api::APISimulateTransactionRPCHandler::Response> has_role_result =
      api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
          has_role_transaction_request);

  if (!has_role_result.is_ok()) {
    spdlog::fatal("hasRole eth_call request failed: {}", has_role_result.error());
    return 1;
  }
  bool has_staker_role;
  std::size_t cursor = 0;
  if (!SolidityABIDecoding::DecodeValue(has_role_result->data, cursor, has_staker_role)) {
    spdlog::fatal("Failed to decode hasRole response");
    return 1;
  }

  if (has_staker_role) {
    // Validator is already staked, check if they're already in the committee.
    spdlog::info("Validator {} already has STAKER_ROLE, checking if already in committee",
                 validator_account.GetAddress());

    api::APIEthTransactionRequest get_current_committee_transaction_request{};
    get_current_committee_transaction_request.to = EnshrinedContracts::kNodeCommitteeAddress;
    get_current_committee_transaction_request.data.emplace();
    NodeCommitteeContract::GetContract().EncodeFunctionCall(
        get_current_committee_transaction_request.data->data, "getCurrentEpochCommittee");
    api::RPCResult<api::APISimulateTransactionRPCHandler::Response> committee_result =
        api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
            get_current_committee_transaction_request);

    if (!committee_result.is_ok()) {
      spdlog::fatal("getCurrentEpochCommittee eth_call request failed: {}",
                    committee_result.error());
      return 1;
    }

    std::tuple<std::vector<NodeCommitteeContract::Node::EncodedType>> encoded_nodes;
    cursor = 0;
    if (!SolidityABIDecoding::DecodeValue(committee_result->data, cursor, encoded_nodes)) {
      spdlog::fatal("Failed to decode getCurrentEpochCommittee response");
      return 1;
    }

    // Check if the validator is already in the committee.
    bool is_in_committee = false;
    for (const auto& node : std::get<0>(encoded_nodes)) {
      if (NodeCommitteeContract::Node::FromEncodedType(node).node_address ==
          validator_account.GetAddress()) {
        is_in_committee = true;
        break;
      }
    }

    if (is_in_committee) {
      spdlog::info("Validator {} is already in the current epoch committee. No action needed.",
                   validator_account.GetAddress());
      return 0;
    }

    // Validator is staked but not in committee, try to rejoin.
    spdlog::info("Validator {} is staked but not in committee, attempting to rejoin",
                 validator_account.GetAddress());

    api::RPCResult<api::APIEthTransactionReceipt> receipt = api_client.BlockingSendTransaction(
        chain_parameters, validator_account.GetECDSAPrivateKey(),
        StakingContract::CreateRejoinCommitteeTransaction(validator_account.GetPublicKeys()));
    if (!receipt) {
      spdlog::fatal("Validator Rejoin Committee transaction failed: {}", receipt);
      return 1;
    }
    if (receipt->status.value == 1) {
      spdlog::info("Validator rejoined committee in transaction hash {}", receipt->transactionHash);
      return 0;
    } else {
      spdlog::fatal(
          "Validator rejoin committee transaction failed with status 0 in transaction hash {}.",
          receipt->transactionHash);
      return 1;
    }
  }

  // Validator is not staked yet, proceed with staking.
  spdlog::info("Validator {} does not have STAKER_ROLE, proceeding with staking",
               validator_account.GetAddress());

  // Create the transaction to use the staking contract node role to add this validator.
  TransactionOwned add_transaction =
      StakingContract::CreateStakeAndAddValidatorToCommitteeTransaction(
          validator_account.GetPublicKeys());

  // And submit this using the API client.
  api::RPCResult<api::APIEthTransactionReceipt> receipt = api_client.BlockingSendTransaction(
      chain_parameters, StakingContract::kDeveloperAdminPrivateKey, add_transaction);
  if (!receipt || receipt->status.value == 0) {
    spdlog::fatal("Validator Stake and Add to Committee transaction failed: {}", receipt);
    return 1;
  } else {
    spdlog::info("Validator had its stake created in transaction hash {}",
                 receipt->transactionHash);
  }

  // Then create another transaction to grant the STAKER_ROLE so that this validator can leave the
  // committee by itself.
  TransactionOwned grant_transaction = StakingContract::CreateGrantRoleTransaction(
      StakingContract::kDeveloperAdminAddress, validator_account.GetAddress(), "STAKER_ROLE");

  // And submit this using the API client.
  receipt = api_client.BlockingSendTransaction(
      chain_parameters, StakingContract::kDeveloperAdminPrivateKey, grant_transaction);
  if (!receipt || receipt->status.value == 0) {
    spdlog::fatal("Validator Grant Role transaction failed: {}", receipt);
    return 1;
  } else {
    spdlog::info("Validator was given STAKER_ROLE in transaction hash {}",
                 receipt->transactionHash);
  }

  REACHABLE("Validator successfully staked and added to committee.");
  spdlog::info("Validator {} successfully staked and added to committee.",
               validator_account.GetAddress());
  return 0;
}

}  // namespace commands
}  // namespace somnia
