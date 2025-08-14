#include "somnia/genesis/eth_genesis_state.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/test/in_process_deployment.h"
#include <CLI/CLI.hpp>

int main(int argc, char** argv) {
  std::string eth_genesis_file;
  int num_nodes{4};
  int test_transactions_per_second{100};
  int num_test_users{100};
  int epoch_length_override{0};
  bool disable_aot_compiler;
  Optional<std::filesystem::path> test_user_set_file;
  bool use_bls_flow = true;

  CLI::App app{"Start an in process deployment of a Somnia network"};

  // Configure the chain parameter flags.
  // If running into issues running this executable, try
  // --parameters-preset "local"
  ChainParametersFlagsRegistry flags_registry;
  flags_registry.RegisterAllFlags(app);

  app.add_option("--eth-genesis-file", eth_genesis_file, "ETH genesis file path");
  app.add_option("--num-nodes", num_nodes, "Number of nodes");
  app.add_option("--test-transactions-per-second", test_transactions_per_second,
                 "Test transactions per second");
  app.add_option("--num-test-users", num_test_users, "Number of test users");
  app.add_option("--epoch-length-override", epoch_length_override, "Override epoch length");
  app.add_flag("--disable-aot-compiler", disable_aot_compiler, "Disable AOT compiler");
  app.add_option("--test-user-set", test_user_set_file, "Test user set file.")
      ->check(CLI::ExistingFile);
  app.add_option("--use-bls-flow", use_bls_flow, "Use the BLS transaction flow");

  try {
    app.parse(argc, argv);
  } catch (const CLI::ParseError& e) {
    return app.exit(e);
  }

  // Load the genesis state
  GenesisState genesis_state;
  genesis_state.AddHardcodedAccounts();
  if (!eth_genesis_file.empty()) {
    // Load the genesis state from the ETH JSON genesis file.
    ETHGenesisState eth_genesis_state = ETHGenesisState::LoadETHGenesisState(eth_genesis_file);
    genesis_state = eth_genesis_state.GetGenesisState();
  }

  // Create the in process deployment
  InProcessDeploymentParameters in_process_deployment_parameters;
  in_process_deployment_parameters.chain_parameters = flags_registry.LoadParametersFromFlags(app);

  if (epoch_length_override > 0) {
    in_process_deployment_parameters.chain_parameters.protocol_parameters.ledger_blocks_per_epoch =
        epoch_length_override;
  }
  if (disable_aot_compiler) {
    in_process_deployment_parameters.chain_parameters.local_parameters.prism_parameters
        .enable_compiler = false;
  }

  if (test_user_set_file.has_value()) {
    in_process_deployment_parameters.test_user_set_file.emplace(*test_user_set_file);
  }

  in_process_deployment_parameters.num_nodes = num_nodes;
  in_process_deployment_parameters.num_test_users = num_test_users;
  in_process_deployment_parameters.num_transactions_per_second_per_node =
      test_transactions_per_second;
  in_process_deployment_parameters.genesis_state = genesis_state;
  in_process_deployment_parameters.use_bls_flow = use_bls_flow;
  in_process_deployment_parameters.chain_parameters.local_parameters
      .enable_historical_state_indices = true;
  InProcessDeployment in_process_deployment{in_process_deployment_parameters};

  // And sleep forever
  while (true) {
    std::this_thread::sleep_for(std::chrono::hours(10));
  }

  return 0;
}
