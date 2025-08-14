#pragma once

#include "api_prestate_tracer.h"
#include "somnia/api/api_common.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/execution/precompile_executor.h"
#include "somnia/lib/logging.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/contract_storage.impl.h"

namespace somnia::api {

// This is a Somnia-specific tracer which includes all the necessary gas corrections to replay a
// transaction on a different Ethereum execution client, including the gas consumed by any operation
// whose Somnia gas differs from the Etheruem gas. It also includes the pre and post state of the
// transaction, from `APIPrestateTracer`. It is used by Cuthbert to make sure our execution is
// semantically identical to Ethereum, besides specifically gas.
//
// Note that this tracer _only_ provides gas corrections, not output corrections or any other
// semantic corrections.
struct APIGasCorrectionTracer : public APIPrestateTracer {
  struct OpGasCorrection {
    // This is the index of the executed operation local to its call frame.
    std::uint64_t op_index_in_call_frame;
    // This gas correction should be applied before executing the op.
    std::uint64_t gas_correction_before;
    // This gas correction should be applied after executing the op.
    std::uint64_t gas_correction_after;
    // If true, this op should end the call frame with an out-of-gas error (before executing the
    // op).
    bool resulted_in_out_of_gas = false;
  };

  struct CallFrameGasCorrection {
    // This contains the set of ops that need their gas correcting.
    std::vector<OpGasCorrection> op_gas_corrections;
    // If true, the call frame should end with an out-of-gas before any ops are executed.
    bool ran_out_of_gas_before_any_op = false;
    // Although every op (including CALL) has their gas correctly applied, a root call frame with no
    // operations (e.g. a value transfer) still needs its gas usage corrected.
    std::uint64_t gas_remaining_after_call_frame = 0;
  };

  std::vector<CallFrameGasCorrection> call_frame_gas_corrections;

  APIGasCorrectionTracer(const WorldStateRecording& execution_recording)
  : APIPrestateTracer{execution_recording} {}

  virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                            const EvmCallFrameRequest& request) override {
    APIPrestateTracer::PreCallFrame(resource_manager, request);

    // Add a call frame correction, to be filled in when this call frame ends. We add it here so
    // that the replayer can line up the call frame corrections by the index that the call frame
    // starts.
    call_frame_gas_corrections.emplace_back();

    // Add a call frame to the stack.
    call_frame_stack.emplace_back().call_frame_correction_index =
        call_frame_gas_corrections.size() - 1;
  }

  virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                             const EvmCallFrameResult& execution_result) override {
    APIPrestateTracer::PostCallFrame(resource_manager, execution_result);

    // Add the current call frame state to the call frame gas corrections.
    RELEASE_ASSERT(!call_frame_stack.empty());
    CallFrameState& call_frame_state = call_frame_stack.back();
    CallFrameGasCorrection& call_frame_gas_correction =
        call_frame_gas_corrections[call_frame_state.call_frame_correction_index];
    call_frame_gas_correction.op_gas_corrections = std::move(call_frame_state.op_gas_corrections);
    call_frame_gas_correction.ran_out_of_gas_before_any_op =
        call_frame_state.next_op_index_in_call_frame == 0 &&
        execution_result.status == EvmExecutionStatus::OUT_OF_GAS;
    call_frame_gas_correction.gas_remaining_after_call_frame = resource_manager.GetGasRemaining();

    // Then pop off the call frame stack.
    call_frame_stack.pop_back();
  }

  virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                               const PreOpTrace& pre_op_trace) override {
    APIPrestateTracer::IntepreterPreOp(execution_environment, pre_op_trace);

    // Look up the current call frame.
    RELEASE_ASSERT(!call_frame_stack.empty());
    CallFrameState& call_frame_state = call_frame_stack.back();
    RELEASE_ASSERT(!call_frame_state.correcting_current_op);
    std::uint64_t op_index_in_call_frame = call_frame_state.next_op_index_in_call_frame++;

    if (op_index_in_call_frame > 0 &&
        !kOpShouldCorrectGasAfter[static_cast<std::size_t>(pre_op_trace.next_opcode)]) {
      // We do not need to correct the gas after this op-code, and it is not the first op in the
      // call frame. Nothing to correct.
      return;
    }

    // Add a gas correction for this op to the current call frame.
    OpGasCorrection& gas_correction = call_frame_state.op_gas_corrections.emplace_back();
    gas_correction.op_index_in_call_frame = op_index_in_call_frame;
    call_frame_state.correcting_current_op = true;

    if (pre_op_trace.next_opcode == EVMOpCode::GAS) {
      // The gas before the GAS opcode impacts the output, so it must be correct, factoring in the
      // current static gas.
      gas_correction.gas_correction_before =
          CalculateGasRemaining(pre_op_trace.gas_remaining, pre_op_trace.current_static_gas);
    } else {
      // Otherwise set the gas to the maximum possible gas, to allow the Ethereum client to never
      // have an out-of-gas failure. The gas after the op is then set in `IntepreterPostOp`, which
      // corrects this.
      gas_correction.gas_correction_before = kMaxPossibleGas;
    }
  }

  virtual void IntepreterPostOp(EvmExecutionEnvironment& execution_environment,
                                const PostOpTrace& post_op_trace) override {
    APIPrestateTracer::IntepreterPostOp(execution_environment, post_op_trace);

    // Look up the current call frame.
    RELEASE_ASSERT(!call_frame_stack.empty());
    CallFrameState& call_frame_state = call_frame_stack.back();

    if (!call_frame_state.correcting_current_op) {
      // We are not correcting this op, so nothing to do.
      return;
    }

    // Add the gas after this op.
    RELEASE_ASSERT(!call_frame_state.op_gas_corrections.empty());
    OpGasCorrection& gas_correction = call_frame_state.op_gas_corrections.back();
    gas_correction.gas_correction_after =
        CalculateGasRemaining(post_op_trace.gas_remaining, post_op_trace.current_static_gas);
    call_frame_state.correcting_current_op = false;

    if (post_op_trace.result && post_op_trace.result->status == EvmExecutionStatus::OUT_OF_GAS) {
      // Mark this operation as causing the call frame to run out of gas if it resulted in a
      // reverted result.
      gas_correction.resulted_in_out_of_gas = true;
    }

    if (IsOutOfGas(post_op_trace.gas_remaining, post_op_trace.current_static_gas)) {
      // Mark this operation as causing the call frame to run out of gas if, after factoring in the
      // static running gas, a normal Ethereum client would mark this op as running out of gas.
      gas_correction.resulted_in_out_of_gas = true;
    }
  }

private:
  struct CallFrameState {
    std::uint64_t call_frame_correction_index = 0;
    std::size_t next_op_index_in_call_frame = 0;
    bool correcting_current_op = false;
    std::vector<OpGasCorrection> op_gas_corrections;
  };

  std::vector<CallFrameState> call_frame_stack;

  // These are the EVM ops for which Somnia has potentially diverging gas to Ethereum. All other ops
  // do not require gas corrections and therefore do not appear in this tracer's output.
  static constexpr std::array<std::uint8_t, 256> kOpShouldCorrectGasAfter = [] {
    std::array<std::uint8_t, 256> table = {};
    table[static_cast<std::size_t>(EVMOpCode::SLOAD)] = true;
    table[static_cast<std::size_t>(EVMOpCode::SSTORE)] = true;
    table[static_cast<std::size_t>(EVMOpCode::SELFBALANCE)] = true;
    table[static_cast<std::size_t>(EVMOpCode::KECCAK256)] = true;
    table[static_cast<std::size_t>(EVMOpCode::ADDMOD)] = true;
    table[static_cast<std::size_t>(EVMOpCode::MULMOD)] = true;
    table[static_cast<std::size_t>(EVMOpCode::BALANCE)] = true;
    table[static_cast<std::size_t>(EVMOpCode::EXTCODESIZE)] = true;
    table[static_cast<std::size_t>(EVMOpCode::EXTCODECOPY)] = true;
    table[static_cast<std::size_t>(EVMOpCode::EXTCODEHASH)] = true;
    table[static_cast<std::size_t>(EVMOpCode::SELFDESTRUCT)] = true;
    table[static_cast<std::size_t>(EVMOpCode::CALL)] = true;
    table[static_cast<std::size_t>(EVMOpCode::STATICCALL)] = true;
    table[static_cast<std::size_t>(EVMOpCode::DELEGATECALL)] = true;
    table[static_cast<std::size_t>(EVMOpCode::CALLCODE)] = true;
    table[static_cast<std::size_t>(EVMOpCode::CREATE)] = true;
    table[static_cast<std::size_t>(EVMOpCode::CREATE2)] = true;
    table[static_cast<std::size_t>(EVMOpCode::LOG0)] = true;
    table[static_cast<std::size_t>(EVMOpCode::LOG1)] = true;
    table[static_cast<std::size_t>(EVMOpCode::LOG2)] = true;
    table[static_cast<std::size_t>(EVMOpCode::LOG3)] = true;
    table[static_cast<std::size_t>(EVMOpCode::LOG4)] = true;
    return table;
  }();
};

}  // namespace somnia::api