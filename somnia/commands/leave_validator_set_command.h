#pragma once

#include "somnia/commands/command.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class LeaveValidatorSetCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url = "ws://localhost:9003";
    std::string validator_key_file = "/tmp/keys.json";
    bool force_leave = false;
    bool no_wait_for_leave = false;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
