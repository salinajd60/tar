#pragma once

#include "somnia/api/api_common.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/lib/logging.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/contract_storage.impl.h"

namespace somnia::api {

// This is the default Ethereum tracer, which traces op-codes. We currently only support including
// the stack, not memory or storage.
struct APIOpTracer : public ExecutionTracer {
  // This is the struct output for each operation. This format matches geth.
  struct JSONOp {
    std::uint64_t pc = 0;
    std::string op;
    std::uint64_t gas;
    std::uint64_t gasCost;
    std::uint64_t depth;
    std::vector<json::Quantity<uint256>> stack;
  };

  struct JSONResult {
    // geth calls the operations "structLogs".
    std::vector<JSONOp> structLogs;
  };

  // This is the list of ops being executed.
  std::vector<JSONOp> ops;

  // We track the current call frame depth.
  std::uint64_t depth = 0;

  // We keep a stack of the operations whose gas cost has not been added to the JSONOp yet. For most
  // operations, this is immediately added in IntepreterPostOp after the op is executed, but for ops
  // which call other call frames, this stack will contain the op until that inner call frame has
  // completed, which is the point we know how much gas that op consumed.
  std::vector<std::size_t> op_indices_awaiting_gas_cost_stack;

  JSONResult ConsumeResult() {
    return JSONResult{std::move(ops)};
  }

  virtual void PreCallFrame(const ExecutionResourceManager&, const EvmCallFrameRequest&) override {
    depth++;
  }

  virtual void PostCallFrame(const ExecutionResourceManager&, const EvmCallFrameResult&) override {
    RELEASE_ASSERT(depth > 0);
    depth--;
  }

  virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                               const PreOpTrace& pre_op_trace) override {
    // Add the op.
    JSONOp op;
    op.pc = pre_op_trace.program_counter;
    op.op = fmt::format("{}", pre_op_trace.next_opcode);
    op.gas = CalculateGasRemaining(pre_op_trace.gas_remaining, pre_op_trace.current_static_gas);
    // The gas cost is filled in after the op is executed.
    op.gasCost = 0;
    op.depth = depth;
    for (const auto& stack_entry : pre_op_trace.stack) {
      op.stack.emplace_back(execution_environment.StaticallyResolveStackEntry(stack_entry));
    }
    ops.emplace_back(std::move(op));

    // Mark that this op index requires the gas cost filling in.
    op_indices_awaiting_gas_cost_stack.emplace_back(ops.size() - 1);
  }

  virtual void IntepreterPostOp(EvmExecutionEnvironment& execution_environment,
                                const PostOpTrace& post_op_trace) override {
    // This must be the top operation in op_indices_awaiting_gas_cost_stack.
    RELEASE_ASSERT(!op_indices_awaiting_gas_cost_stack.empty());
    JSONOp& op = ops[op_indices_awaiting_gas_cost_stack.back()];

    // This op must be awaiting the gas cost. Fill it in.
    RELEASE_ASSERT(op.gasCost == 0);
    std::uint64_t gas_remaining =
        CalculateGasRemaining(post_op_trace.gas_remaining, post_op_trace.current_static_gas);
    RELEASE_ASSERT(gas_remaining <= op.gas);
    op.gasCost = op.gas - gas_remaining;
    op_indices_awaiting_gas_cost_stack.pop_back();
  }
};

}  // namespace somnia::api