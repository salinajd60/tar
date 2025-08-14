#pragma once

#include "somnia/execution/evm_execution_environment.h"
#include "somnia/lib/ops.h"
#include <cstdint>

namespace somnia {

// A pre-op trace that takes the EVM stack just before op execution.
struct PreOpTrace {
  std::uint64_t program_counter{};
  EVMOpCode next_opcode{};
  std::uint64_t gas_remaining{};
  std::uint64_t current_static_gas{};
  Span<const EvmExecutionEnvironment::StackEntry> stack;
};

// A pre-op trace that takes the stack entry input values to the executing op.
struct PreOpTraceInput {
  // The maximum number of inputs a single EVM op can pop off the stack is 7 (not counting SWAPs and
  // DUPs).
  static constexpr std::size_t kMaxNumOpInputs = 7;

  std::uint64_t program_counter{};
  EVMOpCode next_opcode{};
  std::uint64_t gas_remaining{};
  std::array<const EvmExecutionEnvironment::StackEntry*, kMaxNumOpInputs> op_inputs;
};

// A post-op trace that takes the EVM stack right after op execution.
struct PostOpTrace {
  std::uint64_t gas_remaining{};
  std::uint64_t current_static_gas{};
  Span<const EvmExecutionEnvironment::StackEntry> stack;
  Optional<EvmCallFrameResult> result;
};

// A post-op trace that takes the stack entry output value of the executing op (if any).
struct PostOpTraceOutput {
  std::uint64_t gas_remaining{};
  const EvmExecutionEnvironment::StackEntry* op_output;
  Optional<EvmCallFrameResult> result;
};

struct ExecutionTracer {
  virtual ~ExecutionTracer() = default;
  virtual void PreTransaction(const TransactionView& transaction,
                              const WorldStateModifier& world_state) {}
  virtual void PostTransaction(const TransactionReceipt& receipt, WorldStateModifier& world_state) {
  }
  virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                            const EvmCallFrameRequest& request) {}
  virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                             const EvmCallFrameResult& execution_result) {}
  virtual void LogAdded(const EvmTransactionLog& log) {}
  virtual void StorageSlotAccessed(const Address& address, const uint256& key,
                                   const uint256& value_before_access) {}

  // Stack-based op tracers.
  virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                               const PreOpTrace& pre_op_trace) {}
  virtual void IntepreterPostOp(EvmExecutionEnvironment& execution_environment,
                                const PostOpTrace& post_op_trace) {}

  // Value-based op tracers.
  virtual void PrismPreOp(EvmExecutionEnvironment& execution_environment,
                          const PreOpTraceInput& pre_op_trace) {};
  virtual void PrismPostOp(EvmExecutionEnvironment& execution_environment,
                           const PostOpTraceOutput& post_op_trace) {};

  static bool IsOutOfGas(std::uint64_t gas_remaining, std::uint64_t current_static_gas) {
    return gas_remaining < current_static_gas;
  }

  static std::uint64_t CalculateGasRemaining(std::uint64_t gas_remaining,
                                             std::uint64_t current_static_gas) {
    // Somnia execution only applies the "static gas" at basic block boundaries or a few other
    // operations. This means the gas remaining will appear to not change until one big chunk, which
    // is different to Ethereum.
    //
    // We therefore include the current static gas in the gas remaining value for the purposes of op
    // tracing, as this actually says how much each op consumes.
    if (gas_remaining < current_static_gas) {
      // Somnia allows the static gas to go beyond the gas remaining, so we have to check for this
      // here and pretend the op never happened from a gas perspective.
      return 0;
    } else {
      return gas_remaining - current_static_gas;
    }
  }

  // A struct that can be used with fmt methods for printing ops.
  struct FormattedOp {
    const EvmExecutionEnvironment& execution_environment;
    const std::uint64_t program_counter;
    const EVMOpCode opcode;
    const Span<const EvmExecutionEnvironment::StackEntry> stack;

    template <typename Output>
    auto FormatTo(Output output) const {
      OpCodeInfo opinfo = OpCodeInfo::Get(opcode);

      std::string args_string;
      if (IsPush(opcode)) {
        std::size_t num_pushed = PushIndex(opcode);
        auto code = *execution_environment.GetCodeBeingExecuted();

        if (program_counter + num_pushed < code.size()) {
          std::array<std::uint8_t, 32> value_bytes{};
          std::copy(code.begin() + program_counter + 1,
                    code.begin() + program_counter + 1 + num_pushed,
                    value_bytes.end() - num_pushed);

          uint256 value = Uint256FromHash(value_bytes);
          args_string = fmt::format("#{}", value.ToShortHexString());
        } else {
          args_string = "error";
        }
      } else {
        if (opinfo.num_elements_popped <= stack.size()) {
          for (int i = 0; i < opinfo.num_elements_popped; i++) {
            if (i != 0) {
              args_string += ", ";
            }
            EvmExecutionEnvironment::StackEntry arg_stack_entry = stack[stack.size() - 1 - i];
            uint256 arg = execution_environment.StaticallyResolveStackEntry(arg_stack_entry);
            args_string += arg.ToShortHexString();
          }
        } else {
          args_string = "error";
        }
      }

      return fmt::format_to(output, "{}({})", opcode, args_string);
    }
  };
};

struct DebugPrintExecutionTracer : ExecutionTracer {
  virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                            const EvmCallFrameRequest& request) override;
  virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                             const EvmCallFrameResult& execution_result) override;
  virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                               const PreOpTrace& pre_op_trace) override;
  bool HasAnyError() const;

  std::uint64_t op_index = 0;
  std::uint64_t call_frame_depth = 0;
  bool has_any_error = false;
};

}  // namespace somnia
