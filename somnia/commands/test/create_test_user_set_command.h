#pragma once

#include "somnia/commands/command.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class CreateTestUserSetCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    int num_test_users{1000};
    std::string output_path{"test_user_set.bin"};
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
