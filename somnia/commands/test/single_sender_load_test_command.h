#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common.h"
#include "somnia/parameters/parameters_loader.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class SingleSenderLoadTestCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url = "ws://localhost:9003";
    std::string wallet_keys_path = "/tmp/keys.json";
    std::uint64_t approximate_tps = 10000;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
