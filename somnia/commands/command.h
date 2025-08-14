#pragma once

#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class Command {
public:
  virtual ~Command() = default;
  virtual CLI::App* Configure(CLI::App& app) = 0;
  virtual int Execute(const CLI::App* app) = 0;
};

}  // namespace commands
}  // namespace somnia
