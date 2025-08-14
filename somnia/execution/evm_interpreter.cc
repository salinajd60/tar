#include "somnia/execution/evm_interpreter.h"
#include "somnia/execution/ethereum_storage_gas_manager.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/parameters/parameters.h"

namespace somnia {

#define REQUIRE_STACK_HEIGHTS(popped, pushed)                  \
  {                                                            \
    if (UNLIKELY(stack.size() < (popped))) {                   \
      return EvmExecutionStatus::STACK_OUT_OF_BOUNDS;          \
    }                                                          \
    if (UNLIKELY(stack.size() > 1024 + (popped) - (pushed))) { \
      return EvmExecutionStatus::STACK_OUT_OF_BOUNDS;          \
    }                                                          \
  }

// A try macro that converts EvmResult's to EvmCallFrameResults.
#define STEP_TRY(expr)            \
  (({                             \
    auto expr_result = (expr);    \
    if (UNLIKELY(!expr_result))   \
      return expr_result.error(); \
    std::move(expr_result);       \
  })).InternalGetTryRef()

// For use within EvmInterpreter::Step()
#define CONSUME_STATIC_GAS(gas) AddRunningStaticGas(gas);

#define CONSUME_STATIC_GAS_FOR_OP(op)                                          \
  {                                                                            \
    constexpr std::size_t static_op_gas_cost = OpCodeInfo::Get(op).static_gas; \
    CONSUME_STATIC_GAS(static_op_gas_cost)                                     \
  }

void EvmInterpreter::Initialise(EvmExecutionEnvironment& in_execution_environment,
                                ExecutionStagedContractHandle& in_code) {
  execution_environment = &in_execution_environment;
  // Store the code as a byte span. This is guaranteed to outlive execution in the interpreter as
  // the Cabinet cache is only flushed between transactions.
  code = *in_code;
  // And store the valid jump destinations of this code.
  valid_jump_destinations = &in_code.GetValidJumpDestinations();
  program_counter = 0;
  stack.clear();
  running_static_gas = 0;
}

EvmCallFrameResult EvmInterpreter::Execute(EvmExecutionEnvironment& in_execution_environment,
                                           ExecutionStagedContractHandle& in_code) {
  return ExecuteInternal<false>(in_execution_environment, in_code, std::nullopt);
}

EvmCallFrameResult
EvmInterpreter::ExecuteWithTracer(EvmExecutionEnvironment& in_execution_environment,
                                  ExecutionStagedContractHandle& in_code, ExecutionTracer& tracer) {
  return ExecuteInternal<true>(in_execution_environment, in_code, tracer);
}

void EvmInterpreter::TestInitialise(EvmExecutionEnvironment& execution_environment,
                                    ExecutionStagedContractHandle& code) {
  Initialise(execution_environment, code);
}

Optional<EvmCallFrameResult> EvmInterpreter::TestStep() {
  // Run the step function.
  auto result = Step();

  // Consume any running gas.
  if (!TryConsumeRunningStaticGas() && !result) {
    result = EvmExecutionStatus::OUT_OF_GAS;
  }

  return result;
}

void EvmInterpreter::TestPushToStack(uint256 value) {
  PushToStack(value);
}

Span<EvmExecutionEnvironment::StackEntry> EvmInterpreter::TestPeekStack() {
  return stack;
}

template <bool TracingEnabled>
FLATTEN EvmCallFrameResult EvmInterpreter::ExecuteInternal(
    EvmExecutionEnvironment& in_execution_environment, ExecutionStagedContractHandle& in_code,
    Optional<ExecutionTracer&> tracer) {
  Initialise(in_execution_environment, in_code);

  if (UNLIKELY(code.size() == 0)) {
    // The EMV returns with a success and no data if there is no code to execute.
    return EvmCallFrameResult::SuccessWithData({});
  }

  while (true) {
    if constexpr (TracingEnabled) {
      // Record a pre-op trace.
      PreOpTrace pre_op_trace;
      pre_op_trace.program_counter = program_counter;
      if (program_counter < code.size()) {
        pre_op_trace.next_opcode = static_cast<EVMOpCode>(code[program_counter]);
      } else {
        pre_op_trace.next_opcode = EVMOpCode::STOP;
      }
      pre_op_trace.gas_remaining =
          in_execution_environment.GetExecutionResourceManager().GetGasRemaining();
      pre_op_trace.current_static_gas = running_static_gas;
      if (!stack.empty()) {
        pre_op_trace.stack = stack;
      }
      tracer->IntepreterPreOp(*execution_environment, pre_op_trace);
    }

    // We step through the program.
    Optional<EvmCallFrameResult> result = Step();

    if constexpr (kTestingWithEthereumGasModel) {
      // If we are running wtih Ethereum gas compatibility, we must run gas after every op. This
      // could fail if we have consumed too much running static gas, in which case we convert the
      // result to a failure.
      if (!TryConsumeRunningStaticGas()) {
        result = EvmExecutionStatus::OUT_OF_GAS;
      }
    }

    if constexpr (TracingEnabled) {
      // Record a post-op trace.
      PostOpTrace post_op_trace;
      post_op_trace.gas_remaining =
          execution_environment->GetExecutionResourceManager().GetGasRemaining();
      post_op_trace.current_static_gas = running_static_gas;
      post_op_trace.result = result;
      post_op_trace.stack = stack;
      tracer->IntepreterPostOp(*execution_environment, post_op_trace);
    }

    if (UNLIKELY(result)) {
      // We are finishing execution. Consume the remaining static running gas, or all gas remaining
      // if this exceeds the gas remaining. We can go over the gas limit by a bounded amount due to
      // the way we process static gas (but this is part of our execution semantics and Prism has
      // matching semantics).
      auto& resource_manager = execution_environment->GetExecutionResourceManager();
      if (UNLIKELY(resource_manager.GetGasRemaining() < running_static_gas)) {
        resource_manager.ConsumeAllRemainingGas();
      } else {
        resource_manager.ConsumeGasUnchecked(running_static_gas);
      }
      running_static_gas = 0;

      // Execution finished.
      return *result;
    }
  }
}

template <std::size_t kNumPushedBytes>
FORCE_INLINE Optional<EvmCallFrameResult> EvmInterpreter::RunPushOp() {
  REQUIRE_STACK_HEIGHTS(0, 1);

  // Pull out the value. The value is little-endian in the contract code. Convert it to big-endian
  // then set it to the lower bytes of the pushed value.
  uint256 pushed_value = 0;

  if (UNLIKELY(program_counter + kNumPushedBytes > code.size())) {
    // This PUSH operation is out of bounds, and so we need to pad the bytes with zeros. We treat
    // this as a separate control flow as the compiler optimises the other case (as kNumPushedBytes
    // is known at compile time).
    for (std::size_t byte_index = 0; byte_index < kNumPushedBytes; byte_index++) {
      std::size_t contract_byte_index = program_counter + kNumPushedBytes - 1 - byte_index;
      std::uint8_t byte = 0;
      if (contract_byte_index < code.size()) {
        byte = code[contract_byte_index];
      }
      memcpy(reinterpret_cast<std::uint8_t*>(&pushed_value) + byte_index, &byte, 1);
    }
  } else {
    // The value is within bounds. Load from the contract code with a compile time size.
    for (std::size_t byte_index = 0; byte_index < kNumPushedBytes; byte_index++) {
      memcpy(reinterpret_cast<std::uint8_t*>(&pushed_value) + byte_index,
             &code[program_counter + kNumPushedBytes - 1 - byte_index], 1);
    }
  }

  // And skip the payload.
  program_counter += kNumPushedBytes;

  // And push this onto the stack.
  PushToStack(pushed_value);
  CONSUME_STATIC_GAS_FOR_OP(
      static_cast<EVMOpCode>(static_cast<std::size_t>(EVMOpCode::PUSH0) + kNumPushedBytes));
  return std::nullopt;
}

template <std::size_t kDupIndex>
FORCE_INLINE Optional<EvmCallFrameResult> EvmInterpreter::RunDupOp() {
  REQUIRE_STACK_HEIGHTS(kDupIndex, kDupIndex + 1);
  stack.emplace_back(stack[stack.size() - kDupIndex]);
  CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::DUP1)
  return std::nullopt;
}

template <std::size_t kSwapIndex>
FORCE_INLINE Optional<EvmCallFrameResult> EvmInterpreter::RunSwapOp() {
  REQUIRE_STACK_HEIGHTS(kSwapIndex + 1, kSwapIndex + 1);
  std::swap(stack[stack.size() - 1], stack[stack.size() - 1 - kSwapIndex]);
  CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SWAP1)
  return std::nullopt;
}

template <std::size_t kTopicCount>
FORCE_INLINE Optional<EvmCallFrameResult> EvmInterpreter::RunLogOp() {
  REQUIRE_STACK_HEIGHTS(2 + kTopicCount, 0);
  uint256 offset = PopFromStack();
  uint256 size = PopFromStack();
  std::array<Hash, kTopicCount> topics;
  for (int i = 0; i < kTopicCount; i++) {
    topics[i] = EvmExecutionEnvironment::GetLogTopic(PopFromStack());
  }
  STEP_TRY(execution_environment->RunLOG(offset, size, topics));
  // LOG ops have static gas costs, but each are different depending on topic count.
  // Use the formula below to work out the static gas cost instead.
  CONSUME_STATIC_GAS(375 + 375 * kTopicCount);
  return std::nullopt;
}

FORCE_INLINE Optional<EvmCallFrameResult> EvmInterpreter::Step() {
  EVMOpCode next_op;

  if (UNLIKELY(program_counter >= code.size())) {
    // The program counter has moved outside of the code. This is treated as if there was a 'STOP'
    // opcode there.
    next_op = EVMOpCode::STOP;
  } else {
    // Find the next op and advance the program counter.
    next_op = static_cast<EVMOpCode>(code[program_counter]);
  }

  program_counter++;

  switch (next_op) {
  case EVMOpCode::STOP: {
    // This is a terminating Op. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::STOP)
    STEP_TRY(TryConsumeRunningStaticGas());
    return EvmExecutionStatus::SUCCESS;
  }
  case EVMOpCode::ADD: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(uint256::AddAllowingOverflow(a, b));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::ADD)
    return std::nullopt;
  }
  case EVMOpCode::MUL: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(uint256::MulAllowingOverflow(a, b));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MUL)
    return std::nullopt;
  }
  case EVMOpCode::SUB: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(uint256::SubAllowingUnderflow(a, b));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SUB)
    return std::nullopt;
  }
  case EVMOpCode::DIV: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    if (b == 0) {
      PushToStack(0);
    } else {
      PushToStack(a / b);
    }
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::DIV)
    return std::nullopt;
  }
  case EVMOpCode::SDIV: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    auto a = static_cast<int256>(PopFromStack());
    auto b = static_cast<int256>(PopFromStack());
    if (b == 0) {
      PushToStack(0);
    } else {
      PushToStack(static_cast<uint256>(a / b));
    }
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SDIV)
    return std::nullopt;
  }
  case EVMOpCode::MOD: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    if (b == 0) {
      PushToStack(0);
    } else {
      PushToStack(a % b);
    }
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MOD)
    return std::nullopt;
  }
  case EVMOpCode::SMOD: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    auto a = static_cast<int256>(PopFromStack());
    auto b = static_cast<int256>(PopFromStack());
    if (b == 0) {
      PushToStack(0);
    } else {
      PushToStack(static_cast<uint256>(a % b));
    }
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SMOD)
    return std::nullopt;
  }
  case EVMOpCode::ADDMOD: {
    REQUIRE_STACK_HEIGHTS(3, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    uint256 n = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunADDMOD(a, b, n, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::ADDMOD)
    return std::nullopt;
  }
  case EVMOpCode::MULMOD: {
    REQUIRE_STACK_HEIGHTS(3, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    uint256 n = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunMULMOD(a, b, n, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MULMOD)
    return std::nullopt;
  }
  case EVMOpCode::EXP: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 exponent = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunEXP(a, exponent, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::EXP)
    return std::nullopt;
  }
  case EVMOpCode::SIGNEXTEND: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 b = PopFromStack();
    uint256 x = PopFromStack();
    PushToStack(Uint256SignExtend(b, x));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SIGNEXTEND)
    return std::nullopt;
  }
  case EVMOpCode::LT: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(a < b ? 1 : 0);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::LT)
    return std::nullopt;
  }
  case EVMOpCode::GT: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(a > b ? 1 : 0);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::GT)
    return std::nullopt;
  }
  case EVMOpCode::SLT: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    auto a = static_cast<int256>(PopFromStack());
    auto b = static_cast<int256>(PopFromStack());
    PushToStack(a < b ? 1 : 0);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SLT)
    return std::nullopt;
  }
  case EVMOpCode::SGT: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    auto a = static_cast<int256>(PopFromStack());
    auto b = static_cast<int256>(PopFromStack());
    PushToStack(a > b ? 1 : 0);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SGT)
    return std::nullopt;
  }
  case EVMOpCode::EQ: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(a == b ? 1 : 0);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::EQ)
    return std::nullopt;
  }
  case EVMOpCode::ISZERO: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 a = PopFromStack();
    PushToStack(a == 0 ? 1 : 0);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::ISZERO)
    return std::nullopt;
  }
  case EVMOpCode::AND: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(a & b);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::AND)
    return std::nullopt;
  }
  case EVMOpCode::OR: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(a | b);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::OR)
    return std::nullopt;
  }
  case EVMOpCode::XOR: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 a = PopFromStack();
    uint256 b = PopFromStack();
    PushToStack(a ^ b);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::XOR)
    return std::nullopt;
  }
  case EVMOpCode::NOT: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 a = PopFromStack();
    PushToStack(~a);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::NOT)
    return std::nullopt;
  }

  case EVMOpCode::BYTE: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 i = PopFromStack();
    uint256 x = PopFromStack();
    uint256 output;
    execution_environment->RunBYTE(i, x, output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::BYTE)
    return std::nullopt;
  }
  case EVMOpCode::SHL: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 shift = PopFromStack();
    uint256 value = PopFromStack();
    PushToStack(value << shift);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SHL)
    return std::nullopt;
  }
  case EVMOpCode::SHR: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 shift = PopFromStack();
    uint256 value = PopFromStack();
    PushToStack(value >> shift);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SHR)
    return std::nullopt;
  }
  case EVMOpCode::SAR: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 shift = PopFromStack();
    auto value = static_cast<int256>(PopFromStack());
    PushToStack(static_cast<uint256>(value >> shift));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SAR)
    return std::nullopt;
  }
  case EVMOpCode::KECCAK256: {
    REQUIRE_STACK_HEIGHTS(2, 1);
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    EvmExecutionEnvironment::StackEntry output;
    STEP_TRY(execution_environment->RunKECCAK256(offset, size, output));
    stack.emplace_back(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::KECCAK256)
    return std::nullopt;
  }
  case EVMOpCode::ADDRESS: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 address;
    execution_environment->RunADDRESS(address);
    PushToStack(address);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::ADDRESS)
    return std::nullopt;
  }
  case EVMOpCode::BALANCE: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 address = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunBALANCE(address, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::BALANCE)
    return std::nullopt;
  }
  case EVMOpCode::ORIGIN: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunORIGIN(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::ORIGIN)
    return std::nullopt;
  }
  case EVMOpCode::CALLER: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunCALLER(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALLER)
    return std::nullopt;
  }
  case EVMOpCode::CALLVALUE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunCALLVALUE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALLVALUE)
    return std::nullopt;
  }
  case EVMOpCode::CALLDATALOAD: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 i = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunCALLDATALOAD(i, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALLDATALOAD)
    return std::nullopt;
  }
  case EVMOpCode::CALLDATASIZE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunCALLDATASIZE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALLDATASIZE)
    return std::nullopt;
  }
  case EVMOpCode::CALLDATACOPY: {
    REQUIRE_STACK_HEIGHTS(3, 0);
    uint256 dest_offset = PopFromStack();
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    STEP_TRY(execution_environment->RunCALLDATACOPY(dest_offset, offset, size));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALLDATACOPY)
    return std::nullopt;
  }
  case EVMOpCode::CODESIZE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    PushToStack(code.size());
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CODESIZE)
    return std::nullopt;
  }
  case EVMOpCode::CODECOPY: {
    REQUIRE_STACK_HEIGHTS(3, 0);
    uint256 dest_offset = PopFromStack();
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    STEP_TRY(execution_environment->RunCODECOPY(dest_offset, offset, size));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CODECOPY)
    return std::nullopt;
  }
  case EVMOpCode::GASPRICE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunGASPRICE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::GASPRICE)
    return std::nullopt;
  }
  case EVMOpCode::EXTCODESIZE: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 address = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunEXTCODESIZE(address, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::EXTCODESIZE)
    return std::nullopt;
  }
  case EVMOpCode::EXTCODECOPY: {
    REQUIRE_STACK_HEIGHTS(4, 0);
    uint256 address = PopFromStack();
    uint256 dest_offset = PopFromStack();
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    STEP_TRY(execution_environment->RunEXTCODECOPY(address, dest_offset, offset, size));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::EXTCODECOPY)
    return std::nullopt;
  }
  case EVMOpCode::RETURNDATASIZE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunRETURNDATASIZE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::RETURNDATASIZE)
    return std::nullopt;
  }
  case EVMOpCode::RETURNDATACOPY: {
    REQUIRE_STACK_HEIGHTS(3, 0);
    uint256 dest_offset = PopFromStack();
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    STEP_TRY(execution_environment->RunRETURNDATACOPY(dest_offset, offset, size));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::RETURNDATACOPY)
    return std::nullopt;
  }
  case EVMOpCode::EXTCODEHASH: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 address = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunEXTCODEHASH(address, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::EXTCODEHASH)
    return std::nullopt;
  }
  case EVMOpCode::BLOCKHASH: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 block_number = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunBLOCKHASH(block_number, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::BLOCKHASH)
    return std::nullopt;
  }
  case EVMOpCode::COINBASE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunCOINBASE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::COINBASE)
    return std::nullopt;
  }
  case EVMOpCode::TIMESTAMP: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunTIMESTAMP(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::TIMESTAMP)
    return std::nullopt;
  }
  case EVMOpCode::NUMBER: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunNUMBER(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::NUMBER)
    return std::nullopt;
  }
  case EVMOpCode::PREVRANDAO: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunPREVRANDAO(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::PREVRANDAO)
    return std::nullopt;
  }
  case EVMOpCode::GASLIMIT: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunGASLIMIT(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::GASLIMIT)
    return std::nullopt;
  }
  case EVMOpCode::CHAINID: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunCHAINID(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CHAINID)
    return std::nullopt;
  }
  case EVMOpCode::SELFBALANCE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    STEP_TRY(execution_environment->RunSELFBALANCE(output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SELFBALANCE)
    return std::nullopt;
  }
  case EVMOpCode::BASEFEE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunBASEFEE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::BASEFEE)
    return std::nullopt;
  }
  case EVMOpCode::BLOBHASH: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 index = PopFromStack();
    uint256 output;
    execution_environment->RunBLOBHASH(index, output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::BLOBHASH)
    return std::nullopt;
  }
  case EVMOpCode::BLOBBASEFEE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 output;
    execution_environment->RunBLOBBASEFEE(output);
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::BLOBBASEFEE)
    return std::nullopt;
  }
  case EVMOpCode::POP: {
    REQUIRE_STACK_HEIGHTS(1, 0);
    if (execution_environment->GetExecutionChainState()
            .CurrentVersionedParameters()
            .evm_resolve_lazy_hashes_on_pop) {
      // `PopFromStack` resolves LAZY_HASH stack entries before popping it off the stack. This is
      // unnecessary to compute in `POP`ops as the value will get discarded anyway.
      // This is breaking change to optimise, as contract storage access patterns may differ whether
      // it's LAZY_HASH key has been previously resolved or not.
      PopFromStack();
    } else {
      // Simply pop the top of the stack, without resolving the value.
      stack.pop_back();
    }
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::POP)
    return std::nullopt;
  }
  case EVMOpCode::MLOAD: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 offset = PopFromStack();
    uint256 output;
    STEP_TRY(execution_environment->RunMLOAD(offset, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MLOAD)
    return std::nullopt;
  }
  case EVMOpCode::MSTORE: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    uint256 offset = PopFromStack();
    uint256 value = PopFromStack();
    STEP_TRY(execution_environment->RunMSTORE(offset, value));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MSTORE)
    return std::nullopt;
  }
  case EVMOpCode::MSTORE8: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    uint256 offset = PopFromStack();
    uint256 value = PopFromStack();
    STEP_TRY(execution_environment->RunMSTORE8(offset, value));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MSTORE8)
    return std::nullopt;
  }
  case EVMOpCode::SLOAD: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    EvmExecutionEnvironment::StackEntry key = stack.back();
    stack.pop_back();
    uint256 output;
    STEP_TRY(execution_environment->TryRunSLOAD(key, output));
    PushToStack(output);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SLOAD)
    return std::nullopt;
  }
  case EVMOpCode::SSTORE: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    EvmExecutionEnvironment::StackEntry key = stack.back();
    stack.pop_back();
    uint256 value = PopFromStack();
    STEP_TRY(execution_environment->TryRunSSTORE(key, value));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SSTORE)
    return std::nullopt;
  }
  case EVMOpCode::JUMP: {
    REQUIRE_STACK_HEIGHTS(1, 0);
    uint256 counter_big = PopFromStack();

    // Clamp the counter.
    std::uint64_t counter = counter_big.ClampTo48Bit();

    // Consume any running static gas before jumping to the next block.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::JUMP)
    STEP_TRY(TryConsumeRunningStaticGas());

    if (!IsValidJumpDestination(counter)) {
      return EvmExecutionStatus::INVALID_JUMP;
    }
    program_counter = counter;
    return std::nullopt;
  }
  case EVMOpCode::JUMPI: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    uint256 counter_big = PopFromStack();
    uint256 condition = PopFromStack();

    // Consume any running static gas before jumping to the next block.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::JUMPI)
    STEP_TRY(TryConsumeRunningStaticGas());

    // Clamp the counter.
    std::uint64_t counter = counter_big.ClampTo48Bit();

    if (condition != 0) {
      if (!IsValidJumpDestination(counter)) {
        // We only check the jump destination if the jump is taken.
        return EvmExecutionStatus::INVALID_JUMP;
      }

      // Run the conditional jump.
      program_counter = counter;
    }
    return std::nullopt;
  }
  case EVMOpCode::PC: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    // PC is incremented before the switch case - so we need to -1 here.
    PushToStack(program_counter - 1);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::PC)
    return std::nullopt;
  }
  case EVMOpCode::MSIZE: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    uint256 value;
    execution_environment->RunMSIZE(value);
    PushToStack(value);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MSIZE)
    return std::nullopt;
  }
  case EVMOpCode::GAS: {
    REQUIRE_STACK_HEIGHTS(0, 1);
    // Consume any running static gas before serving the GAS op.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::GAS)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 output;
    execution_environment->RunGAS(output);
    PushToStack(output);
    return std::nullopt;
  }
  case EVMOpCode::JUMPDEST: {
    // Make sure we consume any running static gas from the previous block before proceeding.
    STEP_TRY(TryConsumeRunningStaticGas());
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::JUMPDEST)
    return std::nullopt;
  }
  case EVMOpCode::TLOAD: {
    REQUIRE_STACK_HEIGHTS(1, 1);
    uint256 key = PopFromStack();
    uint256 value;
    execution_environment->RunTLOAD(key, value);
    PushToStack(value);
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::TLOAD)
    return std::nullopt;
  }
  case EVMOpCode::TSTORE: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    uint256 key = PopFromStack();
    uint256 value = PopFromStack();
    STEP_TRY(execution_environment->RunTSTORE(key, value));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::TSTORE)
    return std::nullopt;
  }

  case EVMOpCode::MCOPY: {
    REQUIRE_STACK_HEIGHTS(3, 0);
    auto dest_offset = PopFromStack();
    auto offset = PopFromStack();
    auto size = PopFromStack();
    STEP_TRY(execution_environment->RunMCOPY(dest_offset, offset, size));
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::MCOPY)
    return std::nullopt;
  }

#define PUSH_CASE(kNumPushedBytes)         \
  case EVMOpCode::PUSH##kNumPushedBytes: { \
    return RunPushOp<kNumPushedBytes>();   \
  }
    PUSH_CASE(0)
    PUSH_CASE(1)
    PUSH_CASE(2)
    PUSH_CASE(3)
    PUSH_CASE(4)
    PUSH_CASE(5)
    PUSH_CASE(6)
    PUSH_CASE(7)
    PUSH_CASE(8)
    PUSH_CASE(9)
    PUSH_CASE(10)
    PUSH_CASE(11)
    PUSH_CASE(12)
    PUSH_CASE(13)
    PUSH_CASE(14)
    PUSH_CASE(15)
    PUSH_CASE(16)
    PUSH_CASE(17)
    PUSH_CASE(18)
    PUSH_CASE(19)
    PUSH_CASE(20)
    PUSH_CASE(21)
    PUSH_CASE(22)
    PUSH_CASE(23)
    PUSH_CASE(24)
    PUSH_CASE(25)
    PUSH_CASE(26)
    PUSH_CASE(27)
    PUSH_CASE(28)
    PUSH_CASE(29)
    PUSH_CASE(30)
    PUSH_CASE(31)
    PUSH_CASE(32)

#define DUP_CASE(kDupIndex)         \
  case EVMOpCode::DUP##kDupIndex: { \
    return RunDupOp<kDupIndex>();   \
  }
    DUP_CASE(1)
    DUP_CASE(2)
    DUP_CASE(3)
    DUP_CASE(4)
    DUP_CASE(5)
    DUP_CASE(6)
    DUP_CASE(7)
    DUP_CASE(8)
    DUP_CASE(9)
    DUP_CASE(10)
    DUP_CASE(11)
    DUP_CASE(12)
    DUP_CASE(13)
    DUP_CASE(14)
    DUP_CASE(15)
    DUP_CASE(16)

#define SWAP_CASE(kSwapIndex)         \
  case EVMOpCode::SWAP##kSwapIndex: { \
    return RunSwapOp<kSwapIndex>();   \
  }
    SWAP_CASE(1)
    SWAP_CASE(2)
    SWAP_CASE(3)
    SWAP_CASE(4)
    SWAP_CASE(5)
    SWAP_CASE(6)
    SWAP_CASE(7)
    SWAP_CASE(8)
    SWAP_CASE(9)
    SWAP_CASE(10)
    SWAP_CASE(11)
    SWAP_CASE(12)
    SWAP_CASE(13)
    SWAP_CASE(14)
    SWAP_CASE(15)
    SWAP_CASE(16)

#define LOG_CASE(kTopicCount)         \
  case EVMOpCode::LOG##kTopicCount: { \
    return RunLogOp<kTopicCount>();   \
  }
    LOG_CASE(0)
    LOG_CASE(1)
    LOG_CASE(2)
    LOG_CASE(3)
    LOG_CASE(4)

  case EVMOpCode::CREATE: {
    REQUIRE_STACK_HEIGHTS(3, 1);
    uint256 value = PopFromStack();
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    // This op creates a new call frame. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CREATE)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 output;
    STEP_TRY(execution_environment->RunCREATE(value, offset, size, output));
    PushToStack(output);
    return std::nullopt;
  }
  case EVMOpCode::CALL: {
    REQUIRE_STACK_HEIGHTS(7, 1);
    uint256 gas = PopFromStack();
    uint256 address = PopFromStack();
    uint256 value = PopFromStack();
    uint256 args_offset = PopFromStack();
    uint256 args_size = PopFromStack();
    uint256 ret_offset = PopFromStack();
    uint256 ret_size = PopFromStack();
    // This op creates a new call frame. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALL)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 output;
    STEP_TRY(execution_environment->RunCALL(gas, address, value, args_offset, args_size, ret_offset,
                                            ret_size, output));
    PushToStack(output);
    return std::nullopt;
  }
  case EVMOpCode::CALLCODE: {
    REQUIRE_STACK_HEIGHTS(7, 1);
    uint256 gas = PopFromStack();
    uint256 address = PopFromStack();
    uint256 value = PopFromStack();
    uint256 args_offset = PopFromStack();
    uint256 args_size = PopFromStack();
    uint256 ret_offset = PopFromStack();
    uint256 ret_size = PopFromStack();
    // This op creates a new call frame. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CALLCODE)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 output;
    STEP_TRY(execution_environment->RunCALLCODE(gas, address, value, args_offset, args_size,
                                                ret_offset, ret_size, output));
    PushToStack(output);
    return std::nullopt;
  }
  case EVMOpCode::RETURN: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    // This is a terminating Op. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::RETURN)
    STEP_TRY(TryConsumeRunningStaticGas());
    return execution_environment->RunRETURN(offset, size);
  }
  case EVMOpCode::DELEGATECALL: {
    REQUIRE_STACK_HEIGHTS(6, 1);
    uint256 gas = PopFromStack();
    uint256 address = PopFromStack();
    uint256 args_offset = PopFromStack();
    uint256 args_size = PopFromStack();
    uint256 ret_offset = PopFromStack();
    uint256 ret_size = PopFromStack();
    // This op creates a new call frame. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::DELEGATECALL)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 output;
    STEP_TRY(execution_environment->RunDELEGATECALL(gas, address, args_offset, args_size,
                                                    ret_offset, ret_size, output));
    PushToStack(output);

    return std::nullopt;
  }
  case EVMOpCode::CREATE2: {
    REQUIRE_STACK_HEIGHTS(4, 1);
    uint256 value = PopFromStack();
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    uint256 salt = PopFromStack();
    // This op creates a new call frame. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::CREATE2)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 output;
    STEP_TRY(execution_environment->RunCREATE2(value, offset, size, salt, output));
    PushToStack(output);
    return std::nullopt;
  }
  case EVMOpCode::STATICCALL: {
    REQUIRE_STACK_HEIGHTS(6, 1);
    uint256 gas = PopFromStack();
    uint256 address = PopFromStack();
    uint256 args_offset = PopFromStack();
    uint256 args_size = PopFromStack();
    uint256 ret_offset = PopFromStack();
    uint256 ret_size = PopFromStack();
    // This op creates a new call frame. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::STATICCALL)
    STEP_TRY(TryConsumeRunningStaticGas());
    uint256 success;
    STEP_TRY(execution_environment->RunSTATICCALL(gas, address, args_offset, args_size, ret_offset,
                                                  ret_size, success));
    PushToStack(success);
    return std::nullopt;
  }
  case EVMOpCode::REVERT: {
    REQUIRE_STACK_HEIGHTS(2, 0);
    uint256 offset = PopFromStack();
    uint256 size = PopFromStack();
    // This is a terminating Op. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::REVERT)
    STEP_TRY(TryConsumeRunningStaticGas());
    return execution_environment->RunREVERT(offset, size);
  }
  case EVMOpCode::SELFDESTRUCT: {
    REQUIRE_STACK_HEIGHTS(1, 0);
    uint256 address = PopFromStack();
    // This is a terminating Op. Consume any running static gas.
    CONSUME_STATIC_GAS_FOR_OP(EVMOpCode::SELFDESTRUCT)
    STEP_TRY(TryConsumeRunningStaticGas());
    return execution_environment->RunSELFDESTRUCT(address);
  }
  default:
    // Any invalid instruction is treated as equivalent to the INVALID opcode, so this default case
    // is the same as the case for EVMOpCode::INVALID.
    //
    // Consume all running static gas.
    STEP_TRY(TryConsumeRunningStaticGas());

    // Then consume all remaining gas.
    execution_environment->GetExecutionResourceManager().ConsumeAllRemainingGas();

    // Then return with an invalid opcode.
    return EvmExecutionStatus::INVALID_OPCODE;
  }
}

FORCE_INLINE void EvmInterpreter::PushToStack(uint256 value) {
  stack.emplace_back(
      EvmExecutionEnvironment::StackEntry{value, EvmExecutionEnvironment::StackEntryType::VALUE});
}

FORCE_INLINE uint256 EvmInterpreter::PopFromStack() {
  DEBUG_ASSERT(stack.size() > 0);
  uint256 value = PeekFromStack(0);
  stack.pop_back();
  return value;
}

FORCE_INLINE uint256 EvmInterpreter::PeekFromStack(std::uint64_t index_from_top) {
  DEBUG_ASSERT(index_from_top < stack.size());
  EvmExecutionEnvironment::StackEntry& stack_entry = stack[stack.size() - 1 - index_from_top];
  return execution_environment->GetStackEntryValue(stack_entry);
}

FORCE_INLINE void EvmInterpreter::AddRunningStaticGas(const std::uint64_t gas) {
  running_static_gas += gas;
}

FORCE_INLINE EvmResult<void> EvmInterpreter::TryConsumeRunningStaticGas() {
  TRY_CONSUME_GAS(
      execution_environment->GetExecutionResourceManager().ConsumeGas(running_static_gas));
  running_static_gas = 0;
  return ResultOk();
}

FORCE_INLINE bool EvmInterpreter::IsValidJumpDestination(std::uint64_t pc) {
  DEBUG_ASSERT(valid_jump_destinations != nullptr);
  DEBUG_ASSERT(valid_jump_destinations->GetNumElements() == code.size());
  return pc < code.size() && valid_jump_destinations->IsSet(pc);
}

}  // namespace somnia