#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>
#include <functional>

namespace somnia {
namespace commands {

class NodeCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string key_file;
    std::string protocol_version_file;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
