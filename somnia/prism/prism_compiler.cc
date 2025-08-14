#include "somnia/prism/prism_compiler.h"

#include "prism_codegen.h"
#include "somnia/lib/ops.h"
#include "somnia/prism/block.h"
#include "somnia/prism/clang.h"
#include "somnia/prism/parameters.h"
#include "somnia/prism/prism_assembler.h"
#include "somnia/prism/prism_program_storage.h"
#include "somnia/prism/prism_static_analyzer.h"

namespace somnia::prism {

bool PrismCompiler::ClangCompile(ByteSpanConst contract_code, const std::string& library_file) {
  // Parse the contract code into ops.
  auto all_ops = ParseEVMOps(contract_code);

  // Split the ops into basic blocks.
  auto basic_blocks = SplitIntoBasicBlocks(all_ops);

  // Statically analyze the program.
  auto analysed_program = StaticAnalyzer::Analyze(basic_blocks);

  // Generate the C++ code.
  auto generated_code = PrismCodegen::GenerateCodeForAnalysedProgram(analysed_program);

  // Write the code to a file.
  WriteStringFile("/tmp/generated_program.h", generated_code);

  // Then compile with Clang.
  return ClangCompiler::CompileCpp(generated_code, library_file);
}

Optional<PrismProgramHandle> PrismCompiler::NativeCompile(ByteSpanConst contract_code,
                                                          PrismProgramStorage& program_storage,
                                                          const PrismParameters& prism_parameters) {
  // Check whether we likely have capacity to store the compiled program.
  if (program_storage.GetRemainingCapacity() < EstimateNativeCompiledCodeSize(contract_code)) {
    // We may not have capacity to store this program. Fail the compilation early.
    return std::nullopt;
  }

  // Parse the contract code into ops.
  auto all_ops = ParseEVMOps(contract_code);

  // Split the ops into basic blocks.
  auto basic_blocks = SplitIntoBasicBlocks(all_ops);
  if (prism_parameters.verbose_logging) {
    for (const auto& block : basic_blocks) {
      spdlog::debug("{}", block);
    }
  }

  // Statically analyze the program.
  auto analysed_program = StaticAnalyzer::Analyze(basic_blocks);
  if (prism_parameters.verbose_logging) {
    for (const auto& block : analysed_program.GetAnalysedBlocks()) {
      spdlog::debug("{}", block);
    }
  }

  // Then assemble the program.
  assembler::PrismAssembler assembler(analysed_program, prism_parameters);
  return assembler.AssembleProgram(program_storage);
}

std::vector<EVMOp> PrismCompiler::ParseEVMOps(ByteSpanConst contract_code) {
  std::vector<EVMOp> ops;
  ops.clear();
  for (std::size_t pc = 0; pc < contract_code.size(); pc++) {
    EVMOp op;
    op.pc = pc;
    op.op_code = static_cast<EVMOpCode>(contract_code[pc]);
    if (IsPush(op.op_code)) {
      // This op is pushing a constant.
      op.pushed_value = 0;

      std::size_t number_of_bytes = PushIndex(op.op_code);
      RELEASE_ASSERT(number_of_bytes <= 32);

      if (pc + 1 + number_of_bytes >= contract_code.size()) {
        // This constant is outside of the contract code. We need to pad it with zeros.

        for (std::size_t byte_index = 0; byte_index < number_of_bytes; byte_index++) {
          std::size_t contract_byte_index = pc + 1 + byte_index;
          std::uint8_t byte = 0;
          if (contract_byte_index < contract_code.size()) {
            byte = contract_code[contract_byte_index];
          }
          memcpy(reinterpret_cast<std::uint8_t*>(&op.pushed_value) + byte_index, &byte, 1);
        }
      } else {
        // The value is little-endian in the contract code. Convert it to big-endian then set it to
        // the lower bytes of the pushed value.
        for (std::size_t byte_index = 0; byte_index < number_of_bytes; byte_index++) {
          memcpy(reinterpret_cast<std::uint8_t*>(&op.pushed_value) + byte_index,
                 &contract_code[pc + number_of_bytes - byte_index], 1);
        }
      }
      pc += number_of_bytes;
    }
    ops.push_back(op);
  }
  return ops;
}

std::vector<BasicBlock> PrismCompiler::SplitIntoBasicBlocks(const std::vector<EVMOp>& ops) {
  if (ops.empty()) {
    return {};
  }

  // Collect the start indices of each block.
  std::vector<std::size_t> block_start_indices;
  block_start_indices.emplace_back(0);
  for (std::size_t op_index = 1; op_index < ops.size(); op_index++) {
    EVMOp op = ops[op_index];
    if (op.op_code == EVMOpCode::JUMPDEST || IsTerminatingOp(ops[op_index - 1].op_code)) {
      // This is the start of a new block.
      block_start_indices.emplace_back(op_index);
    }
  }
  block_start_indices.emplace_back(ops.size());

  // Then collect the blocks.
  std::vector<BasicBlock> blocks;
  std::size_t next_block_id = 0;
  for (std::size_t i = 0; i < block_start_indices.size() - 1; i++) {
    std::size_t op_start_index = block_start_indices[i];
    std::size_t op_end_index = block_start_indices[i + 1];
    BasicBlock block;
    block.info.start_pc = ops[op_start_index].pc;
    block.info.block_id = next_block_id++;

    for (std::size_t k = op_start_index; k < op_end_index; k++) {
      block.ops.emplace_back(ops[k]);
      auto op_info = ops[k].GetOpCodeInfo();

      // Adjust the block stack input/output based on this op.
      if (block.info.num_outputs >= op_info.num_elements_popped) {
        block.info.num_outputs -= op_info.num_elements_popped;
      } else {
        block.info.num_inputs += op_info.num_elements_popped - block.info.num_outputs;
        block.info.num_outputs = 0;
      }
      block.info.num_outputs += op_info.num_elements_added;
    }

    blocks.emplace_back(std::move(block));
  }
  return blocks;
}

std::size_t PrismCompiler::EstimateNativeCompiledCodeSize(ByteSpanConst contract_code) {
  // This returns a pessimistic estimate of the compiled program size in bytes when assembled
  // natively by Prism.
  // TODO: Have a better estimate
  return contract_code.size() * 20;
}

}  // namespace somnia::prism