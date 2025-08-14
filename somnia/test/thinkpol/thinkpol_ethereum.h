#pragma once

#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/common.h"
#include "somnia/lib/json_encoding.h"  // IWYU pragma: keep
#include "somnia/lib/logging.h"
#include "somnia/test/thinkpol/json_test_file.h"
#include "somnia/test/thinkpol/thinkpol.h"

namespace somnia {

// The `EthereumThinkpolHarness` runs the transactions in `kTestingWithEthereumGasModel` mode, using
// Ethereum's gas model. It is therefore able to assert on the exact traces and
struct EthereumThinkpolHarness : ThinkpolHarness {
  EthereumThinkpolHarness(const std::string& test_json_file) : ThinkpolHarness{test_json_file} {}

  bool RunTest() {
    if (!kTestingWithEthereumGasModel) {
      spdlog::fatal(
          "EthereumThinkpolHarness can only be ran with kTestingWithEthereumGasModel set to true. "
          "Please build or run with `--config thinkpol`.");
    }

    // Setup chain parameters to match Ethereum.
    chain_parameters.protocol_parameters.chain_id = 1;
    chain_parameters.protocol_parameters.allow_pre_eip_155_transactions = true;
    chain_parameters.local_parameters.prism_parameters.enable_compiler = false;
    chain_parameters.protocol_parameters.maximum_execution_gas_per_consensus_block =
        test_file.block.gasLimit;
    if (test_file.transaction.gasPrice) {
      chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price =
          *test_file.transaction.gasPrice;
    } else {
      // Set the Ethereum gas price as the "effectiveGasPrice" from Geth's
      // state_transition.go:TransactionToMessage.
      RELEASE_ASSERT(test_file.transaction.maxFeePerGas);
      RELEASE_ASSERT(test_file.transaction.maxPriorityFeePerGas);
      uint256 gas_price =
          test_file.transaction.maxPriorityFeePerGas->value + test_file.block.baseFeePerGas;
      if (gas_price > test_file.transaction.maxFeePerGas->value) {
        gas_price = *test_file.transaction.maxFeePerGas;
      }
      chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price = gas_price;
    }
    chain_parameters.protocol_parameters.ForEachVersionedParameters(
        [&](VersionedProtocolParameters& versioned_parameters) {
          versioned_parameters.base_execution_gas_price =
              chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price;
          HardForkBlockParameters::ApplyEthereumGasParameters(versioned_parameters);
        });
    chain_parameters.protocol_parameters.maximum_contract_bytecode_size = 24576;
    chain_parameters.protocol_parameters.maximum_contract_initcode_size = 49152;
    chain_parameters.protocol_parameters.ForEachVersionedParameters(
        [](VersionedProtocolParameters& versioned_parameters) {
          versioned_parameters.additional_self_balance_execution_gas = 0;
        });
    chain_parameters.protocol_parameters.ethereum_compatibility_parameters.base_fee =
        test_file.block.baseFeePerGas;
    chain_parameters.protocol_parameters.ethereum_compatibility_parameters.SetBlobBaseFee(
        test_file.block.excessBlobGas.value_or(0));
    if (test_file.transaction.maxFeePerGas) {
      chain_parameters.protocol_parameters.ethereum_compatibility_parameters.max_fee_per_gas =
          *test_file.transaction.maxFeePerGas;
    } else {
      chain_parameters.protocol_parameters.ethereum_compatibility_parameters.max_fee_per_gas =
          chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price;
    }
    if (test_file.transaction.maxPriorityFeePerGas) {
      chain_parameters.protocol_parameters.ethereum_compatibility_parameters
          .max_priority_fee_per_gas = *test_file.transaction.maxPriorityFeePerGas;
    }
    if (chain_parameters.protocol_parameters.ethereum_compatibility_parameters.max_fee_per_gas <
        chain_parameters.protocol_parameters.ethereum_compatibility_parameters.base_fee) {
      spdlog::info(
          "Transaction has a max fee per gas {} which is lower than the base fee {}. This is "
          "considered an invalid Ethereum transaction. Skipping.",
          chain_parameters.protocol_parameters.ethereum_compatibility_parameters.max_fee_per_gas,
          chain_parameters.protocol_parameters.ethereum_compatibility_parameters.base_fee);
      return true;
    }
    if (test_file.transaction.maxFeePerGas && test_file.transaction.maxPriorityFeePerGas &&
        test_file.transaction.maxFeePerGas->value <
            test_file.transaction.maxPriorityFeePerGas->value) {
      spdlog::info(
          "Transaction has a maxFeePerGas {} which is lower than the maxPriorityFeePerGas {}. This "
          "is considered an invalid Ethereum transaction. Skipping.",
          test_file.transaction.maxFeePerGas->value,
          test_file.transaction.maxPriorityFeePerGas->value);
      return true;
    }
    if (chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price >
        kMaxPossibleGasPrice) {
      spdlog::info(
          "Transaction specified a gas price of {} which is above the maximum of {}. Skipping.",
          chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price,
          kMaxPossibleGasPrice);
      return true;
    }

    // Check that the tested transaction is appropriate for Somnia.
    if (test_file.transaction.blobVersionedHashes) {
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

    // Create the tracer.
    ThinkpolExecutionTracer interpreter_tracer{test_file};

    // Prepare the execution parameters.
    TransactionExecutor::ExecutionParameters execution_parameters;
    if (test_file.executionMode == "standard") {
      // The default constructed execution parameters is standard, so do nothing here.
    } else if (test_file.executionMode == "simulated") {
      // Set up the parameters as if we were simulating the transaction (e.g. via an eth_call or
      // debug_traceCall).
      execution_parameters.should_simulate = true;
      execution_parameters.privileged_execution = true;
    } else {
      spdlog::fatal("Invalid execution mode: '{}'", test_file.executionMode);
    }
    execution_parameters.transaction_tracer = interpreter_tracer;
    execution_parameters.access_list = access_list;

    // Execute the transaction. We execute this in a dedicated background thread, so that we can set
    // the stack size to `kExecutionThreadStackSize`, which is required for some tests. This matches
    // the stack size that the backend launches the execution thread with so it is a representative
    // test environment.
    TransactionReceipt receipt;
    {
      BackgroundThread execution_thread{
          "execution",
          [&, execution_parameters = std::move(execution_parameters)](IsRunningFlag&) {
            TransactionExecutor transaction_executor{chain_parameters, *world_state, false, false};
            transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
            spdlog::info("Transaction executed: {}", receipt);
          },
          kExecutionThreadStackSize};
    }

    // Check the gas usage iff this was a valid transaction that reached execution. The geth traces
    // output a full consumed gas when the transaction itself was invalid and would have never
    // reached execution. This differs to Somnia who outputs zero consumed gas when it was an
    // invalid transaction (as the transaction is skipped).
    bool has_any_error = false;
    if ((receipt.status == TransactionStatus::SUCCESS ||
         receipt.status == TransactionStatus::ERROR_REVERTED) &&
        receipt.execution_gas_consumed != test_file.gasUsed.value) {
      spdlog::error("Expected total gas {}. Got {}. Delta {}.", test_file.gasUsed.value,
                    receipt.execution_gas_consumed,
                    static_cast<std::int64_t>(test_file.gasUsed.value) -
                        static_cast<std::int64_t>(receipt.execution_gas_consumed));
      has_any_error = true;
    }

    // Check the interpreter tracer.
    if (interpreter_tracer.HasAnyError()) {
      has_any_error = true;
    }

    if (!has_any_error) {
      spdlog::info("Thinkpol test {} succeeded.", test_file_path);
      return true;
    } else {
      spdlog::error("Thinkpol test {} failed.", test_file_path);
      return false;
    }
  }

private:
  struct ThinkpolExecutionTracer : DebugPrintExecutionTracer {
    ThinkpolExecutionTracer(const JSONTestFile& test_file) : test_file{test_file} {}

    void PrintTrace(EvmExecutionEnvironment& execution_environment, std::size_t error_next_op_index,
                    const PreOpTrace& error_pre_op_trace) {
      if (has_any_error) {
        // We have already logged an error. Don't log any more.
        return;
      }

      spdlog::info("Expected:");
      for (std::int64_t op_index = static_cast<std::int64_t>(error_next_op_index) - 10;
           op_index <= static_cast<std::int64_t>(error_next_op_index); op_index++) {
        if (op_index < 0) {
          continue;
        }

        // Print the prefix.
        std::string line = "";
        if (op_index == error_next_op_index) {
          line += "\tnext -> ";
        } else {
          line += "\t        ";
        }

        // Print the op details. We only need to print the expected op as we know up until the error
        // that everything matched.
        const JSONTestFile::TraceOp& op = (*test_file.trace)[op_index];
        line += fmt::format("{} (gas rem {}) (pc {}) (stack {})", op.op, op.gas, op.pc,
                            op.stack.size());
        if (op.error) {
          line += fmt::format(" (error {})", *op.error);
        }
        spdlog::info("{}", line);

        // Print the stack.
        for (std::size_t i = 0; i < 8 && i < op.stack.size(); i++) {
          spdlog::info("\t\t{}: {}", i, op.stack[op.stack.size() - 1 - i].value);
        }
        spdlog::info("");
      }

      // Then print what we got instead.
      spdlog::info("Got:");
      spdlog::info("\t        {} (gas rem {}) (pc {}) (stack {})", error_pre_op_trace.next_opcode,
                   error_pre_op_trace.gas_remaining, error_pre_op_trace.program_counter,
                   error_pre_op_trace.stack.size());
      for (std::size_t i = 0; i < 8 && i < error_pre_op_trace.stack.size(); i++) {
        const auto& stack_entry = error_pre_op_trace.stack[error_pre_op_trace.stack.size() - 1 - i];
        uint256 actual_value = execution_environment.StaticallyResolveStackEntry(stack_entry);
        spdlog::info("\t\t{}: {}", i, actual_value);
      }
      spdlog::info("");
    }

    virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                                 const PreOpTrace& pre_op_trace) override {
      if (!test_file.trace) {
        // This test file does not have a trace.
        return;
      }

      if (has_any_error) {
        // We have already logged an error. Don't log any more.
        return;
      }

      // Load the expected op.
      if (next_op_index >= test_file.trace->size()) {
        spdlog::error("Unexpected operation {} past end of trace.", pre_op_trace.next_opcode);
        has_any_error = true;
        return;
      }
      const JSONTestFile::TraceOp& expected_op = (*test_file.trace)[next_op_index];

      // Check that it is the correct operation.
      if (expected_op.op != fmt::format("{}", pre_op_trace.next_opcode)) {
        // Geth traces may generate ops which we do not currently support (e.g. EOF), so we see if
        // the expected op name is an OP that we have locally.
        std::optional<EVMOpCode> expected_op_code =
            magic_enum::enum_cast<EVMOpCode>(expected_op.op);
        if (expected_op_code) {
          PrintTrace(execution_environment, next_op_index, pre_op_trace);
          spdlog::error("Expected op {}. Got {}.", expected_op.op, pre_op_trace.next_opcode);
          has_any_error = true;
        } else {
          spdlog::info("Ignoring trace op which we do not have locally: {}", expected_op.op);
        }
      }

      // Check that program counter is what we expect.
      if (expected_op.pc != pre_op_trace.program_counter) {
        PrintTrace(execution_environment, next_op_index, pre_op_trace);
        spdlog::error("Expected program counter {}. Got {}. Op {}.", expected_op.pc,
                      pre_op_trace.program_counter, pre_op_trace.next_opcode);
        has_any_error = true;
      }

      // Check that the gas remaining is what we expect.
      if (expected_op.gas != pre_op_trace.gas_remaining) {
        PrintTrace(execution_environment, next_op_index, pre_op_trace);
        spdlog::error("Expected gas remaining {}. Got {}. Delta {}. Op {}.", expected_op.gas,
                      pre_op_trace.gas_remaining,
                      static_cast<std::int64_t>(expected_op.gas) -
                          static_cast<std::int64_t>(pre_op_trace.gas_remaining),
                      pre_op_trace.next_opcode);
        has_any_error = true;
      }

      // Check that the stack height is what we expect.
      if (expected_op.stack.size() != pre_op_trace.stack.size()) {
        PrintTrace(execution_environment, next_op_index, pre_op_trace);
        spdlog::error("Expected stack height {}. Got {}. Op {} (gas remaining {})",
                      expected_op.stack.size(), pre_op_trace.stack.size(), pre_op_trace.next_opcode,
                      pre_op_trace.gas_remaining);
        has_any_error = true;
      } else {
        // The stack heights match. Check the contents.
        for (std::size_t i = 0; i < expected_op.stack.size(); i++) {
          uint256 expected_value = expected_op.stack[i];
          const auto& stack_entry = pre_op_trace.stack[i];
          uint256 actual_value = execution_environment.StaticallyResolveStackEntry(stack_entry);

          if (actual_value != expected_value) {
            PrintTrace(execution_environment, next_op_index, pre_op_trace);
            spdlog::error("Expected stack value {}. Got {}. Op {} (gas remaining {})",
                          expected_value, actual_value, pre_op_trace.next_opcode,
                          pre_op_trace.gas_remaining);
            has_any_error = true;
          }
        }
      }

      // Move to the next operation.
      next_op_index++;
    }

    virtual void PostTransaction(const TransactionReceipt& receipt,
                                 WorldStateModifier& world_state_modifier) override {
      // Check the post-state.
      if (!test_file.CheckPostState(world_state_modifier)) {
        has_any_error = true;
      }
    }

  private:
    const JSONTestFile& test_file;
    std::uint64_t next_op_index = 0;
    bool has_any_error = false;
  };
};

}  // namespace somnia
