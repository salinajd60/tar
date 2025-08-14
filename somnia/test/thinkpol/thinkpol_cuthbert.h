#pragma once

#include "somnia/api/tracing/api_gas_correction_tracer.h"
#include "somnia/cuthbert/cuthbert.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/execution_state.h"
#include "somnia/test/thinkpol/thinkpol.h"

namespace somnia {

struct CuthbertThinkpolHarness : ThinkpolHarness {
  CuthbertThinkpolHarness(const std::string& test_json_file) : ThinkpolHarness{test_json_file} {}

  bool RunTest() {
    if (kTestingWithEthereumGasModel) {
      spdlog::fatal(
          "CuthbertThinkpolHarness can only be ran with kTestingWithEthereumGasModel set to false. "
          "Please build or run without `--config thinkpol`.");
    }

    // Create the world state.
    LoadWorldState();

    // And the transaction executor.
    TransactionExecutor transaction_executor{chain_parameters, *world_state, true, false};

    // And execute the transaction in order to generate the pre-state.
    WorldStateRecording recording;
    TransactionReceipt transaction_receipt;
    {
      DebugPrintExecutionTracer debug_tracer;
      TransactionExecutor::ExecutionParameters execution_parameters;
      execution_parameters.should_simulate = true;
      execution_parameters.output_recording = recording;
      if (spdlog::get_level() <= spdlog::level::debug) {
        execution_parameters.transaction_tracer = debug_tracer;
      }
      transaction_executor.ExecuteTransaction(transaction, transaction_receipt,
                                              execution_parameters);
      spdlog::info("Executed with {}", transaction_receipt);
    }

    if (transaction_receipt.status == TransactionStatus::ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST) {
      // Simulated transactions create the sender account if it is missing, so they will never emit
      // a `ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST`. This means that if the above non-simulated
      // transaction emits this result, the below simulated transaction will not get the same
      // receipt, failing the test. These transactions would not be recorded either way, so we skip.
      spdlog::info("Ignoring transaction due to non-simulated status {}",
                   transaction_receipt.status);
      return true;
    }

    // Then we replay through cuthbert.
    cuthbert::Cuthbert cuthbert{chain_parameters, GetStaticResources().storage_database,
                                *world_state, false};
    RELEASE_ASSERT(cuthbert.StartExecutingBlock(block, false));
    bool success =
        cuthbert.ExecuteTransaction(ZeroHash(), transaction, transaction_receipt, recording, false);
    if (success) {
      spdlog::info("Thinkpol test {} succeeded.", test_file_path);
    } else {
      spdlog::error("Thinkpol test {} failed.", test_file_path);
    }
    return success;
  }
};

}  // namespace somnia
