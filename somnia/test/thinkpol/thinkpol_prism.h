#pragma once

#include "somnia/execution/evm_common.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/ice/ice_group.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/execution_state.h"
#include "somnia/storage/storage_database.h"
#include "somnia/storage/storage_key.h"
#include "somnia/test/common.h"
#include "somnia/test/thinkpol/json_test_file.h"

namespace somnia {

// PrismThinkpolHarness runs an Ethereum transaction on both the Interpreter and
// Prism compiler, and asserts that they behave equivalently.
//
// The test harness runs the interpreter, records its traces and post-execution world state, then
// runs the same transaction on the compiler, asserting that the traces and post-execution world
// states are equal. Note that we test the correctness of every compiler op against the interpreter
// ops, by comparing each op input and output; therefore ops that are inlined by the compiler are
// skipped.
struct PrismThinkpolHarness : ThinkpolHarness {
  PrismThinkpolHarness(const std::string& test_json_file) : ThinkpolHarness{test_json_file} {}

  bool RunTest() {
    if (transaction.transaction_type == TransactionType::CREATE_CONTRACT) {
      spdlog::info("Contract creation transactions aren't affected by Prism. Skipping.");
      return true;
    }

    if (test_file.transaction.blobVersionedHashes &&
        !test_file.transaction.blobVersionedHashes->empty()) {
      spdlog::info(
          "Somnia does not support EIP-4844, so skipping this transaction as it contains blobs.");
      return true;
    }

    if (test_file.transaction.gas.value > kMaxPossibleGas) {
      spdlog::info(
          "Somnia only supports gas limits < 2^48, and this transaction's gas limit is above "
          "that. Skipping.");
      return true;
    }

    if (transaction.execution_gas_limit > test_file.block.gasLimit.value) {
      spdlog::info(
          "Transaction has gas limit above the block's gas limit, so this is not a valid Ethereum "
          "transaction. Skipping.");
      return true;
    }

    // Create the world state.
    LoadWorldState();

    // Take a snapshot of the world state pre-execution.
    StorageDatabase& storage_database = GetStaticResources().storage_database;
    Hash pre_execution_state_snapshot = world_state->TakeSnapshot(storage_database);

    // First, run the interpreter and log its traces.
    InterpreterLoggerTracer interpreter_tracer;
    TransactionReceipt interpreter_receipt;
    {
      spdlog::info("Executing Transaction with Interpreter");

      ChainParameters interpreter_chain_parameters = chain_parameters;
      interpreter_chain_parameters.local_parameters.prism_parameters.enable_compiler = false;

      TransactionExecutor::ExecutionParameters execution_parameters;
      execution_parameters.transaction_tracer = interpreter_tracer;
      execution_parameters.access_list = access_list;
      TransactionExecutor transaction_executor{interpreter_chain_parameters, *world_state, false,
                                               false};
      transaction_executor.ExecuteTransaction(transaction, interpreter_receipt,
                                              execution_parameters);
      spdlog::info("Transaction executed with interpreter: {}", interpreter_receipt);
    }

    // Take a snapshot of the world state post-interpreter, and reload the pre-execution snapshot
    // for the compiler.
    Hash post_interpreter_state_snapshot = world_state->TakeSnapshot(storage_database);
    world_state->LoadSnapshot(storage_database, pre_execution_state_snapshot);

    // Then, run the execution with Prism using the interpreter trace output as reference.
    ThinkpolPrismTracer prism_tracer{interpreter_tracer.CollectTraceResult()};
    TransactionReceipt compiler_receipt;
    {
      spdlog::info("Executing Transaction with compiler");

      ChainParameters compiler_chain_parameters = chain_parameters;
      compiler_chain_parameters.local_parameters.prism_parameters.enable_compiler = true;
      compiler_chain_parameters.local_parameters.prism_parameters.compiler_run_in_background =
          false;
      compiler_chain_parameters.local_parameters.prism_parameters.compiler_use_clang = false;
      compiler_chain_parameters.local_parameters.prism_parameters.assemble_trace_capability = true;
      compiler_chain_parameters.local_parameters.prism_parameters.verbose_logging = true;

      TransactionExecutor::ExecutionParameters execution_parameters;
      execution_parameters.transaction_tracer = prism_tracer;
      execution_parameters.access_list = access_list;
      TransactionExecutor transaction_executor{compiler_chain_parameters, *world_state, false,
                                               false};
      transaction_executor.ExecuteTransaction(transaction, compiler_receipt, execution_parameters);
      spdlog::info("Transaction executed with compiler: {}", compiler_receipt);
    }

    // Take a snapshot of the world state post-compiler.
    Hash post_compiler_state_snapshot = world_state->TakeSnapshot(storage_database);

    // Collect any errors on the prism tracer.
    bool success = !prism_tracer.HasAnyError();
    if (!success) {
      spdlog::error("Prism tracer encountered errors during execution.");
    }

    // Compare the receipts.
    std::string interpreter_receipt_str = fmt::format("{}", interpreter_receipt);
    std::string compiler_receipt_str = fmt::format("{}", compiler_receipt);

    if (compiler_receipt_str != interpreter_receipt_str) {
      spdlog::error("Diverging receipt. Interpreter {}. Compiler {}.", interpreter_receipt_str,
                    compiler_receipt);
      success = false;
    }

    // Compare the snapshot hash.
    if (post_compiler_state_snapshot != post_interpreter_state_snapshot) {
      spdlog::error("Divergent world state post-execution. Interpreter {}. Compiler {}.",
                    HashToHexString(post_interpreter_state_snapshot),
                    HashToHexString(post_compiler_state_snapshot));

      WorldState::Snapshot interpreter_snapshot =
          DumpWorldStateSnapshot(storage_database, post_interpreter_state_snapshot);
      WorldState::Snapshot compiler_snapshot =
          DumpWorldStateSnapshot(storage_database, post_compiler_state_snapshot);

      if (interpreter_snapshot.ice_group_snapshot != compiler_snapshot.ice_group_snapshot) {
        // Dump the IceGroupSnapshots
        ice::IceGroup::Snapshot interpreter_ice_group_snapshot =
            DumpIceGroupSnapshot(storage_database, interpreter_snapshot.ice_group_snapshot);
        ice::IceGroup::Snapshot compiler_ice_group_snapshot =
            DumpIceGroupSnapshot(storage_database, compiler_snapshot.ice_group_snapshot);
      }
      success = false;
    }

    // Finally, since the Prism assembler changes when the tracer is enabled, we must make sure that
    // a non-traced "production" Prism program yields exactly the same output as a traced one.

    // Re-load the world state to pre-execution
    world_state->LoadSnapshot(storage_database, pre_execution_state_snapshot);

    // Then, run the execution with Prism without any tracing enabled.
    TransactionReceipt no_trace_compiler_receipt;
    {
      ChainParameters compiler_chain_parameters = chain_parameters;
      compiler_chain_parameters.local_parameters.prism_parameters.enable_compiler = true;
      compiler_chain_parameters.local_parameters.prism_parameters.compiler_run_in_background =
          false;
      compiler_chain_parameters.local_parameters.prism_parameters.compiler_use_clang = false;
      compiler_chain_parameters.local_parameters.prism_parameters.assemble_trace_capability = false;
      compiler_chain_parameters.local_parameters.prism_parameters.verbose_logging = false;

      TransactionExecutor::ExecutionParameters execution_parameters;
      execution_parameters.access_list = access_list;
      TransactionExecutor transaction_executor{compiler_chain_parameters, *world_state, false,
                                               false};
      transaction_executor.ExecuteTransaction(transaction, no_trace_compiler_receipt,
                                              execution_parameters);
      spdlog::info("Transaction executed with compiler without tracing: {}",
                   no_trace_compiler_receipt);
    }

    // Take a snapshot of the world state post-compiler execution without tracing.
    Hash post_no_trace_compiler_state_snapshot = world_state->TakeSnapshot(storage_database);

    // Compare the receipts.
    std::string no_trace_compiler_receipt_str = fmt::format("{}", no_trace_compiler_receipt);

    if (compiler_receipt_str != no_trace_compiler_receipt_str) {
      spdlog::error(
          "Diverging receipt on compiler with and without tracing enabled. With tracing {}. "
          "Without tracing {}.",
          compiler_receipt_str, no_trace_compiler_receipt_str);
      success = false;
    }

    // Compare the snapshot hash.
    if (post_compiler_state_snapshot != post_no_trace_compiler_state_snapshot) {
      spdlog::error(
          "Divergent world state post-execution on compiler with and without tracing enabled. "
          "With tracing {}. Without tracing {}.",
          HashToHexString(post_compiler_state_snapshot),
          HashToHexString(post_no_trace_compiler_state_snapshot));
      success = false;
    }

    return success;
  }

private:
  struct InterpreterTraceResult {
    struct TracedEVMOp {
      TracedEVMOp(const PreOpTrace& pre_op_trace) {
        program_counter = pre_op_trace.program_counter;
        next_opcode = pre_op_trace.next_opcode;
        gas_remaining = pre_op_trace.gas_remaining;

        auto op_info = OpCodeInfo::Get(pre_op_trace.next_opcode);
        auto it = pre_op_trace.stack.rbegin();
        for (std::size_t i = 0; i < op_info.num_elements_popped && it != pre_op_trace.stack.rend();
             i++) {
          op_inputs.emplace_back(*it);
          ++it;
        }
      }

      std::uint64_t program_counter;
      EVMOpCode next_opcode;
      std::uint64_t gas_remaining;
      std::vector<EvmExecutionEnvironment::StackEntry> op_inputs;
      Optional<EvmExecutionEnvironment::StackEntry> op_output;
    };
    struct TracedCallFrameRequest {
      TracedCallFrameRequest(const ExecutionResourceManager& resource_manager,
                             const EvmCallFrameRequest& request) {
        gas_remaining = resource_manager.GetGasRemaining();

        type = request.GetType();
        origin = request.GetOrigin();
        caller = request.GetCaller();
        call_data.insert(call_data.begin(), request.GetCallData().begin(),
                         request.GetCallData().end());
        value = request.GetValue();
        read_only_state = request.GetReadOnlyState();

        if (type != EvmCallFrameRequest::Type::CREATE_CONTRACT) {
          target = request.GetTarget();
          code_account = request.GetAccountUsedForCode();
        } else {
          contract_address_salt = request.GetContractAddressSalt();
        }
      }

      std::uint64_t gas_remaining;

      EvmCallFrameRequest::Type type;
      Address origin;
      Address caller;
      Optional<Address> target;
      std::vector<std::uint8_t> call_data;
      Optional<Address> code_account;
      Optional<uint256> contract_address_salt;
      uint256 value;
      bool read_only_state;
    };

    struct TracedCallFrameResult {
      TracedCallFrameResult(const ExecutionResourceManager& resource_manager,
                            const EvmCallFrameResult& execution_result) {
        gas_remaining = resource_manager.GetGasRemaining();

        status = execution_result.status;
        created_contract_address = execution_result.created_contract_address;
        data.insert(data.begin(), execution_result.data.begin(), execution_result.data.end());
      }

      EvmExecutionStatus status = EvmExecutionStatus::SUCCESS;
      std::vector<std::uint8_t> data;
      Optional<Address> created_contract_address;

      std::uint64_t gas_remaining;
    };

    std::vector<TracedEVMOp> ops;
    std::vector<TracedCallFrameRequest> call_frame_requests;
    std::vector<TracedCallFrameResult> call_frame_results;
  };

  struct InterpreterLoggerTracer : ExecutionTracer {
    virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                              const EvmCallFrameRequest& request) override {
      call_frame_depth++;
      trace_result.call_frame_requests.emplace_back(resource_manager, request);
    }

    virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                               const EvmCallFrameResult& execution_result) override {
      RELEASE_ASSERT(call_frame_depth > 0);
      call_frame_depth--;
      trace_result.call_frame_results.emplace_back(resource_manager, execution_result);
    }

    virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                                 const PreOpTrace& pre_op_trace) override {
      trace_result.ops.emplace_back(pre_op_trace);
    }

    virtual void IntepreterPostOp(EvmExecutionEnvironment& execution_environment,
                                  const PostOpTrace& post_op_trace) override {
      auto& traced_op = trace_result.ops.back();

      // SWAP ops do not output any value.
      if (IsSwap(traced_op.next_opcode)) {
        return;
      }

      // Then check if this op outputs any value.
      OpCodeInfo info = OpCodeInfo::Get(traced_op.next_opcode);
      if (info.num_elements_added > 0 && !post_op_trace.stack.empty()) {
        // This op outputs a value, which must be at the back of the stack. Add this output to our
        // trace.
        traced_op.op_output = post_op_trace.stack.back();
      }
    }

    InterpreterTraceResult CollectTraceResult() {
      return trace_result;
    }

  private:
    InterpreterTraceResult trace_result;
    std::uint64_t call_frame_depth = 0;
  };

  static WorldState::Snapshot DumpWorldStateSnapshot(StorageDatabase& storage_database,
                                                     Hash snapshot_hash) {
    WorldState::Snapshot snapshot;
    bool success = storage_database.GetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), snapshot);
    RELEASE_ASSERT(success);
    LOG_TRACE("WorldState::Snapshot {}", snapshot);

    return snapshot;
  }

  static ice::IceGroup::Snapshot DumpIceGroupSnapshot(StorageDatabase& storage_database,
                                                      Hash snapshot_hash) {
    ice::IceGroup::Snapshot ice_group_snapshot;

    bool success = storage_database.GetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), ice_group_snapshot);
    RELEASE_ASSERT(success);
    LOG_TRACE("IceGroup::Snapshot {}", ice_group_snapshot);
    return ice_group_snapshot;
  }

  struct ThinkpolPrismTracer : ExecutionTracer {
    ThinkpolPrismTracer(InterpreterTraceResult interpreter_trace)
    : interpreter_trace{std::move(interpreter_trace)} {}

    virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                              const EvmCallFrameRequest& request) override {
      if (has_any_error) {
        return;
      }

      std::size_t current_call_frame = num_entered_call_frame++;
      const InterpreterTraceResult::TracedCallFrameRequest& traced_request =
          interpreter_trace.call_frame_requests[current_call_frame];

      if (traced_request.type != request.GetType()) {
        spdlog::error(
            "Compiler provided incrorrect call request type on call frame {}. Got {} expected {}.",
            current_call_frame, request.GetType(), traced_request.type);
        has_any_error = true;
      }

      if (traced_request.caller != request.GetCaller()) {
        spdlog::error(
            "Compiler provided incrorrect call request caller on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, AddressToHexString(request.GetCaller()),
            AddressToHexString(traced_request.caller));
        has_any_error = true;
      }

      if (traced_request.origin != request.GetOrigin()) {
        spdlog::error(
            "Compiler provided incrorrect call request origin on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, AddressToHexString(request.GetOrigin()),
            AddressToHexString(traced_request.origin));
        has_any_error = true;
      }

      if (traced_request.value != request.GetValue()) {
        spdlog::error(
            "Compiler provided incrorrect call request value on call frame {}. Got {} expected {}.",
            current_call_frame, request.GetType(), traced_request.type);
        has_any_error = true;
      }

      if (traced_request.target && (*traced_request.target != request.GetTarget())) {
        spdlog::error(
            "Compiler provided incrorrect call request target on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, AddressToHexString(request.GetTarget()),
            AddressToHexString(*traced_request.target));
        has_any_error = true;
      }

      if (traced_request.code_account &&
          (*traced_request.code_account != request.GetAccountUsedForCode())) {
        spdlog::error(
            "Compiler provided incrorrect call request code account on call frame {}. Got {} "
            "expected {}.",
            current_call_frame, AddressToHexString(request.GetAccountUsedForCode()),
            AddressToHexString(*traced_request.code_account));
        has_any_error = true;
      }

      if (traced_request.contract_address_salt &&
          (*traced_request.contract_address_salt != *request.GetContractAddressSalt())) {
        spdlog::error(
            "Compiler provided incrorrect call request salt on call frame {}. Got {} expected {}.",
            current_call_frame, *request.GetContractAddressSalt(),
            *traced_request.contract_address_salt);
        has_any_error = true;
      }

      if (traced_request.call_data.size() != request.GetCallData().size() ||
          !std::equal(traced_request.call_data.begin(), traced_request.call_data.end(),
                      request.GetCallData().begin())) {
        spdlog::error(
            "Compiler provided incrorrect call request call data on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, ByteSpanToStringView(request.GetCallData()),
            ByteSpanToStringView(traced_request.call_data));
        has_any_error = true;
      }

      if (traced_request.gas_remaining != resource_manager.GetGasRemaining()) {
        spdlog::error(
            "Compiler provided incrorrect pre-call gas remaining on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, resource_manager.GetGasRemaining(), traced_request.gas_remaining);
        has_any_error = true;
      }
    }

    virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                               const EvmCallFrameResult& execution_result) override {
      if (has_any_error) {
        return;
      }

      std::size_t current_call_frame = num_exited_call_frame++;
      const InterpreterTraceResult::TracedCallFrameResult& traced_result =
          interpreter_trace.call_frame_results[current_call_frame];

      if (traced_result.status != execution_result.status) {
        spdlog::error(
            "Compiler provided incrorrect call result status on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, execution_result.status, traced_result.status);
        has_any_error = true;
      }

      if (traced_result.data.size() != execution_result.data.size() ||
          !std::equal(traced_result.data.begin(), traced_result.data.end(),
                      execution_result.data.begin())) {
        spdlog::error(
            "Compiler provided incrorrect call result data on call frame {}. Got {} expected "
            "{}.",
            current_call_frame, BytesToHex(execution_result.data), BytesToHex(traced_result.data));
        has_any_error = true;
      }

      if (traced_result.created_contract_address &&
          *traced_result.created_contract_address != *execution_result.created_contract_address) {
        spdlog::error(
            "Compiler provided incrorrect call result created contract address on call frame {}. "
            "Got {} expected "
            "{}.",
            current_call_frame, AddressToHexString(*execution_result.created_contract_address),
            AddressToHexString(*traced_result.created_contract_address));
        has_any_error = true;
      }

      if (traced_result.gas_remaining != resource_manager.GetGasRemaining()) {
        spdlog::error(
            "Compiler provided incrorrect post-call gas remaining on call frame {}. Got {} "
            "expected "
            "{}.",
            current_call_frame, resource_manager.GetGasRemaining(), traced_result.gas_remaining);
        has_any_error = true;
      }
    }

    virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                                 const PreOpTrace& pre_op_trace) override {
      LOG_TRACE("Interpreter executing PreOp call {} {}", pre_op_trace.program_counter,
                pre_op_trace.next_opcode);

      Optional<const InterpreterTraceResult::TracedEVMOp&> expected_op =
          GetMatchingTraceOp(pre_op_trace.program_counter, pre_op_trace.next_opcode);

      if (!expected_op) {
        // An error has occured in matching the compiler op with the tracer.
        spdlog::error("An error has occured in matching the interpreter op with the tracer.");
        has_any_error = true;

        return;
      }
      in_flight_ops.emplace_back(&(*expected_op));
    }

    virtual void IntepreterPostOp(EvmExecutionEnvironment& execution_environment,
                                  const PostOpTrace& pre_op_trace) override {
      if (has_any_error) {
        return;
      }

      if (in_flight_ops.empty()) {
        spdlog::error("Interpreter ran a post op trace when no op is in flight.");
        has_any_error = true;
        return;
      }

      in_flight_ops.pop_back();
    }

    virtual void PrismPreOp(EvmExecutionEnvironment& execution_environment,
                            const PreOpTraceInput& pre_op_trace) override {
      if (has_any_error) {
        return;
      }

      LOG_TRACE("Prism Executing op {}: {}", pre_op_trace.program_counter,
                pre_op_trace.next_opcode);
      for (std::size_t i = 0; i < OpCodeInfo::Get(pre_op_trace.next_opcode).num_elements_popped;
           i++) {
        LOG_TRACE("Input {}", *pre_op_trace.op_inputs[i]);
      }

      Optional<const InterpreterTraceResult::TracedEVMOp&> expected_op =
          GetMatchingTraceOp(pre_op_trace.program_counter, pre_op_trace.next_opcode);

      if (!expected_op) {
        // An error has occured in matching the compiler op with the tracer.
        spdlog::error("An error has occured in matching the compiler op with the tracer.");
        has_any_error = true;
        return;
      }

      in_flight_ops.emplace_back(&(*expected_op));

      // Check that it is the correct operation.
      if (expected_op->next_opcode != pre_op_trace.next_opcode) {
        spdlog::error("Expected op {}. Got {}.", expected_op->next_opcode,
                      pre_op_trace.next_opcode);
        has_any_error = true;
      }

      if (IsJumpOp(pre_op_trace.next_opcode)) {
        // If this was a jumping op, we may see a discontinuation in program counter. Remmeber this
        // next time we need to match the trace op.
        pc_may_have_jumped = true;
      }

      // Maybe check that the gas remaining is what we expect.
      if (OpRequiresLatestGas(pre_op_trace.next_opcode)) {
        LOG_TRACE("Reached gas sensitive op {}.", pre_op_trace.next_opcode);
        if (pre_op_trace.gas_remaining != expected_op->gas_remaining) {
          spdlog::error(
              "Compiler provided incorrect gas remaining on op {} pc {}. Got {} expected {}.",
              pre_op_trace.next_opcode, pre_op_trace.program_counter, pre_op_trace.gas_remaining,
              expected_op->gas_remaining);
          has_any_error = true;
        }
      }

      OpCodeInfo info = OpCodeInfo::Get(pre_op_trace.next_opcode);

      // Then check if they are the correct values.
      for (std::size_t i = 0; i < info.num_elements_popped && i < expected_op->op_inputs.size();
           i++) {
        // The expected input is taken from the top of the stack in the trace data.
        uint256 expected_value =
            execution_environment.StaticallyResolveStackEntry(expected_op->op_inputs[i]);
        uint256 executor_value =
            execution_environment.StaticallyResolveStackEntry(*pre_op_trace.op_inputs[i]);

        if (executor_value != expected_value) {
          spdlog::error(
              "Compiler provided incorrect input for op {} position {}. Got {} expected {}.",
              pre_op_trace.next_opcode, i, executor_value, expected_value);
          has_any_error = true;
        }
      }
    }

    virtual void PrismPostOp(EvmExecutionEnvironment& execution_environment,
                             const PostOpTraceOutput& post_op_trace) override {
      if (has_any_error) {
        return;
      }
      if (in_flight_ops.empty()) {
        spdlog::error("Compiler ran a post op trace when no op is in flight.");
        has_any_error = true;
        return;
      }

      const InterpreterTraceResult::TracedEVMOp& expected_op = *in_flight_ops.back();

      if (expected_op.op_output) {
        if (post_op_trace.op_output != nullptr) {
          LOG_TRACE("Output {}", *post_op_trace.op_output);
        }
        uint256 expected_value =
            execution_environment.StaticallyResolveStackEntry(*expected_op.op_output);
        uint256 executor_value =
            execution_environment.StaticallyResolveStackEntry(*post_op_trace.op_output);

        if (executor_value != expected_value) {
          spdlog::error("Compiler produced incorrect output for op {}. Got {} expected {}.",
                        expected_op.next_opcode, executor_value, expected_value);
          has_any_error = true;
        }
      }

      in_flight_ops.pop_back();
    }

    Optional<const InterpreterTraceResult::TracedEVMOp&>
    GetMatchingTraceOp(const ProgramCounter& pc, const EVMOpCode& op) {
      while (true) {
        if (current_op_index >= interpreter_trace.ops.size()) {
          spdlog::error("Unexpected operation {} past end of trace.", op);
          has_any_error = true;
          return std::nullopt;
        }

        const InterpreterTraceResult::TracedEVMOp& candidate_op =
            interpreter_trace.ops[current_op_index];
        current_op_index++;

        if (candidate_op.program_counter == pc) {
          // This is definitely a matching op.
          if (candidate_op.next_opcode != op) {
            continue;
          }
          pc_may_have_jumped = false;
          return candidate_op;
        } else if (candidate_op.program_counter < pc) {
          // Our PC is falling behind the compiler, meaning some ops have been inlined. Check the
          // next op trace.
          continue;
        } else {
          // Our PC is ahead of the compiler.
          if (pc_may_have_jumped) {
            // Since we may have jumped due to the previous op, it's possible for the pc to become
            // discontinued here. Tolerate this difference once and check the next op trace.
            pc_may_have_jumped = false;
            continue;
          }
          // This is an error, as it means the compiler and tracer took different jumps, or the
          // compiler a JUMP/JUMPI without notifying the tracer.
          spdlog::error("Compiler diverged in program counter. Compiler at {} while trace at {}.",
                        pc, candidate_op.program_counter);
        }
      }
    }

    bool HasAnyError() const {
      return has_any_error;
    }

  private:
    std::uint64_t current_op_index = 0;
    bool pc_may_have_jumped = false;
    bool has_any_error = false;

    InterpreterTraceResult interpreter_trace;
    std::vector<const InterpreterTraceResult::TracedEVMOp*> in_flight_ops;
    std::uint64_t num_entered_call_frame = 0;
    std::uint64_t num_exited_call_frame = 0;
  };
};

}  // namespace somnia
