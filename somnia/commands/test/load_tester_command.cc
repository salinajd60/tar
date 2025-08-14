#include "somnia/commands/test/load_tester_command.h"

#include "somnia/parameters/parameters_loader.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "somnia/test/transaction_generators/native_token.h"
#include "somnia/transport/metrics_server.h"

namespace somnia {
namespace commands {

CLI::App* LoadTesterCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("load-tester", "Run load testing against a node");

  cmd->add_option("--validator-index", options.validator_index,
                  "The index of the validator in the validator set");
  cmd->add_option("--num-validators", options.num_validators, "Number of validators");
  cmd->add_option("--test-user-set-path", options.test_user_set_path, "Path to test user set file");
  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url, "Node websocket URL");
  cmd->add_option("--num-generated-transactions-per-second",
                  options.num_generated_transactions_per_second, "Transactions per second");
  cmd->add_option("--num-generated-transaction-test-accounts",
                  options.num_generated_transaction_test_accounts, "Number of test accounts");
  cmd->add_option("--num-threads", options.num_threads, "Number of worker threads");
  cmd->add_option("--use-bls-flow", options.use_bls_flow,
                  "Whether to use the BLS transaction flow.");
  cmd->add_option("--use-native-transaction-generator", options.use_native_transaction_generator,
                  "Whether to use native transactions or ERC-20 transactions.");

  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int LoadTesterCommand::Execute(const CLI::App* app) {
  SetProcessName("somnia_load_tester");

  // Load the chain parameters
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Start the metrics server
  MetricsServer metrics_server{chain_parameters.local_parameters.metrics_listen_address,
                               chain_parameters.local_parameters.metrics_port, std::nullopt,
                               std::nullopt};

  // Load the generated test transaction user set as different from the validators
  TestUserSet generated_test_transaction_accounts;
  {
    TestUserSet full_test_user_set = TestUserSet::LoadFromFile(options.test_user_set_path);
    generated_test_transaction_accounts = full_test_user_set.TestUserSetFromRange(
        {static_cast<std::size_t>(options.num_validators),
         static_cast<std::size_t>(options.num_generated_transaction_test_accounts)});
  }

  spdlog::info("Loaded {} generated test transaction accounts.",
               generated_test_transaction_accounts.NumUsers());

  // Create the transaction generator.
  std::unique_ptr<TransactionGenerator> transaction_generator;
  if (options.use_native_transaction_generator) {
    transaction_generator = std::make_unique<NativeBalanceTransactionGenerator>();
  } else {
    transaction_generator = std::make_unique<ERC20TransactionGenerator>();
  }

  // Create the load tester parameters
  LoadTester::Parameters parameters;
  parameters.chain_parameters = chain_parameters;

  // Limit the generated test transaction senders to a particular shard of users for this validator
  auto sender_range = generated_test_transaction_accounts.GetRange().Split(
      options.num_validators)[options.validator_index];
  TestUserSet load_tester_sender_user_set =
      generated_test_transaction_accounts.TestUserSetFromRange(sender_range);
  parameters.num_workers = options.num_threads;
  parameters.num_transactions_per_second = options.num_generated_transactions_per_second;
  parameters.rpc_websocket_url = options.rpc_websocket_url;
  parameters.use_bls_flow = options.use_bls_flow;

  // Create and start the load tester
  LoadTester load_tester(parameters, *transaction_generator, generated_test_transaction_accounts,
                         load_tester_sender_user_set);
  load_tester.Start();

  // Block forever
  while (true) {
    std::this_thread::sleep_for(std::chrono::seconds(1000));
  }
  return 0;
}

}  // namespace commands
}  // namespace somnia
