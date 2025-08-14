#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/storage/storage_database.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class CreateEpochArchiveCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string storage_database_path{"/tmp/somnia"};
    std::string output_path{"output"};
    EpochNumber min_epoch_number = 0;
    EpochNumber max_epoch_number = std::numeric_limits<EpochNumber>::max();
    uint64_t max_archives_created = std::numeric_limits<uint64_t>::max();
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
  std::uint64_t archives_created = 0;

  bool CreateSnapshotArchive(const ChainParameters& chain_parameters,
                             StorageDatabase& storage_database,
                             LedgerBlockNumber ledger_block_number);
  bool CreateReplayArchive(const ChainParameters& chain_parameters,
                           StorageDatabase& storage_database, EpochNumber epoch_number);
};

}  // namespace commands
}  // namespace somnia
