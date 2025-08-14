#pragma once

#include "somnia/commands/command.h"
#include "somnia/load_tester/load_tester.h"
#include "somnia/parameters/parameters_loader.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class LoadTesterCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  struct Options {
    int32_t validator_index = 0;
    int32_t num_validators = 1;
    std::string test_user_set_path = "test_user_set.bin";
    std::string rpc_websocket_url = "ws://localhost:9003";
    int32_t num_generated_transactions_per_second = 5;
    int32_t num_generated_transaction_test_accounts = 10;
    int32_t num_threads = 8;
    bool use_bls_flow = true;
    bool use_native_transaction_generator = false;
  };
  Options options;
  ChainParametersFlagsRegistry chain_parameter_flags_registry;
};

}  // namespace commands
}  // namespace somnia
