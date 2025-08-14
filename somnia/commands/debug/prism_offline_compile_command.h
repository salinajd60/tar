#pragma once

#include "somnia/commands/command.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class PrismOfflineCompileCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url = "ws://dream-rpc.somnia.network/ws";
    std::string hex_contract_address;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
