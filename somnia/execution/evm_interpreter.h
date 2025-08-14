#pragma once
#include "evm_common.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/parameters/parameters.h"

namespace somnia {

struct EvmInterpreter {
  EvmCallFrameResult Execute(EvmExecutionEnvironment& in_execution_environment,
                             ExecutionStagedContractHandle& in_code);
  EvmCallFrameResult ExecuteWithTracer(EvmExecutionEnvironment& in_execution_environment,
                                       ExecutionStagedContractHandle& in_code,
                                       ExecutionTracer& tracer);

  // These methods are exposed for the purposes of testing the interpreter only. They wrap the
  // internal functions (while also creating linkable versions of them, as the internal methods are
  // inlined).
  void TestInitialise(EvmExecutionEnvironment& execution_environment,
                      ExecutionStagedContractHandle& code);
  // This will consume all running gas after each step.
  Optional<EvmCallFrameResult> TestStep();
  void TestPushToStack(uint256 value);
  Span<EvmExecutionEnvironment::StackEntry> TestPeekStack();

private:
  EvmExecutionEnvironment* execution_environment = nullptr;
  ByteSpanConst code;
  const Bitset* valid_jump_destinations = nullptr;
  std::uint64_t program_counter = 0;
  CachedVector<EvmExecutionEnvironment::StackEntry> stack;
  // The interpreter keeps a running counter of static gas consumed by EVM ops.
  // To maintain correctness, gas must be consumed by the interpreter's resource manager via
  // `TryConsumeRunningStaticGas()` on running:
  // - Any call-frame op (CALL and CREATE variations)
  // - Any terminating op (STOP, RETURN, REVERT, SELFDESTRUCT)
  // - Any op marking the end of a basic block (JUMP, JUMPI, and before JUMPDEST)
  // - The GAS op
  // This must match the compiler semantics described in `codegen.h`.
  std::uint64_t running_static_gas = 0;

  void Initialise(EvmExecutionEnvironment& execution_environment,
                  ExecutionStagedContractHandle& code);
  Optional<EvmCallFrameResult> Step();
  void PushToStack(uint256 value);
  uint256 PopFromStack();
  uint256 PeekFromStack(std::uint64_t index_from_top);
  // Internal function that `Execute()` and `ExecuteWithTracer()` wraps around. We template whether
  // tracing is enabled so we can compile away any tracing checks when we don't need them.
  template <bool TracingEnabled>
  EvmCallFrameResult ExecuteInternal(EvmExecutionEnvironment& in_execution_environment,
                                     ExecutionStagedContractHandle& in_code,
                                     Optional<ExecutionTracer&> tracer = std::nullopt);
  bool IsValidJumpDestination(std::uint64_t pc);
  void AddRunningStaticGas(std::uint64_t gas);
  EvmResult<void> TryConsumeRunningStaticGas();
  template <std::size_t kNumPushedBytes>
  Optional<EvmCallFrameResult> RunPushOp();
  template <std::size_t kDupIndex>
  Optional<EvmCallFrameResult> RunDupOp();
  template <std::size_t kSwapIndex>
  Optional<EvmCallFrameResult> RunSwapOp();
  template <std::size_t kTopicCount>
  Optional<EvmCallFrameResult> RunLogOp();
};

}  // namespace somnia