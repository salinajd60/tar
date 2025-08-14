#include "somnia/prism/prism_assembler_engine.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/function_view.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/ops.h"
#include "somnia/lib/traits.h"
#include "somnia/lib/variant_match.h"
#include "somnia/prism/prism_assembler_callable_functions.h"
#include "somnia/prism/prism_assembler_common.h"
#include "somnia/prism/prism_assembler_register_pool.h"
#include "somnia/prism/prism_static_analyzer_types.h"
#include <type_traits>

namespace somnia::prism::assembler {

// The Prism AssemblerEngine contains all logic that produces native assembly from a set of basic
// blocks produced by the Prism static analyzer.
//
// Prism maintains two different stacks during execution: a virtual stack and a runtime stack.
// - The virtual stack (implemented by `PrismVirtualStack`) is used in most cases as it (1) allows
//   consistency of stack locations for values passed across basic block and (2) allows for cheap
//   SWAP operations on block entry.
// - The runtime stack (the native $rsp/$rbp-based program stack) is used as an optimisation for
//   values which are created and consumed within a basic blocks, which saves one memory lookup
//   compared to the virtual stack.
AssemblerEngine::AssemblerEngine(const std::vector<AnalysedBlock>& blocks, CodeHolder& text_holder,
                                 CodeHolder& data_holder, const PrismParameters& prism_parameters)
: blocks{blocks}
, prism_parameters{prism_parameters}
, assembler{&text_holder}
, data_assembler{&data_holder} {
  // Assign a permanent register for the EVMExecutionEnvironment address.
  executor_address_register = *register_pool_64.TryPermanentlyReserveRegister();

  // Set register spilling handlers.
  register_pool_64.SetOnSpill([&](const Register64& reg) { AssembleRegisterSpill(reg); });
  register_pool_64.SetOnUnspill([&](const Register64& reg) { AssembleRegisterUnspill(reg); });

  // Set up labels for each basic block.
  for (const auto& block : blocks) {
    block_labels[block.info.start_pc] = {assembler.newLabel(), block.is_jump_dest};
  }

  // Set up label for the unexpected revert blocks.
  evm_status_success_label = assembler.newLabel();
  evm_status_out_of_gas_label = assembler.newLabel();
  evm_status_invalid_jump_label = assembler.newLabel();
  evm_status_invalid_opcode_label = assembler.newLabel();
  evm_status_stack_out_of_bounds_label = assembler.newLabel();
  evm_status_resolve_in_runtime = assembler.newLabel();
  unexpected_revert_block_label = assembler.newLabel();
}

PrismProgram::Dependencies AssemblerEngine::Run() {
  // This adds a small padding to make sure binary is parsed nicely by debuggers.
  AssembleNops();

  // Assemble the program entry.
  AssembleFunctionEntry();

  // Assemble each basic block
  for (const auto& block : blocks) {
    AssembleBlock(block);
  }

  // Assemble a final basic block that handles program termination.
  AssembleProgramTerminationBlock();

  return std::move(program_dependencies);
}

void AssemblerEngine::AssembleBlock(const AnalysedBlock& block) {
  current_block = block;

  // Update the dynamic jump target map.
  if (block.is_jump_dest) {
    program_dependencies.AddJumpMapEntry(block.info.start_pc,
                                         assembler.code()->textSection()->bufferSize());
  }

  // Bind a label at the start of the block for statically known jumps.
  assembler.bind(block_labels.at(block.info.start_pc).program_label);

  // Adjust virtual stack cursor.
  AssembleBlockEntryStackAdjustment();

  // Possibly assemble a debug log on block entry.
  AssembleBlockDebugLog(block);

  // And assemble the ops.
  for (const auto& op : block.ops) {
    Match(op, [&](const auto& op_match) { AssembleOp(op_match); });
  }

  if (block.exit.type == BlockExit::Type::FALLTHROUGH) {
    // This block does not jump. Consume any remaining static gas and adjust the stack before
    // executing the next block.
    if (block.final_gas_consumption != 0) {
      AssembleConsumeStaticGas(block.final_gas_consumption);
    }
    AssembleBlockExitStackAdjustment();
  }
}

void AssemblerEngine::AssembleProgramTerminationBlock() {
  // Reserve a register to write an exit status to.
  auto [reg_exit_status] = register_pool_64.BorrowTemporaryRegisters<1>();

  // Assemble a block that writes a statically known "SUCCESS" status.
  assembler.bind(evm_status_success_label);
  assembler.mov(reg_exit_status, static_cast<std::uint32_t>(EvmExecutionStatus::SUCCESS));
  assembler.jmp(unexpected_revert_block_label);

  // Assemble a block that writes a statically known "OUT_OF_GAS" status.
  assembler.bind(evm_status_out_of_gas_label);
  assembler.mov(reg_exit_status, static_cast<std::uint32_t>(EvmExecutionStatus::OUT_OF_GAS));
  assembler.jmp(unexpected_revert_block_label);

  // Assemble a block that writes a statically known "INVALID_JUMP" status.
  assembler.bind(evm_status_invalid_jump_label);
  assembler.mov(reg_exit_status, static_cast<std::uint32_t>(EvmExecutionStatus::INVALID_JUMP));
  assembler.jmp(unexpected_revert_block_label);

  // Assemble a block that writes a statically known "INVALID_OPCODE" status.
  assembler.bind(evm_status_invalid_opcode_label);
  assembler.mov(reg_exit_status, static_cast<std::uint32_t>(EvmExecutionStatus::INVALID_OPCODE));
  assembler.jmp(unexpected_revert_block_label);

  // Assemble a block that writes a statically known "STACK_OUT_OF_BOUNDS" status.
  assembler.bind(evm_status_stack_out_of_bounds_label);
  assembler.mov(reg_exit_status,
                static_cast<std::uint32_t>(EvmExecutionStatus::STACK_OUT_OF_BOUNDS));
  assembler.jmp(unexpected_revert_block_label);

  // Assemble a block that writes a statically unknown status stored in $rax.
  assembler.bind(evm_status_resolve_in_runtime);
  assembler.mov(reg_exit_status.GetRegister().r32(), rax.r32());
  assembler.jmp(unexpected_revert_block_label);

  // And assemble a block that writes the `EvmExecutionStatus` to a `EvmCallFrameResult`.
  assembler.bind(unexpected_revert_block_label);
  AssembleProgramTerminationBlockDebugLog(reg_exit_status);

  // This assembles afunction return, which returns an empty result with the appropriate status
  // code.
  AssembleFunctionReturn([&](MemoryAddress return_destination) {
    // This function writes an `EVMCallFrameResult` instance at the given memory address.
    // The implementation assumes the following struct, defined in `evm_execution_environment.h`:
    //
    //    struct EvmCallFrameResult {
    //      bool reverted;
    //      ByteSpanConst data;
    //      Optional<Address> created_contract_address;
    //    };
    //
    // This struct is 48 bytes, laid out in memory like so (numbers are in bytes):
    //  - EvmExecutionStatus status:                  [8] (enum + padding)
    //  - ByteSpanConst data:                         [8][8] (offset, size)
    //  - Optional<Address> created_contract_address: [20][1][3] (address, bitset, padding)

    static_assert(sizeof(EvmCallFrameResult) == 48);
    static_assert(offsetof(EvmCallFrameResult, status) == 0);
    static_assert(std::is_same_v<decltype(EvmCallFrameResult::status), EvmExecutionStatus>);
    static_assert(offsetof(EvmCallFrameResult, data) == 8);
    static_assert(std::is_same_v<decltype(EvmCallFrameResult::data), ByteSpanConst>);
    static_assert(offsetof(EvmCallFrameResult, created_contract_address) == 24);
    static_assert(
        std::is_same_v<decltype(EvmCallFrameResult::created_contract_address), Optional<Address>>);

    // Default construct an empty result as reference.
    EvmCallFrameResult empty_result = EvmCallFrameResult::SuccessWithData({});

    // Overwrite the status based on what's set above.
    static_assert(sizeof(EvmExecutionStatus) <= 8);
    assembler.mov(return_destination.cloneResized(sizeof(EvmExecutionStatus)), reg_exit_status);
    return_destination.addOffset(8);

    // Write the empty byte span
    auto [reg0, reg1] = register_pool_64.BorrowTemporaryRegisters<2>();
    assembler.mov(reg0, empty_result.data.data());
    assembler.mov(return_destination, reg0);
    return_destination.addOffset(sizeof(void*));
    assembler.mov(reg1, empty_result.data.size());
    assembler.mov(return_destination, reg1);
    return_destination.addOffset(sizeof(std::size_t));

    // No address will ever be set here.
    RELEASE_ASSERT(!empty_result.created_contract_address.has_value());
    return_destination.addOffset(sizeof(Address));

    // So we just write the optional bitset.
    assembler.mov(return_destination.cloneResized(1),
                  (std::uint8_t)empty_result.created_contract_address.has_value());
  });
}

// Assembles a call routine with minimal spilling and stack adjustment.
void AssemblerEngine::AssembleCallFast(Register64 function_address,
                                       Optional<PreCallFunction> pre_call,
                                       Optional<PostCallFunction> post_call) {
  std::size_t num_spilled = register_pool_64.SpillCallerSavedRegisters();

  bool need_alignment = num_spilled % 4 != 0;
  std::size_t adjustment = (4 - num_spilled % 4) * 8;
  if (need_alignment) {
    assembler.sub(rsp, adjustment);
  }

  if (pre_call) {
    (*pre_call)();
  }

  assembler.call(function_address);

  if (post_call) {
    (*post_call)();
  }

  if (need_alignment) {
    assembler.add(rsp, adjustment);
  }

  register_pool_64.UnspillCallerSavedRegisters();
}

// Assembles a call routine that pessimistically spills all caller saved registers.
// Used to easily inject debug function calls.
void AssemblerEngine::AssembleCallSlow(Register64 function_address,
                                       Optional<PreCallFunction> pre_call,
                                       Optional<PostCallFunction> post_call) {
  std::size_t stack_adjustment = (4 - (kCallerSavedRegisters.size() % 4)) * 8;

  for (auto it = kCallerSavedRegisters.begin(); it != kCallerSavedRegisters.end(); ++it) {
    AssembleRegisterSpill(*it);
  }
  assembler.sub(rsp, stack_adjustment);

  AssembleCallFast(function_address, pre_call, post_call);

  assembler.add(rsp, stack_adjustment);

  for (auto it = kCallerSavedRegisters.rbegin(); it != kCallerSavedRegisters.rend(); ++it) {
    AssembleRegisterUnspill(*it);
  }
}

void AssemblerEngine::AssembleOp(const AnalysedMoveOp& op) {
  // Move ops only operate on the virtual stack.
  auto [reg256] = register_pool_256.BorrowTemporaryRegisters<1>();
  auto [reg64, reg] = register_pool_64.BorrowTemporaryRegisters<2>();

  assembler.mov(reg64, ResolveVirtualStackLocation(op.from_stack_location));
  assembler.vmovups(reg256, FromRegister(reg64));
  assembler.mov(reg, FromRegister(reg64).cloneAdjusted(32));
  assembler.mov(reg64, ResolveVirtualStackLocation(op.to_stack_location));
  assembler.vmovups(FromRegister(reg64), reg256);
  assembler.mov(FromRegister(reg64).cloneAdjusted(32), reg);
}

void AssemblerEngine::AssembleOp(const AnalysedSwapOp& op) {
  // Swap ops only operate on the virtual stack.
  auto [reg1, reg2] = register_pool_64.BorrowTemporaryRegisters<2>();
  assembler.mov(reg1, ResolveVirtualStackLocation(op.first_stack_location));
  assembler.mov(reg2, ResolveVirtualStackLocation(op.second_stack_location));
  assembler.mov(ResolveVirtualStackLocation(op.second_stack_location), reg1);
  assembler.mov(ResolveVirtualStackLocation(op.first_stack_location), reg2);
}

void AssemblerEngine::AssembleNops(std::size_t n) {
  for (int i = 0; i < n; i++) {
    assembler.nop();
  }
}

void AssemblerEngine::AssembleFunctionEntry() {
  // Push the current stack base pointer.
  assembler.push(rbp);

  // Push all callee-saved registers.
  assembler.push(r9);
  assembler.push(r12);
  assembler.push(r13);
  assembler.push(r14);
  assembler.push(r15);
  assembler.push(rbx);

  // Save our stack pointer in $rax before making further stack adjustments.
  assembler.mov(rax, rsp);

  // Set up our stack such that we are 32-bit aligned, allocating at least 32 bytes of additional
  // space for some bookkeeping.
  assembler.sub(rsp, kMetadataStackSpaceSize);
  assembler.and_(rsp, -32);
  assembler.mov(rbp, rsp);

  // Since we are returning an object > 16 bytes, $rdi will contain the address that stores our
  // return value. Store this at [$rbp].
  assembler.mov(kReturnObjectMetadata, rdi);

  // We saved our stack pointer value pre-alignment at $rax. Store this at [$rbp + 16].
  assembler.mov(kPreAllignmentStackPointerMetadata, rax);

  assembler.mov(kVirtualStackHeightMetadata, 0);

  // Read the parameters of the program function.

  // Since the EVM program returns a `EVMCallFrameResult` struct, the $rdi register will contain
  // the address of the returned value. Therefore our function parameters will start on register
  // $rsi onwards.

  // The first input is always the EVMExecutionEnvironment address, which we store in a reserved
  // register.
  assembler.mov(executor_address_register, rsi);

  // The second input is always the virtual stack cursor, which we store in a dedicated register.
  assembler.mov(kCursorRegister, rdx);

  // Check if we enable tracing.
  if (prism_parameters.assemble_trace_capability) {
    // The third input would be the address of the execution tracer, which we store at [$rbp + 8].
    assembler.mov(kTracerPointerMetadata, rcx);
  }
}

void AssemblerEngine::AssembleFunctionReturn(ReturnValueAssembler&& func) {
  // Retrieve the return value address to $rdi. This essentially performs Return Value
  // Optimisation by having the return function write `EVMCallFrameResult` directly to the
  // caller-assigned destination.
  assembler.mov(rdi, kReturnObjectMetadata);

  // Write the return value.
  func(FromRegister(rdi));

  // Retrieve the pre-alignment stack pointer.
  assembler.mov(rsp, kPreAllignmentStackPointerMetadata);

  // Pop all callee-saved registers in reverse order.
  assembler.pop(rbx);
  assembler.pop(r15);
  assembler.pop(r14);
  assembler.pop(r13);
  assembler.pop(r12);
  assembler.pop(r9);

  // And recover the caller stack base pointer.
  assembler.pop(rbp);

  assembler.ret();
}

void AssemblerEngine::AssembleRegisterSpill(Register64 reg) {
  assembler.push(reg);
}

void AssemblerEngine::AssembleRegisterUnspill(Register64 reg) {
  assembler.pop(reg);
}

void AssemblerEngine::AssembleBlockEntryStackAdjustment() {
  // Allocate space on the stack.
  DEBUG_ASSERT(current_block);
  DEBUG_ASSERT(current_block->max_stack_height >= current_block->info.num_inputs);

  // Check for stack bound errors at the start of the block.
  AssembleStackBoundCheck(current_block->bound_check);

  std::int64_t stack_delta = static_cast<std::int64_t>(current_block->max_stack_height) -
      static_cast<std::int64_t>(current_block->info.num_inputs);
  AssembleAdjustRegisterAddress(kCursorRegister, stack_delta);
  AssembleAdjustRegisterAddress(
      rsp, stack_delta * static_cast<std::int64_t>(kEvmWordSize) * static_cast<std::int64_t>(-1));
}

void AssemblerEngine::AssembleStackBoundCheck(EvmStackBoundCheck bound_check) {
  // Check for stack underflow. We use jb as the operand is always positive.
  assembler.cmp(kVirtualStackHeightMetadata, bound_check.minimum_stack_required);
  assembler.jb(evm_status_stack_out_of_bounds_label);

  // Check for stack overflow. We use jg as the operand may be negative.
  assembler.cmp(kVirtualStackHeightMetadata, 1024 - bound_check.maximum_stack_addition);
  assembler.jg(evm_status_stack_out_of_bounds_label);
}

void AssemblerEngine::AssembleBlockExitStackAdjustment(bool revert) {
  // Deallocate space on the stack.
  DEBUG_ASSERT(current_block);
  DEBUG_ASSERT(current_block->max_stack_height >= current_block->info.num_outputs);

  std::int64_t direction = revert ? -1 : 1;
  std::int64_t stack_delta = current_block->max_stack_height - current_block->info.num_outputs;

  std::int64_t virtual_stack_height_delta =
      static_cast<std::int64_t>(current_block->info.num_outputs) -
      static_cast<std::int64_t>(current_block->info.num_inputs);
  assembler.add(kVirtualStackHeightMetadata, virtual_stack_height_delta * direction);

  AssembleAdjustRegisterAddress(kCursorRegister, stack_delta * -1 * direction);
  AssembleAdjustRegisterAddress(rsp, stack_delta * kEvmWordSize * direction);
}

void AssemblerEngine::AssembleConsumeStaticGas(std::uint64_t gas_to_consume) {
  auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
  // Call the function that consumes static gas on the EVMExecutionEnvironment.
  assembler.mov(reg, &evm::CallConsumeStaticGas);
  assembler.mov(rdi, executor_address_register);
  assembler.mov(rsi, gas_to_consume);
  AssembleCallFast(reg);

  // We expect this function to return a boolean indicating success.
  static_assert(std::is_same<traits::ReturnType<decltype(evm::CallConsumeStaticGas)>, bool>::value);

  // Failure here means we've run out of gas. Jump to the unexpected revert block to REVERT the
  // execution. We are comparing only the lower 8 bit since this returns a bool.
  assembler.or_(rax.r8(), 0);
  assembler.je(evm_status_out_of_gas_label);
}

void AssemblerEngine::AssembleEVMPush(const AnalysedValue& pushed_value) {
  // Push ops only operate on the virtual stack.
  auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
  assembler.mov(reg, ResolveVirtualStackLocation(pushed_value.stack_offset));

  // TODO: (Optimisation) It may be faster to load this from data instead
  Span<const uint64_t> value_data = {
      reinterpret_cast<const std::uint64_t*>(&(*pushed_value.constant)), 4};
  // x86-64 does not allow a direct mov of a 64-bit immediate to memory.
  auto [reg0, reg1, reg2, reg3] = register_pool_64.BorrowTemporaryRegisters<4>();
  assembler.mov(reg0, value_data[0]);
  assembler.mov(reg1, value_data[1]);
  assembler.mov(reg2, value_data[2]);
  assembler.mov(reg3, value_data[3]);

  assembler.mov(FromRegister(reg).cloneAdjusted(0), reg0);
  assembler.mov(FromRegister(reg).cloneAdjusted(8), reg1);
  assembler.mov(FromRegister(reg).cloneAdjusted(16), reg2);
  assembler.mov(FromRegister(reg).cloneAdjusted(24), reg3);

  // Zero-out the rest of the StackEntry.
  assembler.mov(FromRegister(reg).cloneAdjusted(32).cloneResized(8), 0);
}

void AssemblerEngine::AssembleEVMDup(const AnalysedValue& input, const AnalysedValue& output) {
  // Dup ops only operate on the virtual stack.
  DEBUG_ASSERT(input.is_output);
  auto [reg256] = register_pool_256.BorrowTemporaryRegisters<1>();
  auto [reg64, reg] = register_pool_64.BorrowTemporaryRegisters<2>();

  assembler.mov(reg64, ResolveVirtualStackLocation(input.stack_offset));
  assembler.vmovups(reg256, FromRegister(reg64));
  assembler.mov(reg, FromRegister(reg64).cloneAdjusted(32));

  assembler.mov(reg64, ResolveVirtualStackLocation(output.stack_offset));
  assembler.vmovups(FromRegister(reg64), reg256);
  assembler.mov(FromRegister(reg64).cloneAdjusted(32), reg);
}

void AssemblerEngine::AssembleEVMJump(const AnalysedValue& jump_target) {
  // There must be no static gas to consume on fallthrough for a block that ends in a jump.
  DEBUG_ASSERT(current_block->final_gas_consumption == 0);

  if (jump_target.constant) {
    // This is a statically known jump target, work out which block this PC corresponds to.

    // Adjust the stack cursor before jump.
    AssembleBlockExitStackAdjustment();

    // And check if this is a valid jump destination.
    if (jump_target.constant->FitsIn64Bit() &&
        block_labels.contains(jump_target.constant->To64BitUnsafe()) &&
        block_labels.at(jump_target.constant->To64BitUnsafe()).is_valid_jump_dest) {
      assembler.jmp(block_labels.at(jump_target.constant->To64BitUnsafe()).program_label);
    } else {
      // This PC is an invalid jump destination. Revert the execution.
      assembler.jmp(evm_status_invalid_jump_label);
    }
  } else {
    AssembleNonStaticJumpTarget(jump_target);
  }
}

void AssemblerEngine::AssembleEVMJumpI(const AnalysedValue& jump_target,
                                       const AnalysedValue& condition) {
  // There must be no static gas to consume on fallthrough for a block that ends in a jump.
  DEBUG_ASSERT(current_block->final_gas_consumption == 0);

  // Although rare, it is possible for the jump condition to be a statically computable constant.
  // Shortcut these to unconditional jumps.
  if (condition.constant) {
    if (*condition.constant == 0) {
      // This never jumps, assemble an exit stack adjustment and proceed.
      AssembleBlockExitStackAdjustment();
    } else {
      // This always jumps, assemble an unconditional jump.
      AssembleEVMJump(jump_target);
    }
    return;
  }

  if (jump_target.constant) {
    // This is a statically known jump target.

    // Resolve the jump condition.
    auto [reg_condition] = register_pool_64.BorrowTemporaryRegisters<1>();
    RELEASE_ASSERT(!condition.constant);
    AssembleValueAddress(condition, reg_condition);

    if (condition.max_size_bound <= 8) {
      // This is an 8-byte value, just run `or` to set the zero flag.
      assembler.mov(reg_condition, FromRegister(reg_condition));

      // Adjust the stack cursor before jump. This must be done before `or` to preserve the correct
      // status flag.
      AssembleBlockExitStackAdjustment();

      // This sets the zero flag if the value is 0.
      assembler.or_(reg_condition, 0);
    } else {
      // Test whether each 8-byte segment is a 0.
      auto [reg0, reg1] = register_pool_64.BorrowTemporaryRegisters<2>();

      assembler.mov(reg0, FromRegister(reg_condition));
      assembler.mov(reg1, FromRegister(reg_condition, 8));
      assembler.or_(reg0, FromRegister(reg_condition, 16));
      assembler.or_(reg1, FromRegister(reg_condition, 24));

      // Adjust the stack cursor before jump. This must be done before `or` to preserve the correct
      // status flag.
      AssembleBlockExitStackAdjustment();

      // This sets the zero flag if every 8-byte segment is 0.
      assembler.or_(reg0, reg1);
    }

    // And check if this is a valid jump destination.
    if (jump_target.constant->FitsIn64Bit() &&
        block_labels.contains(jump_target.constant->To64BitUnsafe()) &&
        block_labels.at(jump_target.constant->To64BitUnsafe()).is_valid_jump_dest) {
      assembler.jne(block_labels.at(jump_target.constant->To64BitUnsafe()).program_label);
    } else {
      // This PC is an invalid jump destination. Revert the execution.
      assembler.jne(evm_status_invalid_jump_label);
    }
  } else {
    AssembleNonStaticJumpTarget(jump_target, condition);
  }
}

void AssemblerEngine::AssembleNonStaticJumpTarget(const AnalysedValue& jump_target,
                                                  Optional<const AnalysedValue&> condition) {
  auto [reg, reg_condition] = register_pool_64.BorrowTemporaryRegisters<2>();

  // A non-static JUMPI is very rarely encountered in EVM, therefore this assembly is optimised
  // mainly for non-static JUMPs.

  // First, possibly resolve the jump condition for JUMPI.
  if (condition) {
    // At this point, we can conditionally jump to the next block when the JUMPI condition is false.
    // This is equivalent to not taking a jump in EVM.
    AssembleValueAddress(*condition, reg_condition);

    if (condition->max_size_bound <= 8) {
      // This is an 8-byte value, just run `or` to set the zero flag.
      assembler.mov(reg_condition, FromRegister(reg_condition));

      // Pre-emptively adjust the stack cursor before jump in case the jump is taken. This must be
      // done before `or` to preserve the correct status flag.
      AssembleBlockExitStackAdjustment();

      // This sets the zero flag if the value is 0.
      assembler.or_(reg_condition, 0);
    } else {
      // Test whether each 8-byte segment is a 0.
      auto [reg0, reg1] = register_pool_64.BorrowTemporaryRegisters<2>();

      assembler.mov(reg0, FromRegister(reg_condition));
      assembler.mov(reg1, FromRegister(reg_condition, 8));
      assembler.or_(reg0, FromRegister(reg_condition, 16));
      assembler.or_(reg1, FromRegister(reg_condition, 24));

      // Pre-emptively adjust the stack cursor before jump in case the jump is taken. This must be
      // done before `or` to preserve the correct status flag.
      AssembleBlockExitStackAdjustment();

      // This sets the zero flag if every 8-byte segment is 0.
      assembler.or_(reg0, reg1);
    }

    // Jump to the next block if the condition is false. Decide where to jump by checking the
    // next block id.
    if (BlockId next_block_id = current_block->info.block_id + 1;
        next_block_id + 1 < blocks.size()) {
      // The next block exists, just jump to it.
      DEBUG_ASSERT(blocks.size() > next_block_id);
      auto next_block_program_label =
          block_labels.at(blocks[next_block_id].info.start_pc).program_label;
      assembler.je(next_block_program_label);
    } else {
      // We have reached the end of the program, jump to the end-of-program block.
      assembler.je(evm_status_success_label);
    }

    // If the jump is not taken, we must undo the stack adjustment here.
    AssembleBlockExitStackAdjustment(true);

    // Then assemble a non-static JUMP.
  }

  // We have to resolve the jump target via `ResolveNonStaticJumpOffset`.
  assembler.mov(reg, &ResolveNonStaticJumpOffset);

  // First argument is the jump map
  assembler.mov(rdi, program_dependencies.GetJumpMapAddress());

  // Second argument is the EVM PC
  AssembleValueAddress(jump_target, rsi);

  AssembleCallFast(reg);

  // Math out the return value to work out the relative jump target.

  // ResolveNonStaticJumpOffset returns an `Optional<std::uint32_t>` containing the x86 program
  // offset to the start of the target block. The optional is unset if the jump target is invalid.
  static_assert(std::is_same_v<Optional<std::uint32_t>,
                               traits::ReturnType<decltype(ResolveNonStaticJumpOffset)>>);

  // This optional is an 8-byte value with byte layout: [4][1][3] (value, bitset, padding). As it is
  // 8 bytes, it will be stored in $rax.
  static_assert(sizeof(traits::ReturnType<decltype(ResolveNonStaticJumpOffset)>) == 8);

  // First, save the lower 4 byte (the optional value storage) to $reg.
  assembler.mov(reg.GetRegister().r32(), rax.r32());

  // Then check the optional bitset, by shifting the return value 4 bytes.
  assembler.shr(rax, 4 * 8);

  // If the optional is not set this is an invalid jump target. Revert the execution.
  assembler.test(rax, 1);
  assembler.jz(evm_status_invalid_jump_label);

  // Now, we need to work out the absolute address of the first instruction of the target block.
  // This needs to be calculated in runtime, as we don't statically know where this location is.
  //
  // We calculate this target in as follows, let:
  //  - the absolute address of the start of this x86 program be `k`,
  //  - the program offset of the target block be `x`.
  //  - the program offset at this point be `y`.
  // We must do an absolute jump to k+x.
  //
  // Note that:
  // SUB r64, imm32 is always 7-byte instruction when r64 is not $rax.
  // LEA r64, m64 is always a 7-byte instruction for any r64.

  std::uint32_t y = assembler.offset();

  // $reg currently stores x. This gets us $reg := x - y - 14;
  assembler.sub(reg, y + 14);

  // Then work out our current instruction pointer address and store it in $reg. Due to Intel's
  // ordering of op execution $rip update, $reg will actually contain the value of $rip *after* this
  // instruction is completed.
  // This gets us $rax := k + y + 7 (sizeof(SUB)) + 7 (sizeof(LEA));
  assembler.lea(rax, FromRegister(rip));

  // Finally this gets us $rax := $rax + $reg = (k + y + 14) + (x - y - 14) = k + x;
  assembler.add(rax, reg);

  // Adjust virtual stack cursor before jump.
  AssembleBlockExitStackAdjustment();

  // And call the absolute jump.
  assembler.jmp(rax);
}

void AssemblerEngine::AssembleEVMIsZero(const AnalysedValue& input, const AnalysedValue& output) {
  auto [reg64_input, reg64_output] = register_pool_64.BorrowTemporaryRegisters<2>();

  AssembleValueAddress(output, reg64_output);
  AssembleValueAddress(input, reg64_input);

  // Check if the input and output is in the same slot.
  if (!input.IsSameStackSlot(output)) {
    // Zero-out the output register.
    auto [reg256] = register_pool_256.BorrowTemporaryRegisters<1>();
    auto reg128 = reg256.GetRegister().v128();
    assembler.vxorps(reg128, reg128, reg128);
    assembler.vmovaps(FromRegister(reg64_output, 0), reg128);
    assembler.vmovaps(FromRegister(reg64_output, 16), reg128);
    assembler.mov(FromRegister(reg64_output, 32), 0);
  }
  // Otherwise, the slot will be zeroed out anyway.

  if (input.max_size_bound <= 8) {
    // This is an 8-byte value, just run `or` to set the zero flag.
    assembler.or_(FromRegister(reg64_input).cloneResized(8), 0);
  } else {
    // Test whether each 8-byte segment is a 0.
    auto [reg64_0, reg64_1] = register_pool_64.BorrowTemporaryRegisters<2>();
    assembler.mov(reg64_0, FromRegister(reg64_input));
    assembler.mov(reg64_1, FromRegister(reg64_input, 8));
    assembler.or_(reg64_0, FromRegister(reg64_input, 16));
    assembler.or_(reg64_1, FromRegister(reg64_input, 24));

    // Clear the input register for re-use before setting the zero flag.
    assembler.xor_(reg64_input.GetRegister().r32(), reg64_input.GetRegister().r32());

    // This sets the zero flag if every 8-byte segment is 0.
    assembler.or_(reg64_0, reg64_1);
  }

  // Set the lowest 8-byte of the output value based on the zero flag.
  assembler.sete(FromRegister(reg64_output));
  assembler.mov(FromRegister(reg64_output, 32).cloneResized(8), 0);
}

void AssemblerEngine::AssembleEVMPC(const AnalysedEVMOp& op) {
  auto [reg64_output] = register_pool_64.BorrowTemporaryRegisters<1>();
  AssembleValueAddress(*op.output, reg64_output);

  // Zero-out the output register.
  auto [reg256] = register_pool_256.BorrowTemporaryRegisters<1>();
  auto reg128 = reg256.GetRegister().v128();
  assembler.vxorps(reg128, reg128, reg128);
  assembler.vmovaps(FromRegister(reg64_output, 0), reg128);
  assembler.vmovaps(FromRegister(reg64_output, 16), reg128);
  assembler.mov(FromRegister(reg64_output, 32).cloneResized(4), 0);

  // And move the PC immediate.
  assembler.mov(FromRegister(reg64_output, 0).cloneResized(4), op.pc);
}

template <typename Func>
void AssemblerEngine::AssembleEnvironmentCallingOp(Func* op_function, const AnalysedEVMOp& op) {
  // This assembles a function call to the given static global function address in accordance to the
  // x86-64 ABI. See "3.2 Function Calling Sequence" in
  // https://refspecs.linuxbase.org/elf/x86_64-abi-0.99.pdf

  // Currently all function parameters are passed via reference.
  // TODO: (Optimisation) Allow small values to be passed directly by register. This requires a
  // refactor to public functions of the EVMExecutionEnvironment.

  // Get the category of the function return type.
  constexpr ABITypeCategory return_type_category = GetABITypeCategory<traits::ReturnType<Func>>();

  // Get the number of parameters of the function. If the function return type is kMemory, then the
  // address of the return value must be passed in a parameter register as well, adding 1 to the
  // total.
  constexpr std::size_t num_function_parameters = traits::NumArgs<Func>() +
      static_cast<std::size_t>(return_type_category == ABITypeCategory::kMemory);

  // Work out how many parameters need to be passed in the stack.
  // NOTE: this assumes that all function parameters are of type kInteger8 (i.e. they fit in a
  // single general purpose register) if not, counting this requires a bit more logic.
  constexpr std::size_t num_parameters_in_stack =
      num_function_parameters - kFunctionArgumentRegisters.size();

  // Then pad the stack adjustment to keep 4-byte alignment.
  constexpr std::size_t aligned_num_stack_adjustment =
      (num_parameters_in_stack + (4 - num_parameters_in_stack % 4)) * 8;

  auto get_operand_for_parameter = [&](std::size_t parameter_index) -> AsmOperand64 {
    DEBUG_ASSERT(parameter_index < num_function_parameters);

    if (parameter_index < kFunctionArgumentRegisters.size()) {
      return kFunctionArgumentRegisters[parameter_index];
    }

    std::size_t index_in_stack =
        num_parameters_in_stack - (num_function_parameters - parameter_index);

    return FromRegister(rsp, 8 * index_in_stack);
  };

  // Used to index into kFunctionArgumentRegisters
  std::size_t function_arg_register_index = 0;

  if (return_type_category == ABITypeCategory::kMemory) {
    // The return type is in the "Memory" category, therefore the first argument register (rdi) is
    // reserved to pass the return value address.
    AsmOperand64 return_value_operand = get_operand_for_parameter(function_arg_register_index++);

    // Note it is the responsibility of the caller of `AssembleEnvironmentCallingOp` to set the
    // correct address in `rdi` prior to calling this function. It is a guarantee that we will not
    // overwrite any value stored in `rdi` prior to the assembled function call.
    DEBUG_ASSERT(std::holds_alternative<Register64>(return_value_operand));
    DEBUG_ASSERT(std::get<Register64>(return_value_operand) == rdi);
  }

  // The first parameter is the EVMExecutionEnvironment instance
  AsmOperand64 execution_environment_operand =
      get_operand_for_parameter(function_arg_register_index++);
  DEBUG_ASSERT(std::holds_alternative<Register64>(execution_environment_operand));
  assembler.mov(std::get<Register64>(execution_environment_operand), executor_address_register);

  auto& inputs = op.inputs;
  auto& output = op.output;

  // Move the function address to a temporary register to call.
  auto [function_call_reg] = register_pool_64.BorrowTemporaryRegisters<1>();
  assembler.mov(function_call_reg, op_function);

  // And start assembling the call routine.
  AssembleCallFast(
      function_call_reg,
      [&]() {
        // Temporarily adjust the stack, to make room for parameter passing.
        AssembleTemporaryRuntimeStackAdjustment(aligned_num_stack_adjustment);

        // Assert that the passed functions has the correct number of arguments.
        // The number of function argument must be equal to the number of EVM op input, +1 if the op
        // outputs a value (as they are always passed as an out parameter).
        if (traits::NumArgs<Func>() != (inputs.size() + output.has_value() + 1)) {
          spdlog::critical(
              "Wrong number of parameters on the function signature {}. Got {} input and {} "
              "output. "
              "Expected {} total.",
              op.op_code, inputs.size(), (int)output.has_value(), traits::NumArgs<Func>() - 1);
          return;
        }

        // Then process the rest of the function parameters.
        for (const auto& input : inputs) {
          AsmOperand64 input_asm_operand = get_operand_for_parameter(function_arg_register_index++);

          Match(input_asm_operand, [&](auto&& input_operand) {
            if (input.constant) {
              AssembleLoadConstant(input, input_operand);
            } else {
              AssembleValueAddress(input, input_operand);
            }
          });
        }

        // And add the output argument
        if (output) {
          AsmOperand64 output_asm_operand =
              get_operand_for_parameter(function_arg_register_index++);
          Match(output_asm_operand,
                [&](auto& output_operand) { AssembleValueAddress(*output, output_operand); });
        }
      },
      [&]() {
        // And handle the return value
        switch (return_type_category) {
        case ABITypeCategory::kVoid: {
          // Void return type, nothing to handle.
          break;
        }
        case ABITypeCategory::kInteger8: {
          // The return type fits in a single register, this is returned in `rax`.
          if constexpr (std::is_same<traits::ReturnType<Func>, EvmResult<void>>::value) {
            static_assert(sizeof(EvmResult<void>) == 8);
            // EvmExecutionEnvironment ops may return a EvmResult<void> type if it can fail. If it
            // does, we need to revert the execution with the correct error status here.

            // EvmResult<void> is 8 bytes, laid out as follows:
            //  - 4 bytes containing the EvmExecutionStatus if the result contains an error.
            //  - 1 byte containing the bitset. 0 indicates an error while 1 indicates a success.
            //  - 3 bytes of padding.

            // First, we must check the bitset with a mask. The `test` op does not accept a 64-bit
            // immediate, so we must `mov` the mask to a free register. `rdi` is free here since
            // we've just come out of a function call, and the register is not yet unspilled.
            assembler.mov(rdi, 1ull << 32);
            assembler.test(rax, rdi);

            // This sets the zero flag if a bitwise `and` would have been zero between the two
            // operands above. If set, then this result contains an error, so we should jump to a
            // block that will resolve the status.

            // `evm_status_resolve_in_runtime` assumes that the status is stored in `rax`.
            assembler.jz(evm_status_resolve_in_runtime);
          } else {
            // These types are not yet used.
            UNREACHABLE;
          }
          break;
        }
        case ABITypeCategory::kInteger16: {
          // The return type fits in two registers, this is returned in `rax` and `rdx`.
          // These types are not yet used.
          UNREACHABLE;
          break;
        }
        case ABITypeCategory::kMemory: {
          // The value is written to some address directly, nothing to do.
          // This may be used to return `EVMCallFrameResult` instances directly.
          static_assert(GetABITypeCategory<EvmCallFrameResult>() == ABITypeCategory::kMemory);
          break;
        }
        default: {
          // These types are not yet used.
          UNREACHABLE;
        }
        }

        // And tidy up the temporary stack adjustment.
        AssembleRevertTemporaryRuntimeStackAdjustment();
      });
}

void AssemblerEngine::AssembleValueAddress(const AnalysedValue& value, Register64 reg) {
  if (!value.is_produced_and_consumed_within_block) {
    // Virtual Stack entries are themselves memory addresses to the raw data. Therefore we
    // should just `mov` the value in the stack location.
    MemoryAddress stack_location = ResolveVirtualStackLocation(value.stack_offset);
    assembler.mov(reg, stack_location);
  } else {
    // This is the stack location of the value data, therefore we need to load the address to
    // the register.
    MemoryAddress stack_location = ResolveRuntimeStackLocation(value.stack_offset);
    assembler.lea(reg, stack_location);
  }
}

Register64 AssemblerEngine::AssembleValueAddress(const AnalysedValue& value) {
  auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
  AssembleValueAddress(value, reg);
  return reg;
}

void AssemblerEngine::AssembleValueAddress(const AnalysedValue& value, MemoryAddress mem) {
  Register64 reg = AssembleValueAddress(value);
  assembler.mov(mem, reg);
}

MemoryAddress AssemblerEngine::AssembleLoadConstant(const AnalysedValue& value) {
  // TODO: (Optimisation) Small constants will need less movs to load.

  DEBUG_ASSERT(value.constant);

  MemoryAddress data_location;
  if (!value.is_produced_and_consumed_within_block) {
    auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
    MemoryAddress stack_location = ResolveVirtualStackLocation(value.stack_offset);
    assembler.mov(reg, stack_location);
    data_location = FromRegister(reg);
  } else {
    data_location = ResolveRuntimeStackLocation(value.stack_offset);
  }
  // TODO: (Optimisation) It may be faster to load this from data instead
  Span<const uint64_t> value_data = {reinterpret_cast<const std::uint64_t*>(&(*value.constant)), 4};

  // x86-64 does not allow a direct mov of a 64-bit immediate to memory.
  auto [reg0, reg1, reg2, reg3] = register_pool_64.BorrowTemporaryRegisters<4>();
  assembler.mov(reg0, value_data[0]);
  assembler.mov(reg1, value_data[1]);
  assembler.mov(reg2, value_data[2]);
  assembler.mov(reg3, value_data[3]);

  assembler.mov(data_location.cloneAdjusted(0), reg0);
  assembler.mov(data_location.cloneAdjusted(8), reg1);
  assembler.mov(data_location.cloneAdjusted(16), reg2);
  assembler.mov(data_location.cloneAdjusted(24), reg3);

  // Zero-out the rest of the StackEntry.
  assembler.mov(data_location.cloneAdjusted(32).cloneResized(8), 0);

  return data_location;
}

void AssemblerEngine::AssembleLoadConstant(const AnalysedValue& value, Register64 reg) {
  MemoryAddress constant_mem = AssembleLoadConstant(value);
  assembler.lea(reg, constant_mem);
}

void AssemblerEngine::AssembleLoadConstant(const AnalysedValue& value, MemoryAddress mem) {
  MemoryAddress constant_mem = AssembleLoadConstant(value);
  auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
  assembler.lea(reg, constant_mem);
  assembler.mov(mem, reg);
}

void AssemblerEngine::AssembleAdjustRegisterAddress(Register64 reg, std::int64_t delta) {
  if (delta > 0) {
    assembler.add(reg, delta * kMaxRegisterSize);
  } else if (delta < 0) {
    assembler.sub(reg, delta * -static_cast<std::int64_t>(kMaxRegisterSize));
  }
}

void AssemblerEngine::AssembleOp(const AnalysedEVMOp& op) {
  EVMOpCode op_code = op.op_code;
  OpCodeInfo op_info = OpCodeInfo::Get(op_code);
  ALLOW_UNUSED(op_info);

  if (op_code == EVMOpCode::JUMPDEST || op_code == EVMOpCode::POP) {
    // These ops are not executed
    return;
  }

  if (IsPush(op_code)) {
    DEBUG_ASSERT(op.inputs.size() == 0);
    DEBUG_ASSERT(op.output);
    AssembleEVMPush(*op.output);
    return;
  }

  if (IsDup(op_code)) {
    DEBUG_ASSERT(op.inputs.size() == 1);
    DEBUG_ASSERT(op.output);
    AssembleEVMDup(op.inputs[0], *op.output);
    return;
  }

  // The number of inputs to the assembler op must match the number of elements popped by the
  // EVM op.
  DEBUG_ASSERT(op.inputs.size() == op_info.num_elements_popped);

  // The output of the assembler op must be defined iff the EVM op outputs and element.
  // EVM ops output either 0 and 1 element.
  DEBUG_ASSERT(op_info.num_elements_added <= 1);
  DEBUG_ASSERT(op.output.has_value() == op_info.num_elements_added);

  // Assemble a call to the pre-op trace function, if enabled.
  AssemblePreOpTraceFunctionCall(op);

  // Consume any static gas before executing the op.
  if (op.static_gas_to_consume_this_op != 0) {
    AssembleConsumeStaticGas(op.static_gas_to_consume_this_op);
  }

  // Assemble the op.
  switch (op_code) {
  case EVMOpCode::ADD: {
    AssembleEnvironmentCallingOp(&evm::CallADD, op);
    break;
  }
  case EVMOpCode::SUB: {
    AssembleEnvironmentCallingOp(&evm::CallSUB, op);
    break;
  }
  case EVMOpCode::MUL: {
    AssembleEnvironmentCallingOp(&evm::CallMUL, op);
    break;
  }
  case EVMOpCode::DIV: {
    AssembleEnvironmentCallingOp(&evm::CallDIV, op);
    break;
  }
  case EVMOpCode::SDIV: {
    AssembleEnvironmentCallingOp(&evm::CallSDIV, op);
    break;
  }
  case EVMOpCode::MOD: {
    AssembleEnvironmentCallingOp(&evm::CallMOD, op);
    break;
  }
  case EVMOpCode::SMOD: {
    AssembleEnvironmentCallingOp(&evm::CallSMOD, op);
    break;
  }
  case EVMOpCode::ADDMOD: {
    AssembleEnvironmentCallingOp(&evm::CallADDMOD, op);
    break;
  }
  case EVMOpCode::MULMOD: {
    AssembleEnvironmentCallingOp(&evm::CallMULMOD, op);
    break;
  }
  case EVMOpCode::EXP: {
    AssembleEnvironmentCallingOp(&evm::CallEXP, op);
    break;
  }
  case EVMOpCode::SIGNEXTEND: {
    AssembleEnvironmentCallingOp(&evm::CallSIGNEXTEND, op);
    break;
  }
  case EVMOpCode::LT: {
    AssembleEnvironmentCallingOp(&evm::CallLT, op);
    break;
  }
  case EVMOpCode::GT: {
    AssembleEnvironmentCallingOp(&evm::CallGT, op);
    break;
  }
  case EVMOpCode::SLT: {
    AssembleEnvironmentCallingOp(&evm::CallSLT, op);
    break;
  }
  case EVMOpCode::SGT: {
    AssembleEnvironmentCallingOp(&evm::CallSGT, op);
    break;
  }
  case EVMOpCode::EQ: {
    AssembleEnvironmentCallingOp(&evm::CallEQ, op);
    break;
  }
  case EVMOpCode::ISZERO: {
    AssembleEVMIsZero(op.inputs[0], *op.output);
    break;
  }
  case EVMOpCode::AND: {
    AssembleEnvironmentCallingOp(&evm::CallAND, op);
    break;
  }
  case EVMOpCode::OR: {
    AssembleEnvironmentCallingOp(&evm::CallOR, op);
    break;
  }
  case EVMOpCode::XOR: {
    AssembleEnvironmentCallingOp(&evm::CallXOR, op);
    break;
  }
  case EVMOpCode::NOT: {
    AssembleEnvironmentCallingOp(&evm::CallNOT, op);
    break;
  }
  case EVMOpCode::BYTE: {
    AssembleEnvironmentCallingOp(&evm::CallBYTE, op);
    break;
  }
  case EVMOpCode::SHL: {
    AssembleEnvironmentCallingOp(&evm::CallSHL, op);
    break;
  }
  case EVMOpCode::SHR: {
    AssembleEnvironmentCallingOp(&evm::CallSHR, op);
    break;
  }
  case EVMOpCode::SAR: {
    AssembleEnvironmentCallingOp(&evm::CallSAR, op);
    break;
  }
  case EVMOpCode::KECCAK256: {
    AssembleEnvironmentCallingOp(&evm::CallKECCAK256, op);
    break;
  }
  case EVMOpCode::ADDRESS: {
    AssembleEnvironmentCallingOp(&evm::CallADDRESS, op);
    break;
  }
  case EVMOpCode::BALANCE: {
    AssembleEnvironmentCallingOp(&evm::CallBALANCE, op);
    break;
  }
  case EVMOpCode::ORIGIN: {
    AssembleEnvironmentCallingOp(&evm::CallORIGIN, op);
    break;
  }
  case EVMOpCode::CALLER: {
    AssembleEnvironmentCallingOp(&evm::CallCALLER, op);
    break;
  }
  case EVMOpCode::CALLVALUE: {
    AssembleEnvironmentCallingOp(&evm::CallCALLVALUE, op);
    break;
  }
  case EVMOpCode::CALLDATALOAD: {
    AssembleEnvironmentCallingOp(&evm::CallCALLDATALOAD, op);
    break;
  }
  case EVMOpCode::CALLDATASIZE: {
    AssembleEnvironmentCallingOp(&evm::CallCALLDATASIZE, op);
    break;
  }
  case EVMOpCode::CALLDATACOPY: {
    AssembleEnvironmentCallingOp(&evm::CallCALLDATACOPY, op);
    break;
  }
  case EVMOpCode::CODESIZE: {
    AssembleEnvironmentCallingOp(&evm::CallCODESIZE, op);
    break;
  }
  case EVMOpCode::CODECOPY: {
    AssembleEnvironmentCallingOp(&evm::CallCODECOPY, op);
    break;
  }
  case EVMOpCode::GASPRICE: {
    AssembleEnvironmentCallingOp(&evm::CallGASPRICE, op);
    break;
  }
  case EVMOpCode::EXTCODESIZE: {
    AssembleEnvironmentCallingOp(&evm::CallEXTCODESIZE, op);
    break;
  }
  case EVMOpCode::EXTCODECOPY: {
    AssembleEnvironmentCallingOp(&evm::CallEXTCODECOPY, op);
    break;
  }
  case EVMOpCode::RETURNDATASIZE: {
    AssembleEnvironmentCallingOp(&evm::CallRETURNDATASIZE, op);
    break;
  }
  case EVMOpCode::RETURNDATACOPY: {
    AssembleEnvironmentCallingOp(&evm::CallRETURNDATACOPY, op);
    break;
  }
  case EVMOpCode::EXTCODEHASH: {
    AssembleEnvironmentCallingOp(&evm::CallEXTCODEHASH, op);
    break;
  }
  case EVMOpCode::BLOCKHASH: {
    AssembleEnvironmentCallingOp(&evm::CallBLOCKHASH, op);
    break;
  }
  case EVMOpCode::COINBASE: {
    AssembleEnvironmentCallingOp(&evm::CallCOINBASE, op);
    break;
  }
  case EVMOpCode::TIMESTAMP: {
    AssembleEnvironmentCallingOp(&evm::CallTIMESTAMP, op);
    break;
  }
  case EVMOpCode::NUMBER: {
    AssembleEnvironmentCallingOp(&evm::CallNUMBER, op);
    break;
  }
  case EVMOpCode::PREVRANDAO: {
    AssembleEnvironmentCallingOp(&evm::CallPREVRANDAO, op);
    break;
  }
  case EVMOpCode::GASLIMIT: {
    AssembleEnvironmentCallingOp(&evm::CallGASLIMIT, op);
    break;
  }
  case EVMOpCode::CHAINID: {
    AssembleEnvironmentCallingOp(&evm::CallCHAINID, op);
    break;
  }
  case EVMOpCode::SELFBALANCE: {
    AssembleEnvironmentCallingOp(&evm::CallSELFBALANCE, op);
    break;
  }
  case EVMOpCode::BASEFEE: {
    AssembleEnvironmentCallingOp(&evm::CallBASEFEE, op);
    break;
  }
  case EVMOpCode::BLOBHASH: {
    AssembleEnvironmentCallingOp(&evm::CallBLOBHASH, op);
    break;
  }
  case EVMOpCode::BLOBBASEFEE: {
    AssembleEnvironmentCallingOp(&evm::CallBLOBBASEFEE, op);
    break;
  }
  case EVMOpCode::MLOAD: {
    AssembleEnvironmentCallingOp(&evm::CallMLOAD, op);
    break;
  }
  case EVMOpCode::MSTORE: {
    AssembleEnvironmentCallingOp(&evm::CallMSTORE, op);
    break;
  }
  case EVMOpCode::MSTORE8: {
    AssembleEnvironmentCallingOp(&evm::CallMSTORE8, op);
    break;
  }
  case EVMOpCode::SLOAD: {
    AssembleEnvironmentCallingOp(&evm::CallSLOAD, op);
    break;
  }
  case EVMOpCode::SSTORE: {
    AssembleEnvironmentCallingOp(&evm::CallSSTORE, op);
    break;
  }
  case EVMOpCode::JUMP: {
    AssembleEVMJump(op.inputs[0]);
    break;
  }
  case EVMOpCode::JUMPI: {
    AssembleEVMJumpI(op.inputs[0], op.inputs[1]);
    return;
  }
  case EVMOpCode::PC: {
    AssembleEVMPC(op);
    break;
  }
  case EVMOpCode::MSIZE: {
    AssembleEnvironmentCallingOp(&evm::CallMSIZE, op);
    break;
  }
  case EVMOpCode::GAS: {
    AssembleEnvironmentCallingOp(&evm::CallGAS, op);
    break;
  }
  case EVMOpCode::TLOAD: {
    AssembleEnvironmentCallingOp(&evm::CallTLOAD, op);
    break;
  }
  case EVMOpCode::TSTORE: {
    AssembleEnvironmentCallingOp(&evm::CallTSTORE, op);
    break;
  }
  case EVMOpCode::MCOPY: {
    AssembleEnvironmentCallingOp(&evm::CallMCOPY, op);
    break;
  }
  case EVMOpCode::LOG0: {
    AssembleEnvironmentCallingOp(&evm::CallLOG0, op);
    break;
  }
  case EVMOpCode::LOG1: {
    AssembleEnvironmentCallingOp(&evm::CallLOG1, op);
    break;
  }
  case EVMOpCode::LOG2: {
    AssembleEnvironmentCallingOp(&evm::CallLOG2, op);
    break;
  }
  case EVMOpCode::LOG3: {
    AssembleEnvironmentCallingOp(&evm::CallLOG3, op);
    break;
  }
  case EVMOpCode::LOG4: {
    AssembleEnvironmentCallingOp(&evm::CallLOG4, op);
    break;
  }
  case EVMOpCode::CREATE: {
    AssembleEnvironmentCallingOp(&evm::CallCREATE, op);
    break;
  }
  case EVMOpCode::CALL: {
    AssembleEnvironmentCallingOp(&evm::CallCALL, op);
    break;
  }
  case EVMOpCode::CALLCODE: {
    AssembleEnvironmentCallingOp(&evm::CallCALLCODE, op);
    break;
  }
  case EVMOpCode::DELEGATECALL: {
    AssembleEnvironmentCallingOp(&evm::CallDELEGATECALL, op);
    break;
  }
  case EVMOpCode::CREATE2: {
    AssembleEnvironmentCallingOp(&evm::CallCREATE2, op);
    break;
  }
  case EVMOpCode::STATICCALL: {
    AssembleEnvironmentCallingOp(&evm::CallSTATICCALL, op);
    break;
  }
  case EVMOpCode::RETURN: {
    AssembleFunctionReturn(
        [&](MemoryAddress) { AssembleEnvironmentCallingOp(&evm::CallRETURN, op); });
    break;
  }
  case EVMOpCode::STOP: {
    // This ends the contract on an empty success. Just jump to the end of the program.
    assembler.jmp(evm_status_success_label);
    break;
  }
  case EVMOpCode::REVERT: {
    AssembleFunctionReturn(
        [&](MemoryAddress) { AssembleEnvironmentCallingOp(&evm::CallREVERT, op); });
    break;
  }
  case EVMOpCode::INVALID: {
    assembler.jmp(evm_status_invalid_opcode_label);
    break;
  }
  case EVMOpCode::SELFDESTRUCT: {
    AssembleFunctionReturn(
        [&](MemoryAddress) { AssembleEnvironmentCallingOp(&evm::CallSELFDESTRUCT, op); });
    break;
  }
  default: {
    // Unrecognized op, this is equivalent to an INVALID.
    assembler.jmp(evm_status_invalid_opcode_label);
  }
  }

  // Assemble a call to the post-op trace function, if enabled.
  AssemblePostOpTraceFunctionCall(op);

  // And check for stack bound errors, if we need to do any this op.
  if (op.stack_bound_check) {
    AssembleStackBoundCheck(*op.stack_bound_check);
  }
}

void AssemblerEngine::AssembleTemporaryRuntimeStackAdjustment(std::size_t adjustment) {
  if (adjustment > 0) {
    assembler.sub(rsp, adjustment);
    temporary_runtime_stack_adjustment += adjustment;
  }
}

void AssemblerEngine::AssembleRevertTemporaryRuntimeStackAdjustment() {
  if (temporary_runtime_stack_adjustment > 0) {
    assembler.add(rsp, temporary_runtime_stack_adjustment);
  }
  temporary_runtime_stack_adjustment = 0;
}

void AssemblerEngine::AssembleBlockDebugLog(const AnalysedBlock& block) {
  if (prism_parameters.assemble_trace_capability) {
    spdlog::debug("Assembling block {}", block.info.block_id);
    auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
    assembler.mov(reg, &debug::LogBlockEntry);
    assembler.mov(rdi, block.info.block_id);
    AssembleCallFast(reg);
  }
}

void AssemblerEngine::AssembleProgramTerminationBlockDebugLog(Register64 reg_exit_status) {
  if (prism_parameters.assemble_trace_capability) {
    spdlog::debug("Assembling program termination block");

    auto [reg] = register_pool_64.BorrowTemporaryRegisters<1>();
    // Load the program termination log function address.
    assembler.mov(reg, &debug::LogProgramTerminationBlockEntry);

    // Call the function, passing the exit status as the first argument before the call.
    AssembleCallFast(reg, [&]() { assembler.mov(rdi, reg_exit_status); });
  }
}

void AssemblerEngine::AssemblePreOpTraceFunctionCall(const AnalysedEVMOp& op) {
  if (prism_parameters.assemble_trace_capability) {
    auto [reg0, reg1] = register_pool_64.BorrowTemporaryRegisters<2>();
    // Then, prepare each input value for the tracer.
    for (int i = 0; i < op.inputs.size(); i++) {
      // We lookup an approptiate the appropriate pointer index in `op_inputs_pointer_storage`, and
      // modify that pointer to the memory address of the input StackEntry.
      void* stack_location_pointer = tracer::op_inputs_pointer_storage.data() + i;

      // Load the input value to memory.
      const auto& input = op.inputs[i];
      MemoryAddress address;
      if (input.constant) {
        address = AssembleLoadConstant(input);
      } else {
        AssembleValueAddress(input, reg1);
        address = FromRegister(reg1);
      }

      // Load the memory address to the register.
      assembler.lea(reg0, address);

      // And assign this address to the pointer in the storage.
      assembler.mov(reg1, reinterpret_cast<std::uint64_t>(stack_location_pointer));
      assembler.mov(FromRegister(reg1), reg0);
    }

    // And call the PreOpTrace function.
    assembler.mov(reg0, &tracer::PreOpTrace);
    AssembleCallSlow(reg0, [&]() {
      assembler.mov(rdi, kTracerPointerMetadata);
      assembler.mov(rsi, executor_address_register);
      assembler.mov(rdx, static_cast<std::uint64_t>(op.op_code));
      assembler.mov(rcx, static_cast<std::uint64_t>(op.pc));
    });
  }
}

void AssemblerEngine::AssemblePostOpTraceFunctionCall(const AnalysedEVMOp& op) {
  if (prism_parameters.assemble_trace_capability) {
    auto [reg0, reg1] = register_pool_64.BorrowTemporaryRegisters<2>();

    // We lookup the pointer storage for the op output value in `op_output_pointer_storage`, and
    // modify that pointer to the memory address of the output StackEntry.
    assembler.mov(reg1, reinterpret_cast<std::uint64_t>(tracer::op_output_pointer_storage.get()));

    if (op.output) {
      // Load the output value memory to a register.
      AssembleValueAddress(*op.output, reg0);

      // And assign this address to the pointer in the storage.
      assembler.mov(FromRegister(reg1), reg0);
    } else {
      // Assign a nullptr to the pointer in the storage instead.
      assembler.mov(FromRegister(reg1), 0);
    }

    // And call the PostOpTrace function.
    assembler.mov(reg0, &tracer::PostOpTrace);
    AssembleCallSlow(reg0, [&]() {
      assembler.mov(rdi, kTracerPointerMetadata);
      assembler.mov(rsi, executor_address_register);
    });
  }
}

}  // namespace somnia::prism::assembler
