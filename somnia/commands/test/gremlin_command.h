#pragma once

#include "somnia/commands/command.h"
#include "somnia/parameters/parameters.h"
#include "somnia/parameters/parameters_loader.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class GremlinCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url;
    std::filesystem::path test_user_set;
    std::size_t test_user_set_start_index = 0;
    std::optional<std::size_t> test_user_set_num_users;
    std::filesystem::path transaction_log;
    std::filesystem::path rpc_recording;
    std::uint64_t log_info_interval_seconds = 5;
    ChainParameters chain_parameters;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
