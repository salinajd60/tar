#include "somnia/commands/join_validator_set_command.h"

#include "somnia/api/api_client.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/api/handlers/eth_api_types.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/contracts/staking_contract.h"
#include "somnia/state/transaction.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* JoinValidatorSetCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("join-validator-set",
                                 "Joins the validator committee. Assumes that the validator is "
                                 "already staked, and that the validator has the STAKER_ROLE.");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url,
                  "The WebSocket RPC URL of the network to add this validator to.");
  cmd->add_option("--validator-key-file", options.validator_key_file,
                  "The private keys of the validator to add.");
  cmd->add_flag(
      "--force-join", options.force_join,
      "Force the validator to join the committee, even if it is already in the committee.");

  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int JoinValidatorSetCommand::Execute(const CLI::App* app) {
  // Load the validator account.
  crypto::PrivateKeys validator_account =
      crypto::KeyFile::CreateFromFile(options.validator_key_file).GetPrivateKeys();
  spdlog::info("Adding validator {} to network on {}", validator_account.GetAddress(),
               options.rpc_websocket_url);

  // Create the production chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Create an API client to send the transactions.
  event_loop::EventLoop event_loop{"client"};
  api::APIClientParameters parameters;
  api::APIClient api_client{parameters, event_loop, options.rpc_websocket_url};

  // Do some initial checks to ensure the validator is able to join the committee.
  api::APIEthTransactionRequest has_role_transaction_request{};
  has_role_transaction_request.to = EnshrinedContracts::kStakingContractAddress;
  has_role_transaction_request.data.emplace();
  const auto role_hash = Keccak256::HashData(StringViewToByteSpan("STAKER_ROLE"));
  StakingContract::GetContract().EncodeFunctionCall(has_role_transaction_request.data->data,
                                                    "hasRole", role_hash,
                                                    validator_account.GetAddress());
  api::RPCResult<api::APISimulateTransactionRPCHandler::Response> result =
      api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
          has_role_transaction_request);

  if (!result.is_ok()) {
    spdlog::fatal("hasRole eth_call request failed: {}", result.error());
    return 1;
  }
  bool has_role;
  std::size_t cursor = 0;
  RELEASE_ASSERT(SolidityABIDecoding::DecodeValue(result->data, cursor, has_role));
  if (!has_role) {
    spdlog::fatal("Validator does not have the STAKER_ROLE");
    return 1;
  }

  // Check if the validator is already in the committee.
  api::APIEthTransactionRequest get_current_committee_transaction_request{};
  get_current_committee_transaction_request.to = EnshrinedContracts::kNodeCommitteeAddress;
  get_current_committee_transaction_request.data.emplace();
  NodeCommitteeContract::GetContract().EncodeFunctionCall(
      get_current_committee_transaction_request.data->data, "getCurrentEpochCommittee");
  result = api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
      get_current_committee_transaction_request);

  if (!result) {
    spdlog::fatal("getCurrentEpochCommittee eth_call request failed: {}", result.error());
  }

  std::tuple<std::vector<NodeCommitteeContract::Node::EncodedType>> encoded_nodes;
  cursor = 0;
  RELEASE_ASSERT(SolidityABIDecoding::DecodeValue(result->data, cursor, encoded_nodes));
  RELEASE_ASSERT(cursor == result->data.size());

  // Check if the validator is already in the committee.
  for (const auto& node : std::get<0>(encoded_nodes)) {
    if (NodeCommitteeContract::Node::FromEncodedType(node).node_address ==
        validator_account.GetAddress()) {
      spdlog::info("Validator is already in the current epoch committee");
      if (!options.force_join) {
        spdlog::info("Use --force-join to force the validator to join the committee");
        return 1;
      }
      spdlog::info("Force joining the validator to the committee");
    }
  }

  // Send an eth_call to simulate the transaction.
  auto join_committee_transaction =
      StakingContract::CreateRejoinCommitteeTransaction(validator_account.GetPublicKeys());
  api::APIEthTransactionRequest simulate_transaction_request{};
  simulate_transaction_request.to = join_committee_transaction.to;
  simulate_transaction_request.from = join_committee_transaction.from;
  simulate_transaction_request.data =
      json::HexEncodedBytes::FromSpan(join_committee_transaction.data);
  result = api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
      simulate_transaction_request);
  if (!result.is_ok()) {
    spdlog::error("simulated transaction failed: {}", result.error());
    return 1;
  }

  // Try and send a transaction which re-joins the committee
  api::RPCResult<api::APIEthTransactionReceipt> receipt = api_client.BlockingSendTransaction(
      chain_parameters, validator_account.GetECDSAPrivateKey(), join_committee_transaction);
  if (!receipt || receipt->status.value == 0) {
    spdlog::fatal("Sending transaction failed: {}", receipt);
    return 1;
  }
  if (receipt->status.value == 1) {
    spdlog::info("Validator rejoined committee in transaction hash {}", receipt->transactionHash);
    return 0;
  }

  return 0;
}

}  // namespace commands
}  // namespace somnia
