#pragma once
#include "somnia/lib/common_basic.h"

namespace somnia {

struct PrismParameters {
  HELP("Whether we should locally compile EVM contracts")
  bool enable_compiler = false;

  HELP("Whether we should compile contracts in a background thread")
  bool compiler_run_in_background = false;

  HELP("Whether we assemble using clang or prism's native assembler")
  bool compiler_use_clang = false;

  HELP("Whether we assemble tracing capability into natively compiled programs")
  bool assemble_trace_capability = false;

  HELP("Toggles verbose log on Prism compilation and execution")
  bool verbose_logging = false;

  HELP("The local max capacity for compiled program storage")
  std::size_t max_compiled_program_storage_capacity = 1024 * 1024 * 1024;
};

}  // namespace somnia