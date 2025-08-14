#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/prism/block.h"
#include "somnia/prism/prism_program_storage.h"

namespace somnia::prism {

// The EVMCompiler takes EVM bytecode of a contract and ultimately compiles it to native code. It
// does this by parsing the bytecode into EVM ops, splitting them to basic blocks, then running
// a few stages of static analysis to remove/inline as many operations possible at compile time.
//
// Currently the output of this static analysisis is transpiled to a C++ file for each contract.
//
// This C++ file is then compiled by clang into a shared library for each contract, which is then
// dynamically loaded and executed at runtime.
struct PrismCompiler {
  bool ClangCompile(ByteSpanConst contract_code, const std::string& library_file);

  Optional<PrismProgramHandle> NativeCompile(ByteSpanConst contract_code,
                                             PrismProgramStorage& program_storage,
                                             const PrismParameters& prism_parameters);

private:
  std::vector<EVMOp> ParseEVMOps(ByteSpanConst contract_code);
  std::vector<BasicBlock> SplitIntoBasicBlocks(const std::vector<EVMOp>& ops);
  std::size_t EstimateNativeCompiledCodeSize(ByteSpanConst contract_code);
};

}  // namespace somnia::prism