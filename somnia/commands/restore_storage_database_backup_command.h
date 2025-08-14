#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/storage/storage_database.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class RestoreStorageDatabaseBackupCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string backup_path;
    std::string target_path;
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
