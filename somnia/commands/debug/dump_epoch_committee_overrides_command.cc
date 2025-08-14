#include "somnia/commands/debug/dump_epoch_committee_overrides_command.h"
#include "somnia/lib/json_encoding.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* DumpEpochCommitteeOverridesCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("dump-epoch-committee-overrides",
                                 "Dump the currently configured epoch commitee overrides. This "
                                 "command can take most of the same parameters as `somnia node`.");

  cmd->add_option("-o,--out-file", options.out_file,
                  "The file to dump the epoch committee overrides to.")
      ->required();

  // Add the ChainParameter command line flags - this is mainly so you can supply a parameters
  // preset, in case where the epoch overrides are different in different presets.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int DumpEpochCommitteeOverridesCommand::Execute(const CLI::App* app) {
  // Load the chain parameters
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  std::string overrides_string = json::SerialiseJSONPretty(
      chain_parameters.protocol_parameters.epoch_committee_override_parameters.overrides);

  WriteStringFile(options.out_file, overrides_string);

  spdlog::info("Dumped epoch commitee overrides to {}", options.out_file);

  return 0;
}

}  // namespace commands
}  // namespace somnia
