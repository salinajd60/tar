#pragma once

#include "somnia/commands/command.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class GetTestUserKeysCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string test_user_set_path{"test_user_set.bin"};
    int test_user_index{0};
    std::string output_keys_file{""};
    std::string output_address_file{""};
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
