#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common_basic.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class DumpStorageDatabaseCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string storage_database_path{"/tmp/somnia"};
    bool include_transactions = false;
    LedgerBlockNumber minimum_block_number = 0;
    LedgerBlockNumber maximum_block_number = std::numeric_limits<LedgerBlockNumber>::max();
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
