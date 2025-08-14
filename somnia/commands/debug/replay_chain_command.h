#pragma once

#include "somnia/commands/command.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class ReplayChainCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string rpc_websocket_url = "ws://dream-rpc.somnia.network/ws";
    std::int64_t epoch_to_start_from = 0;
    std::int64_t epoch_to_end_on = std::numeric_limits<EpochNumber>::max();
    std::optional<std::chrono::seconds> timeout = std::nullopt;
    bool skip_history_data = false;
    bool pre_download_replay_archives = true;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
