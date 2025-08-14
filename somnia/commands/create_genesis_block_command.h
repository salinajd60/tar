#pragma once

#include "somnia/commands/command.h"
#include "somnia/genesis/genesis_state.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class CreateGenesisBlockCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    std::string test_user_set_path;
    int num_test_user_genesis_accounts{10};
    std::string eth_genesis_file;
    std::string transaction_log_hash;
    bool generate_hash_prefix = false;
    bool include_hardcoded_accounts{true};
    std::vector<std::string> genesis_validator_key_files;
    bool include_contract_development_admin{true};
    bool fund_genesis_validators{true};
    std::string genesis_delegation_address{"0x0000000000000000000000000000000000000000"};
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
