#include "commands/restore_storage_database_backup_command.h"
#include "commands/test/execution_benchmark_command.h"
#include "commands/test/single_sender_load_test_command.h"
#include "somnia/commands/archive_gcp_command.h"
#include "somnia/commands/archive_tar_command.h"
#include "somnia/commands/create_epoch_archive_command.h"
#include "somnia/commands/create_genesis_block_command.h"
#include "somnia/commands/debug/count_total_balance_command.h"
#include "somnia/commands/debug/dump_epoch_committee_overrides_command.h"
#include "somnia/commands/debug/dump_storage_database_command.h"
#include "somnia/commands/debug/get_epoch_committee_command.h"
#include "somnia/commands/debug/lookup_storage_key_command.h"
#include "somnia/commands/debug/prism_offline_compile_command.h"
#include "somnia/commands/debug/replay_chain_command.h"
#include "somnia/commands/generate_private_keys_command.h"
#include "somnia/commands/get_validator_info_command.h"
#include "somnia/commands/join_validator_set_command.h"
#include "somnia/commands/leave_validator_set_command.h"
#include "somnia/commands/node_command.h"
#include "somnia/commands/reset_starting_block_command.h"
#include "somnia/commands/test/add_test_validator_command.h"
#include "somnia/commands/test/create_test_user_set_command.h"
#include "somnia/commands/test/fund_test_user_set_command.h"
#include "somnia/commands/test/get_test_user_keys_command.h"
#include "somnia/commands/test/gremlin_command.h"
#include "somnia/commands/test/load_tester_command.h"
#include "somnia/commands/test/remove_test_validator_command.h"
#include "somnia/lib/common.h"
#include "somnia/parameters/parameters_loader.h"
#include <CLI/CLI.hpp>
#include <memory>

using namespace somnia;

int main(int argc, char** argv) {
  SetProcessName("somnia");

  CLI::App app{};
  app.require_subcommand(1);
  app.fallthrough();
  app.name("somnia");
  app.set_version_flag("-v,--version", kBuildVersion);

  // Add a flag to duplicate the log.
  std::string log_file;
  std::uint64_t max_log_file_size = 256ull * 1024 * 1024;
  std::uint64_t max_log_line_size = 8 * 1024;
  app.add_option("--log-file", log_file, "File to write logs to.");
  app.add_option("--max-log-file-size", max_log_file_size,
                 "The maximum size in bytes before the log file is rotated.");
  app.add_option("--max-log-line-size", max_log_line_size,
                 "The maximum log line size in bytes, beyond which the line will be truncated.");

  // Add a verbose log flag.
  bool verbose_mode = false;
  app.add_flag("--verbose", verbose_mode, "Output verbose logs.");

  // Create and store command instances
  std::vector<std::unique_ptr<commands::Command>> root_commands;
  // Main commands
  root_commands.push_back(std::make_unique<commands::NodeCommand>());
  root_commands.push_back(std::make_unique<commands::GeneratePrivateKeysCommand>());
  root_commands.push_back(std::make_unique<commands::CreateGenesisBlockCommand>());
  root_commands.push_back(std::make_unique<commands::CreateEpochArchiveCommand>());
  root_commands.push_back(std::make_unique<commands::ResetStartingBlockCommand>());
  root_commands.push_back(std::make_unique<commands::GetValidatorInfoCommand>());
  root_commands.push_back(std::make_unique<commands::RestoreStorageDatabaseBackupCommand>());
  root_commands.push_back(std::make_unique<commands::JoinValidatorSetCommand>());
  root_commands.push_back(std::make_unique<commands::LeaveValidatorSetCommand>());
  root_commands.push_back(std::make_unique<commands::ArchiveGcpCommand>());
  root_commands.push_back(std::make_unique<commands::ArchiveTarCommand>());

  // Test subcommand and its nested commands
  std::vector<std::unique_ptr<commands::Command>> test_commands;
  test_commands.push_back(std::make_unique<commands::CreateTestUserSetCommand>());
  test_commands.push_back(std::make_unique<commands::GetTestUserKeysCommand>());
  test_commands.push_back(std::make_unique<commands::LoadTesterCommand>());
  test_commands.push_back(std::make_unique<commands::FundTestUserSetCommand>());
  test_commands.push_back(std::make_unique<commands::GremlinCommand>());
  test_commands.push_back(std::make_unique<commands::AddTestValidatorCommand>());
  test_commands.push_back(std::make_unique<commands::RemoveTestValidatorCommand>());
  test_commands.push_back(std::make_unique<commands::ReplayChainCommand>());
  test_commands.push_back(std::make_unique<commands::SingleSenderLoadTestCommand>());
  test_commands.push_back(std::make_unique<commands::ExecutionBenchmarkCommand>());

  // Debug subcommand and its nested commands
  std::vector<std::unique_ptr<commands::Command>> debug_commands;
  debug_commands.push_back(std::make_unique<commands::DumpEpochCommitteeOverridesCommand>());
  debug_commands.push_back(std::make_unique<commands::DumpStorageDatabaseCommand>());
  debug_commands.push_back(std::make_unique<commands::GetEpochCommitteeCommand>());
  debug_commands.push_back(std::make_unique<commands::LookupStorageKeyCommand>());
  debug_commands.push_back(std::make_unique<commands::CountTotalBalanceCommand>());
  debug_commands.push_back(std::make_unique<commands::PrismOfflineCompileCommand>());

  // Configure all commands and store their CLI::App pointers
  std::map<CLI::App*, std::unique_ptr<commands::Command>> command_apps;
  for (auto& cmd : root_commands) {
    command_apps[cmd->Configure(app)] = std::move(cmd);
  }
  auto* test_cmd =
      app.add_subcommand("test", "Commands for testing purposes")->require_subcommand(1);
  for (auto& cmd : test_commands) {
    command_apps[cmd->Configure(*test_cmd)] = std::move(cmd);
  }

  auto* debug_cmd =
      app.add_subcommand("debug", "Commands for debug purposes")->require_subcommand(1);
  for (auto& cmd : debug_commands) {
    command_apps[cmd->Configure(*debug_cmd)] = std::move(cmd);
  }

  try {
    app.parse(argc, argv);
  } catch (const CLI::ParseError& e) {
    if (e.get_exit_code() != 0) {
      std::cerr << app.help() << std::endl;
    }
    return app.exit(e);
  }

  // Duplicate the log.
  if (!log_file.empty()) {
    spdlog::info("Duplicating log output to {}", log_file);
    DuplicateOutputToFile(log_file, max_log_file_size);
  }

  // Set the maximum log line size.
  LoggingInitialiser::OverrideFormatter(max_log_line_size);

  // Set the log level.
  if (verbose_mode) {
    spdlog::set_level(spdlog::level::debug);
  } else {
    spdlog::set_level(spdlog::level::info);
  }

  // Find and execute the selected command
  for (const auto& [app_ptr, cmd] : command_apps) {
    if (app_ptr->parsed()) {
      return cmd->Execute(app_ptr);
    }
  }

  return 0;
}
