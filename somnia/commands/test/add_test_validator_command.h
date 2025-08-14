#pragma once

#include "somnia/api/api_common.h"
#include "somnia/commands/command.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

// This is a command which uses a private key deployed at genesis time to manually add test
// validators to the staking committee. This will not be used in main-net as that is a privileged
// operation.
class AddTestValidatorCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url = "ws://localhost:9003";
    std::string validator_key_file = "/tmp/keys.json";
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
