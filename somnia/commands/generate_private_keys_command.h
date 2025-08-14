#pragma once

#include "somnia/commands/command.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class GeneratePrivateKeysCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string output_file{"/tmp/keys.json"};
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
