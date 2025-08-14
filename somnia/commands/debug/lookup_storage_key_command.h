#pragma once

#include "somnia/commands/command.h"
#include "somnia/storage/storage_key.h"

namespace somnia {
namespace commands {

class LookupStorageKeyCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string storage_database_path{"/tmp/somnia"};
    std::vector<std::vector<std::string>> keys;
    bool raw_output;
  };
  Options options;
};
}  // namespace commands
}  // namespace somnia
