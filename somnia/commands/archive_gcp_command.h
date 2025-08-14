#pragma once

#include "somnia/commands/command.h"

namespace somnia {
namespace commands {

class ArchiveGcpCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string action;
    std::string storage_database_path;
    std::string archive_path;
    bool force;
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
