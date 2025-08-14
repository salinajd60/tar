#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common.h"
#include "somnia/parameters/parameters_loader.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class FundTestUserSetCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url = "ws://localhost:9003";
    std::string wallet_keys_path = "/tmp/keys.json";
    std::string test_user_set_path = "test_user_set.bin";
    std::string value_per_account = "0x10000000000";
    std::uint64_t account_start_index = 0;
    std::uint64_t num_accounts = 10;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
