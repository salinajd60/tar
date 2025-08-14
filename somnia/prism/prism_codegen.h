#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/prism/block.h"
#include "somnia/prism/prism_static_analyzer.h"
#include "somnia/prism/prism_static_analyzer_types.h"

namespace somnia::prism {

struct PrismCodegen {
  static std::string
  GenerateCodeForAnalysedProgram(const StaticallyAnalysedProgram& analysed_program) {
    std::stringstream output;

    // The compiler keeps a running counter of static gas consumed by EVM ops.
    // To maintain correctness, gas must be consumed by the environment's resource manager via
    // `WriteTryConsumeGas()` on running:
    // - Any call-frame op (CALL and CREATE variations)
    // - Any terminating op (STOP, RETURN, REVERT, SELFDESTRUCT)
    // - Any op marking the end of a basic block (JUMP/JUMPI, the compiler does not fall through
    // between blocks)
    // - The GAS op
    // This must match the interpreter semantics described in `evm_interpreter.h`.
    std::uint64_t running_static_gas = 0;

    // Decide which blocks to inline.
    UnorderedSet<BlockId> blocks_to_inline;
    {
      UnorderedMap<BlockId, std::size_t> targets_per_block;
      for (const auto& block : analysed_program.GetAnalysedBlocks()) {
        for (BlockId target : block.exit.static_jump_targets) {
          if (target == kInvalidBlockId) {
            // This is an invalid jump target, skip.
            continue;
          }
          targets_per_block[target]++;
        }
      }

      for (const auto& block : analysed_program.GetAnalysedBlocks()) {
        if (targets_per_block[block.info.block_id] <= 1 &&
            block.exit.type != BlockExit::Type::TERMINATES) {
          blocks_to_inline.emplace(block.info.block_id);
        }
      }
    }

    // Forward declare each block.
    for (const auto& block : analysed_program.GetAnalysedBlocks()) {
      output << "PRESERVE_NO_REGISTERS EvmCallFrameResult BasicBlock" << block.info.block_id
             << "(EvmExecutionEnvironment& executor, "
                "PrismProgramState& state);"
             << std::endl;

      if (blocks_to_inline.count(block.info.block_id)) {
        // This block is being inlined. Create a non-inlined version for the dynamic jump function
        // to call.
        output << "NO_INLINE PRESERVE_NO_REGISTERS EvmCallFrameResult NonInlinedBasicBlock"
               << block.info.block_id
               << "(EvmExecutionEnvironment& executor, "
                  "PrismProgramState& state){"
               << std::endl;
        output << "\tMUST_TAIL return BasicBlock" << block.info.block_id << "(executor, state);"
               << std::endl;
        output << "}" << std::endl;
      }
    }

    // Create the DynamicJump function.
    {
      output << "NO_INLINE PRESERVE_NO_REGISTERS EvmCallFrameResult "
                "DynamicJump(EvmExecutionEnvironment& executor, PrismProgramState& state) {"
             << std::endl;
      output << "\tswitch(state.dynamic_target){" << std::endl;
      for (auto& [pc, block_id] : analysed_program.GetBlockProgramCounterMapping()) {
        output << "\t\tcase " << pc << ":" << std::endl;
        if (blocks_to_inline.count(block_id)) {
          // This block is being inlined. Call the non-inlined version for the dynamic jump.
          output << "\t\t\tMUST_TAIL return NonInlinedBasicBlock" << block_id
                 << "(executor, state);" << std::endl;
        } else {
          // This block is already not-inlined.
          output << "\t\t\tMUST_TAIL return BasicBlock" << block_id << "(executor, state);"
                 << std::endl;
        }
        output << "\t\t\tbreak;" << std::endl;
      }
      output << "\t\tdefault:" << std::endl;
      output << "\t\t\treturn executor.RunREVERT(0, 0);" << std::endl;
      output << "\t}" << std::endl;
      output << "}" << std::endl;
    }

    // Create the entrypoint function.
    {
      output << "EvmCallFrameResult RunProgram(EvmExecutionEnvironment& executor, Stack& "
                "stack) {"
             << std::endl;
      output << "\tPrismProgramState state{stack.Reset(), 0};" << std::endl;
      output << "\treturn BasicBlock0(executor, state);" << std::endl;
      output << "}" << std::endl;
    }

    // Add each block invocation.
    for (const auto& block : analysed_program.GetAnalysedBlocks()) {
      // Create the attributes for this block.
      std::string block_attributes = "PRESERVE_NO_REGISTERS";
      if (blocks_to_inline.count(block.info.block_id)) {
        block_attributes += " FORCE_INLINE";
      }

      // Create the function for this basic block.
      output << block_attributes << " EvmCallFrameResult BasicBlock" << block.info.block_id
             << "(EvmExecutionEnvironment& executor, "
                "PrismProgramState& state) {"
             << std::endl;

      output << "\tDEBUG_ASSERT(Stack::Size(state.stack) >= " << block.info.num_inputs << ");"
             << std::endl;

      // Adjust virtual stack cursor.
      std::int32_t entry_stack_adjustment =
          (int)block.max_stack_height - (int)block.info.num_inputs;
      std::int32_t exit_stack_adjustment =
          (int)block.info.num_outputs - (int)block.max_stack_height;
      bool has_made_exit_adjustment = false;
      bool has_conditional_jump = false;
      WriteCursorAdjustment(output, entry_stack_adjustment);

      // Add the ops.
      for (const auto& op : block.ops) {
        Match(
            op,
            [&](const AnalysedMoveOp& op) {
              // This op is an optimisation of an EVM SWAP, which does not require an updated gas to
              // exectute. No need to account for gas here.

              // Moving a value in a stack is equivalent to a Dup operation.
              output << "\tStack::Dup(state.stack, "
                     << block.max_stack_height - op.from_stack_location - 1 << ", "
                     << block.max_stack_height - op.to_stack_location - 1 << ");" << std::endl;
            },
            [&](const AnalysedSwapOp& op) {
              // This op is an optimisation of an EVM SWAP, which does not require an updated gas to
              // exectute. No need to account for gas here.
              output << "\tStack::Swap(state.stack, "
                     << block.max_stack_height - op.first_stack_location - 1 << ", "
                     << block.max_stack_height - op.second_stack_location - 1 << ");" << std::endl;
            },
            [&](const AnalysedEVMOp& op) {
              running_static_gas += op.static_gas_to_consume_this_op;
              if (IsSwap(op.op_code)) {
                RELEASE_ASSERT(false);
              }

              if (IsDup(op.op_code)) {
                output << "\tStack::Dup(state.stack, "
                       << block.max_stack_height - op.inputs[0].stack_offset - 1 << ", "
                       << block.max_stack_height - op.output->stack_offset - 1 << ");" << std::endl;
                WriteOpDebugLog(output, op, block);
                return;
              }

              if (IsPush(op.op_code)) {
                RELEASE_ASSERT(op.output && op.output->constant);
                output << "\texecutor.ModifyEntryValue(";
                WriteVirtualStackValue(output, *op.output, block);
                output << ") = ";
                WriteConstantExpression(output, *op.output->constant);
                output << ";" << std::endl;
                WriteOpDebugLog(output, op, block);
                return;
              }

              if (!OpCodeInfo::Get(op.op_code).is_known_op) {
                WriteTryConsumeGas(output, running_static_gas);
                output << "\treturn executor.RunREVERT(0, 0);" << std::endl;
                return;
              }

              switch (op.op_code) {
              case EVMOpCode::RETURN: {
                // This is a terminating Op. Consume the running static gas.
                WriteTryConsumeGas(output, running_static_gas);
                output << "\treturn executor.RunRETURN(";
                WriteValueExpression(output, op.inputs[0], block, false) << ", ";
                WriteValueExpression(output, op.inputs[1], block, false) << ");" << std::endl;
                break;
              }
              case EVMOpCode::STOP: {
                // This is a terminating Op. Consume the running static gas.
                WriteTryConsumeGas(output, running_static_gas);
                output << "\treturn executor.RunRETURN(0, 0);" << std::endl;
                break;
              }
              case EVMOpCode::REVERT: {
                // This is a terminating Op. Consume the running static gas.
                WriteTryConsumeGas(output, running_static_gas);
                output << "\treturn executor.RunREVERT(";
                WriteValueExpression(output, op.inputs[0], block, false) << ", ";
                WriteValueExpression(output, op.inputs[1], block, false) << ");" << std::endl;
                break;
              }
              case EVMOpCode::INVALID: {
                // This is a terminating Op. Consume the running static gas.
                WriteTryConsumeGas(output, running_static_gas);
                output << "\treturn executor.RunREVERT(0, 0);" << std::endl;
                break;
              }
              case EVMOpCode::SELFDESTRUCT: {
                // This is a terminating Op. Consume the running static gas.
                WriteTryConsumeGas(output, running_static_gas);
                output << "\treturn executor.RunSELFDESTRUCT(";
                WriteValueExpression(output, op.inputs[0], block, false) << ");" << std::endl;
                break;
              }
              case EVMOpCode::KECCAK256: {
                // KECCAK256 is special cased as it creates a lazy hash stack value.
                output << "\texecutor.RunKECCAK256(";
                WriteValueExpression(output, op.inputs[0], block, false) << ", ";
                WriteValueExpression(output, op.inputs[1], block, false) << ", ";
                WriteVirtualStackValue(output, *op.output, block) << ");" << std::endl;
                break;
              }
              case EVMOpCode::SLOAD: {
                // SLOAD is special cased as it needs the stack value directly.
                auto& key_value = op.inputs[0];

                // Define a local key variable in a limited scope.
                output << "{" << std::endl;

                // SLOAD takes the key as a non-const reference, so we must store it in a variable.
                if (key_value.constant) {
                  // The key is a statically known constant, so we assign this constant to a
                  // temporary variable.
                  output << "auto key = EvmExecutionEnvironment::StackEntry::FromValue(";
                  WriteConstantExpression(output, *key_value.constant) << ");";
                } else {
                  // The key is an entry in the program stack, so we can take its reference instead.
                  output << "auto& key = ";
                  WriteVirtualStackValue(output, key_value, block) << ";";
                }

                // Pass the key to SLOAD.
                output << "RUN_SLOAD(key ,";
                WriteValueExpression(output, *op.output, block, true) << ");" << std::endl;

                // And close the scope.
                output << "}" << std::endl;

                break;
              }
              case EVMOpCode::SSTORE: {
                // SSTORE is special cased as it needs the stack value directly.
                auto& key_value = op.inputs[0];

                // Define a local key variable in a limited scope.
                output << "{" << std::endl;

                // SSTORE takes the key as a non-const reference, so we must store it in a variable.
                if (key_value.constant) {
                  // The key is a statically known constant, so we assign this constant to a
                  // temporary variable.
                  output << "auto key = EvmExecutionEnvironment::StackEntry::FromValue(";
                  WriteConstantExpression(output, *key_value.constant) << ");";
                } else {
                  // The key is an entry in the program stack, so we can take its reference instead.
                  output << "auto& key = ";
                  WriteVirtualStackValue(output, key_value, block) << ";";
                }

                // Pass the key to SSTORE.
                output << "RUN_SSTORE(key ,";
                WriteValueExpression(output, op.inputs[1], block, false) << ");" << std::endl;

                // And close the scope.
                output << "}" << std::endl;
                break;
              }
              case EVMOpCode::JUMP: {
                // Consume gas before jumping out of this block.
                WriteTryConsumeGas(output, running_static_gas);
                const auto& jump_target = op.inputs[0];
                WriteJumpExpression(output, analysed_program, block, jump_target,
                                    exit_stack_adjustment);
                has_made_exit_adjustment = true;
                break;
              }
              case EVMOpCode::JUMPI: {
                // Consume gas before jumping out of this block.
                WriteTryConsumeGas(output, running_static_gas);
                const auto& jump_target = op.inputs[0];
                const auto& condition = op.inputs[1];
                output << "\tif(IS_TRUTHY(";
                WriteValueExpression(output, condition, block, false);
                output << ")){" << std::endl;
                WriteJumpExpression(output, analysed_program, block, jump_target,
                                    exit_stack_adjustment);
                output << "\t}" << std::endl;
                WriteCursorAdjustment(output, exit_stack_adjustment);
                has_made_exit_adjustment = true;
                has_conditional_jump = true;
                break;
              }
              case EVMOpCode::JUMPDEST: {
                // JUMPDEST does nothing during execution.
                break;
              }
              case EVMOpCode::POP: {
                // POP has been accounted for on static analysis. Nothing to do during execution.
                break;
              }
              default: {
                // Check if all outputs are static constants.
                bool all_outputs_known = true;
                if (op.output && !op.output->constant) {
                  all_outputs_known = false;
                }

                if (op.output && all_outputs_known) {
                  // SSA should eliminate these.
                  // RELEASE_ASSERT(false);
                  // Outputs of this op are known. Just set the variables directly.
                  output << "\texecutor.ModifyEntryValue(";
                  WriteVirtualStackValue(output, *op.output, block) << ") = ";
                  WriteConstantExpression(output, *op.output->constant) << ";" << std::endl;
                } else {
                  // Some outputs are not statically known, we need to run the op.

                  // Consume gas before serving the GAS op, or Ops that create a new call frame.
                  if (op.op_code == EVMOpCode::GAS || IsCallOp(op.op_code) ||
                      IsCreateContractOp(op.op_code)) {
                    WriteTryConsumeGas(output, running_static_gas);
                  }

                  // Run the op.
                  output << "\tRUN_" << fmt::format("{}", op.op_code) << "(";

                  // Add the inputs.
                  for (std::size_t i = 0; i < op.inputs.size(); i++) {
                    WriteValueExpression(output, op.inputs[i], block, false);
                    if (i + 1 < op.inputs.size() + (op.output ? 1 : 0)) {
                      output << ", ";
                    }
                  }

                  // Add the outputs.
                  if (op.output) {
                    WriteValueExpression(output, *op.output, block, true);
                  }

                  output << ");" << std::endl;
                }
                WriteOpDebugLog(output, op, block);
              }
              }
            });
      }

      if (!has_made_exit_adjustment) {
        // This block does not jump. Adjust the stack cursor before going to the next block.
        running_static_gas += block.final_gas_consumption;
        WriteTryConsumeGas(output, running_static_gas);
        WriteCursorAdjustment(output, exit_stack_adjustment);
      }

      // Write the fallthrough.
      if (block.exit.type == BlockExit::Type::FALLTHROUGH || has_conditional_jump) {
        if (block.info.block_id != analysed_program.GetAnalysedBlocks().back().info.block_id) {
          // There is a block after this one. Add a follow through to the next block.
          output << "\tMUST_TAIL return BasicBlock" << block.info.block_id + 1
                 << "(executor, state);" << std::endl;
        } else {
          // This is the last block. Add a consume and revert if it reaches here.
          WriteTryConsumeGas(output, running_static_gas);
          output << "\treturn executor.RunREVERT(0, 0);" << std::endl;
        }
      }

      if (block.exit.type == BlockExit::Type::TERMINATES) {
        // A terminating block should never reach the end.
        output << "\tUNREACHABLE" << std::endl;
      }

      // Close the basic block function.
      output << "}" << std::endl;
    }

    return output.str();
  }

  static std::stringstream& WriteConstantExpression(std::stringstream& stream, uint256 value) {
    if (value.FitsIn64Bit()) {
      stream << "static_cast<uint256>(" << value.To64BitUnsafe() << "ull)";
    } else {
      stream << GetU256ConstantExpression(value);
    }
    return stream;
  }

  static std::stringstream& WriteOpDebugLog(std::stringstream& stream, const AnalysedOp& op,
                                            const AnalysedBlock& block) {
    // stream << "\tstd::cout << \"Op \" << \"" << fmt::format("{}", op.op_code) << "\" <<
    // std::endl;"
    //        << std::endl;
    //
    // for (const auto& input : op.inputs) {
    //   stream << "\tstd::cout << \"Input \" << ";
    //   WriteValueExpression(stream, input, block, false);
    //   stream << ".ToHexString() << std::endl;" << std::endl;
    // }
    //
    // if (op.output) {
    //   stream << "\tstd::cout << \"Output \" << ";
    //   WriteValueExpression(stream, *op.output, block, false);
    //   stream << ".ToHexString() << std::endl;" << std::endl;
    // }
    return stream;
  }

  static std::stringstream& WriteVirtualStackValue(std::stringstream& stream,
                                                   const AnalysedValue& value,
                                                   const AnalysedBlock& block) {
    stream << "Stack::Peek(state.stack, " << block.max_stack_height - value.stack_offset - 1 << ")";
    return stream;
  }

  static std::stringstream& WriteValueExpression(std::stringstream& stream,
                                                 const AnalysedValue& value,
                                                 const AnalysedBlock& block, bool is_output) {
    if (value.constant) {
      WriteConstantExpression(stream, *value.constant);
    } else if (is_output) {
      stream << "executor.ModifyEntryValue(";
      WriteVirtualStackValue(stream, value, block);
      stream << ")";
    } else {
      if (value.definitely_not_lazy_hash) {
        stream << "executor.GetStackEntryValueAssumingNotLazyHash(";
      } else {
        stream << "executor.GetStackEntryValue(";
      }
      WriteVirtualStackValue(stream, value, block);
      stream << ")";
    }
    return stream;
  }

  static std::stringstream& WriteTryConsumeGas(std::stringstream& stream,
                                               std::uint64_t& running_static_gas) {
    // Consume the total static gas accumulated for the block so far.
    // stream << "\tstd::cout << \"Consuming gas \" << " << running_static_gas << " << std::endl;"
    //        << std::endl;
    stream << "\tPRISM_TRY_CONSUME_GAS(" << running_static_gas << ");" << std::endl;
    // And reset the gas counter.
    running_static_gas = 0;
    return stream;
  }

  static std::stringstream& WriteCursorAdjustment(std::stringstream& stream,
                                                  std::int32_t adjustment) {
    stream << "\tstate.stack.AdjustStack(" << adjustment << ");" << std::endl;
    return stream;
  }

  static std::stringstream& WriteJumpExpression(std::stringstream& output,
                                                const StaticallyAnalysedProgram& analysed_program,
                                                const AnalysedBlock& block,
                                                const AnalysedValue& jump_target,
                                                std::int32_t exit_stack_adjustment) {
    if (jump_target.constant) {
      DEBUG_ASSERT(jump_target.constant->FitsIn64Bit());
      WriteCursorAdjustment(output, exit_stack_adjustment);
      if (analysed_program.GetBlockProgramCounterMapping().contains(
              jump_target.constant->To64BitUnsafe())) {
        // Call the statically known block.
        BlockId target_block = analysed_program.GetBlockProgramCounterMapping().at(
            jump_target.constant->To64BitUnsafe());
        output << "\tMUST_TAIL return BasicBlock" << target_block << "(executor, state);"
               << std::endl;
      } else {
        // This static program counter is jumping to an unknown block. This causes a revertion.
        output << "\treturn EvmExecutionStatus::INVALID_JUMP;" << std::endl;
      }
    } else {
      // This is a dynamic jump. Downcast the target program counter, and then call DynamicJump.
      output << "\tauto dynamic_target_result = ";
      WriteValueExpression(output, jump_target, block, false);
      output << ".To64Bit();" << std::endl;
      output << "\tif(UNLIKELY(!dynamic_target_result)) {" << std::endl;
      output << "\t\treturn EvmExecutionStatus::INVALID_JUMP;" << std::endl;
      output << "\t}" << std::endl;
      output << "\tstate.dynamic_target = *dynamic_target_result;" << std::endl;
      WriteCursorAdjustment(output, exit_stack_adjustment);
      output << "\tMUST_TAIL return DynamicJump(executor, state);" << std::endl;
    }
    return output;
  }
};

}  // namespace somnia::prism
