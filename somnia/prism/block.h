#pragma once

#include "somnia/lib/ops.h"

namespace somnia::prism {

using BlockId = std::size_t;
constexpr BlockId kInvalidBlockId = -1;
struct BlockInfo {
  BlockId block_id;
  ProgramCounter start_pc;
  std::size_t num_inputs = 0;
  std::size_t num_outputs = 0;

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "Block {} [{}] ({} > {})", block_id, IntegralToHex(start_pc),
                          num_inputs, num_outputs);
    ;
  }
};

struct BasicBlock {
  BlockInfo info;
  std::vector<EVMOp> ops;

  template <typename Output>
  auto FormatTo(Output output) const {
    output = fmt::format_to(output, "Basic {}\n", info);
    for (const auto& op : ops) {
      output = op.FormatTo(output);
      output = fmt::format_to(output, "\n");
    }
    return output;
  }
};

}  // namespace somnia::prism