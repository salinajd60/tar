#pragma once

#include "somnia/commands/command.h"
#include "somnia/lib/common.h"
#include "somnia/test/transaction_generator.h"

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class ExecutionBenchmarkCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  void RunBenchmark(const std::string& name, TransactionGenerator& transaction_generator);
};

}  // namespace commands
}  // namespace somnia
