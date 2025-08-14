#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"

namespace somnia::prism {
using JumpDestinationMap = UnorderedMap<ProgramCounter, std::uint32_t>;

// PrismProgram is the output of an EVM program natively compiled and assembled by
// Prism, consisting of a view to the output x86-64 assembly code as well as heap-allocated
// dependencies required to execute it.
struct PrismProgram {
  struct Dependencies {
    Dependencies() : jump_map{std::make_unique<JumpDestinationMap>()} {}

    bool AddJumpMapEntry(ProgramCounter evm_pc, std::uint32_t program_offset) {
      return jump_map->emplace(evm_pc, program_offset).second;
    }

    const void* GetJumpMapAddress() const {
      return jump_map.get();
    }

  private:
    // The jump table is allocated on the heap, as it must have a fixed address to be accessed by
    // the assembled Prism program.
    std::unique_ptr<JumpDestinationMap> jump_map;
  };

  ByteSpanConst code;
  Dependencies dependencies;
};
}  // namespace somnia::prism