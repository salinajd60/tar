#include "somnia/execution/evm_tracing.h"

namespace somnia {

void DebugPrintExecutionTracer::PreCallFrame(const ExecutionResourceManager& resource_manager,
                                             const EvmCallFrameRequest& request) {
  if (has_any_error) {
    // We have already logged an error. Don't log any more.
    return;
  }

  spdlog::debug(
      "Call frame: {}{} {} (gas limit {} value {} data size {})",
      std::string(std::min<std::size_t>(call_frame_depth, 10) * 4, ' '), request.GetType(),
      request.GetType() != EvmCallFrameRequest::Type::CREATE_CONTRACT
          ? request.GetAccountUsedForCode()
          : ZeroAddress(),
      resource_manager.GetGasRemaining(), request.GetValue(), request.GetCallData().size());
  call_frame_depth++;
}

void DebugPrintExecutionTracer::PostCallFrame(const ExecutionResourceManager& resource_manager,
                                              const EvmCallFrameResult& execution_result) {
  if (has_any_error) {
    // We have already logged an error. Don't log any more.
    return;
  }

  RELEASE_ASSERT(call_frame_depth > 0);
  call_frame_depth--;
  spdlog::debug("Call frame: {}{} (gas rem {}) (created contract {})",
                std::string(std::min<std::size_t>(call_frame_depth, 10) * 4, ' '),
                execution_result.status, resource_manager.GetGasRemaining(),
                execution_result.created_contract_address);
}

void DebugPrintExecutionTracer::IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                                                const PreOpTrace& pre_op_trace) {
  spdlog::debug("\t\t\tinterpreter op index={} depth={} gas={} op={}", op_index++, call_frame_depth,
                CalculateGasRemaining(pre_op_trace.gas_remaining, pre_op_trace.current_static_gas),
                FormattedOp{execution_environment, pre_op_trace.program_counter,
                            pre_op_trace.next_opcode, pre_op_trace.stack});
}

bool DebugPrintExecutionTracer::HasAnyError() const {
  return has_any_error;
}

}  // namespace somnia
