#include "somnia/commands/debug/prism_offline_compile_command.h"
#include "somnia/api/api_client.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/lib/address.h"

namespace somnia {
namespace commands {

CLI::App* PrismOfflineCompileCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("prism-compile", "Compiles the contract code of a given address.");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url,
                  "The WebSocket RPC URL of the network to query the contract code from.");
  cmd->add_option("--contract-address", options.hex_contract_address,
                  "The contract address to compile.")
      ->required();
  return cmd;
}

int PrismOfflineCompileCommand::Execute(const CLI::App* app) {
  // Enable debug logs for this command.
  spdlog::set_level(spdlog::level::debug);

  // Create the chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);
  auto& prism_parameters = chain_parameters.local_parameters.prism_parameters;

  // And override prism settings for debugging.
  prism_parameters.compiler_run_in_background = false;
  prism_parameters.compiler_use_clang = false;
  prism_parameters.enable_compiler = true;
  prism_parameters.verbose_logging = true;

  // Parse the contract address input.
  Address contract_address = HexStringToAddress(options.hex_contract_address);
  spdlog::info("Looking up code on account {}.", contract_address);

  // Create an API client to send a eth_getCode RPC.
  event_loop::EventLoop event_loop{"api_client"};
  api::APIClientParameters api_client_parameters;
  api::APIClient api_client{api_client_parameters, event_loop, options.rpc_websocket_url};
  auto response = api_client.BlockingRunRequest<api::APIGetCodeRPCHandler>(contract_address);
  if (!response) {
    spdlog::critical("Failed to send eth_getCode RPC with error {}.", response.error());
    return 1;
  }

  if (response->data.empty()) {
    spdlog::critical("Account with address {} does not have any code.", contract_address);
    return 1;
  }

  // Compile the contract.
  prism::PrismCompiler compiler;
  prism::PrismProgramStorage program_storage{chain_parameters};
  compiler.NativeCompile(response->data, program_storage,
                         chain_parameters.local_parameters.prism_parameters);

  return 0;
}

}  // namespace commands
}  // namespace somnia
