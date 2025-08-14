#include "somnia/commands/test/gremlin_command.h"
#include "somnia/test/gremlin/gremlin.h"
#include "somnia/test/gremlin/gremlin_strategies.h"
#include "somnia/test/gremlin/user_manager.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

using namespace somnia::gremlin;

CLI::App* GremlinCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("gremlin", "Run gremlin.");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url, "The Somnia RPC websocket URL.")
      ->required();
  cmd->add_option("--test-user-set", options.test_user_set, "Test user set file.")
      ->required()
      ->check(CLI::ExistingFile);
  cmd->add_option("--test-user-set-start-index", options.test_user_set_start_index,
                  "The starting index of test users used for Gremlin (defaults to 0).");
  cmd->add_option("--test-user-set-num-users", options.test_user_set_num_users,
                  "The number of users to take from the user set (starting from "
                  "`--test-user-set-start-index`, which defaults to 0).");
  cmd->add_option("--transaction-log", options.transaction_log,
                  "The transaction log to pull transactions from.")
      ->check(CLI::ExistingFile);
  cmd->add_option("--rpc-recording", options.rpc_recording,
                  "The rpc recording to replay rpcs from.")
      ->check(CLI::ExistingDirectory);
  cmd->add_option("--log-info-interval", options.log_info_interval_seconds,
                  fmt::format("The interval in seconds between logging strategy information "
                              "(defaults to {})",
                              options.log_info_interval_seconds));

  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int GremlinCommand::Execute(const CLI::App* app) {
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Prepare the user set for the transaction generator.
  TestUserSet whole_user_set = TestUserSet::LoadFromFile(options.test_user_set);
  // The number of users defaults to all of them after the start index.
  std::size_t test_user_set_start_index = options.test_user_set_start_index;
  std::size_t test_user_set_num_users = options.test_user_set_num_users.value_or(
      whole_user_set.NumUsers() - options.test_user_set_start_index);
  TestUserSet gremlin_user_set =
      whole_user_set.TestUserSetFromRange({test_user_set_start_index, test_user_set_num_users});
  spdlog::info("Using {} test users for Gremlin (start index {}).", test_user_set_num_users,
               test_user_set_start_index);

  UserManager gremlin_user_manager{gremlin_user_set};

  // Prepare the transaction generator.
  TransactionGenerator transaction_generator;
  if (!options.transaction_log.empty()) {
    spdlog::info("Loading transaction log...");
    auto start = MonotonicClock::now();
    transaction_generator.LoadTransactionLog(chain_parameters, options.transaction_log);
    auto elapsed = MonotonicClock::now() - start;
    spdlog::info("Loaded transaction log in {} seconds.", DurationToDoubleSeconds(elapsed));
  }

  RpcReplayer rpc_replayer{chain_parameters, transaction_generator};
  if (!options.rpc_recording.empty()) {
    spdlog::warn("Loading RPC recording...");
    rpc_replayer.LoadRpcRecording(options.rpc_recording);
  }

  if (!transaction_generator.HasAnyTransactions() && !rpc_replayer.HasAnyRpcRequests()) {
    spdlog::warn("Gremlin was given no transactions or rpcs to replay. Exiting.");
    return 0;
  }

  // Prepare Gremlin itself.
  Gremlin::Parameters gremlin_parameters;
  gremlin_parameters.chain_parameters = chain_parameters;
  gremlin_parameters.rpc_websocket_url = options.rpc_websocket_url;

  // Use the log info interval provided.
  gremlin_parameters.info_period = std::chrono::seconds(options.log_info_interval_seconds);
  spdlog::info("Using log info interval of {} seconds.", options.log_info_interval_seconds);

  Gremlin gremlin{gremlin_parameters, transaction_generator, rpc_replayer, gremlin_user_manager};

  // Add an interrupt handler to stop the chaos tester
  static std::atomic_bool should_quit = false;
  auto handle_quit = [](int) {
    spdlog::info("Received interrupt. Starting shutdown.");
    should_quit = true;
  };
  AddTerminateHandler(handle_quit);
  AddInterruptHandler(handle_quit);

  gremlin.Start();

  should_quit.wait(false);

  gremlin.Stop();

  return 0;
}

}  // namespace commands
}  // namespace somnia
