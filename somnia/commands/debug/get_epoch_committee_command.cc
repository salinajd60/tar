#include "somnia/commands/debug/get_epoch_committee_command.h"
#include "somnia/api/api_client.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/lib/json.h"
#include "somnia/lib/logging.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* GetEpochCommitteeCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("get-epoch-committee", "Get the current epoch committee.");

  cmd->add_option("--rpc-url", options.rpc_url, "The RPC URL to fetch the current committee from.")
      ->required();
  cmd->add_option("--epoch", options.epoch_type, "Which epoch to get the committee for.")
      ->default_val("CURRENT")
      ->transform(CLI::IsMember({"CURRENT", "NEXT", "FUTURE"}, CLI::ignore_case));

  return cmd;
}

int GetEpochCommitteeCommand::Execute(const CLI::App* app) {
  OnlyLogToStderr();
  event_loop::EventLoop event_loop{"get-epoch-committee"};
  api::APIClientParameters api_client_parameters;
  api::APIClient api_client{api_client_parameters, event_loop, options.rpc_url};

  std::string function_name;
  if (options.epoch_type == "CURRENT") {
    function_name = "getCurrentEpochCommittee";
  } else if (options.epoch_type == "NEXT") {
    function_name = "getNextEpochCommittee";
  } else if (options.epoch_type == "FUTURE") {
    spdlog::warn(
        "Using epoch FUTURE may result in a revert if the epoch hasn't been finalised yet.");
    function_name = "getFinalisedNodes";
  } else {
    UNREACHABLE;
  }

  spdlog::info("Querying epoch {} using {}...", options.epoch_type, function_name);

  // Make an eth_call request to the method.
  api::APIEthTransactionRequest transaction_request{};
  transaction_request.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction_request.data.emplace();
  NodeCommitteeContract::GetContract().EncodeFunctionCall(transaction_request.data->data,
                                                          function_name);
  api::RPCResult<api::APISimulateTransactionRPCHandler::Response> result =
      api_client.BlockingRunRequest<api::APISimulateTransactionRPCHandler>(transaction_request);

  if (!result) {
    spdlog::fatal("eth_call request failed: {}", result.error());
  }

  // Decode the Solidity type for (Node[]).
  std::tuple<std::vector<NodeCommitteeContract::Node::EncodedType>> encoded_nodes;
  std::size_t cursor = 0;
  RELEASE_ASSERT(SolidityABIDecoding::DecodeValue(result->data, cursor, encoded_nodes));
  RELEASE_ASSERT(cursor == result->data.size());

  // And extract that into nodes.
  std::vector<NodeInfo> nodes;
  for (const auto& encoded_node : std::get<0>(encoded_nodes)) {
    nodes.emplace_back(
        NodeInfo::FromNode(NodeCommitteeContract::Node::FromEncodedType(encoded_node)));
  }

  // Serialise this as JSON, and print it to stdout.
  std::cout << json::SerialiseJSONPretty(nodes) << std::endl;

  return 0;
}

}  // namespace commands
}  // namespace somnia
