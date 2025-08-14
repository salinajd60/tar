#include "somnia/commands/leave_validator_set_command.h"

#include "somnia/api/api_client.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/contracts/staking_contract.h"
#include "somnia/state/transaction.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* LeaveValidatorSetCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("leave-validator-set", "Leaves the validator committee.");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url,
                  "The WebSocket RPC URL of the network to remove this validator from.");
  cmd->add_option("--validator-key-file", options.validator_key_file,
                  "The private keys of the validator to remove.");
  cmd->add_flag("--force-leave", options.force_leave,
                "Force the validator to leave the committee even if it is not in the committee.");
  cmd->add_flag("--no-wait-for-leave", options.no_wait_for_leave,
                "Do not wait for the validator to leave the committee before exiting.");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int LeaveValidatorSetCommand::Execute(const CLI::App* app) {
  // Load the validator account.
  crypto::PrivateKeys validator_account =
      crypto::KeyFile::CreateFromFile(options.validator_key_file).GetPrivateKeys();
  spdlog::info("Removing validator {} from network on {}", validator_account.GetAddress(),
               options.rpc_websocket_url);

  // Create the production chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Create an API client to send the transactions.
  event_loop::EventLoop event_loop{"client"};
  api::APIClientParameters parameters;
  api::APIClient api_client{parameters, event_loop, options.rpc_websocket_url};

  // Do some initial checks to ensure the validator is currently in the committee.
  // Make an eth_call request to the method.
  api::APIEthTransactionRequest transaction_request{};
  transaction_request.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction_request.data.emplace();
  NodeCommitteeContract::GetContract().EncodeFunctionCall(transaction_request.data->data,
                                                          "getCurrentEpochCommittee");
  api::RPCResult<api::APISimulateTransactionRPCHandler::Response> result =
      api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(transaction_request);

  if (!result) {
    spdlog::fatal("getCurrentEpochCommittee eth_call request failed: {}", result.error());
  }

  // Decode the Solidity type for (Node[]).
  std::tuple<std::vector<NodeCommitteeContract::Node::EncodedType>> encoded_nodes;
  std::size_t cursor = 0;
  RELEASE_ASSERT(SolidityABIDecoding::DecodeValue(result->data, cursor, encoded_nodes));
  RELEASE_ASSERT(cursor == result->data.size());

  // Check if the validator is in the committee.
  bool is_in_committee = false;
  for (const auto& encoded_node : std::get<0>(encoded_nodes)) {
    NodeCommitteeContract::Node node = NodeCommitteeContract::Node::FromEncodedType(encoded_node);
    if (node.node_address == validator_account.GetAddress()) {
      is_in_committee = true;
      break;
    }
  }

  if (!is_in_committee) {
    if (options.force_leave) {
      spdlog::warn("Validator {} is not in the committee, but force-leave is enabled, skipping",
                   validator_account.GetAddress());
    } else {
      spdlog::fatal("Validator {} is not in the committee", validator_account.GetAddress());
      return 1;
    }
  }

  // Then create another transaction from the validator itself to leave the committee.
  TransactionOwned leave_transaction =
      StakingContract::CreateLeaveCommitteeTransaction(validator_account.GetAddress());
  // Send an eth_call to simulate the transaction.
  api::APIEthTransactionRequest simulate_transaction_request{};
  simulate_transaction_request.to = leave_transaction.to;
  simulate_transaction_request.from = leave_transaction.from;
  simulate_transaction_request.data = json::HexEncodedBytes::FromSpan(leave_transaction.data);
  result = api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
      simulate_transaction_request);
  if (!result.is_ok()) {
    spdlog::error("simulated leave transaction failed: {}", result.error());
    return 1;
  }

  // And submit this using the API client.
  api::RPCResult<api::APIEthTransactionReceipt> receipt = api_client.BlockingSendTransaction(
      chain_parameters, validator_account.GetECDSAPrivateKey(), leave_transaction);
  if (!receipt || receipt->status.value == 0) {
    spdlog::fatal("Sending transaction failed: {}", receipt);
    return 1;
  }

  spdlog::info("Validator {} requested to leave committee in transaction {}",
               validator_account.GetAddress(), receipt->transactionHash);

  if (options.no_wait_for_leave) {
    spdlog::info("Wait for leave is disabled, exiting");
    return 0;
  }

  // Wait for the validator to no longer be in the committee.
  spdlog::info("Waiting for validator to leave committee...");

  // Maximum number of checks (60 * 10 seconds = 10 minutes)
  std::size_t max_retries = 60;
  auto retry_delay_seconds = std::chrono::seconds(10);

  // Poll the committee until the validator is no longer present
  for (std::size_t retry = 0; retry < max_retries; ++retry) {
    // Wait before checking (except for the first check)
    if (retry > 0) {
      std::this_thread::sleep_for(retry_delay_seconds);
    }

    // Check the current committee
    api::APIEthTransactionRequest check_committee_request{};
    check_committee_request.to = EnshrinedContracts::kNodeCommitteeAddress;
    check_committee_request.data.emplace();
    NodeCommitteeContract::GetContract().EncodeFunctionCall(check_committee_request.data->data,
                                                            "getCurrentEpochCommittee");

    api::RPCResult<api::APISimulateTransactionRPCHandler::Response> check_result =
        api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(
            check_committee_request);

    if (!check_result) {
      spdlog::warn("Failed to check committee status (retry {}/{}): {}", retry + 1, max_retries,
                   check_result.error());
      continue;
    }

    // Decode the committee members
    std::tuple<std::vector<NodeCommitteeContract::Node::EncodedType>> check_encoded_nodes;
    std::size_t check_cursor = 0;
    if (!SolidityABIDecoding::DecodeValue(check_result->data, check_cursor, check_encoded_nodes) ||
        check_cursor != check_result->data.size()) {
      spdlog::warn("Failed to decode committee data (retry {}/{})", retry + 1, max_retries);
      continue;
    }

    // Check if the validator is still in the committee
    bool still_in_committee = false;
    for (const auto& encoded_node : std::get<0>(check_encoded_nodes)) {
      NodeCommitteeContract::Node node = NodeCommitteeContract::Node::FromEncodedType(encoded_node);
      if (node.node_address == validator_account.GetAddress()) {
        still_in_committee = true;
        break;
      }
    }

    if (!still_in_committee) {
      spdlog::info("Validator {} successfully left the committee", validator_account.GetAddress());
      return 0;
    }

    spdlog::info("Validator still in committee, waiting... (check {}/{})", retry + 1, max_retries);
  }

  // If we reach here, the validator is still in the committee after all retries
  spdlog::error("Timeout: Validator {} is still in the committee after {} seconds",
                validator_account.GetAddress(), max_retries * retry_delay_seconds);
  return 1;
}

}  // namespace commands
}  // namespace somnia
