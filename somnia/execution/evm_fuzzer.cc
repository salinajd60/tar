#include "fuzztest/fuzztest.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/test/common.h"
#include <gtest/gtest.h>

using namespace somnia;

struct FuzzerHostInterface : EvmHostInterface {
  virtual EvmCallFrameResult HostInterfaceCall(const EvmCallFrameRequest& request,
                                               ExecutionResourceManager&) override {
    // Fail the call frame with the input data as the returned data. We have to copy the data out so
    // that it does not overlap with caller memory.
    static thread_local std::vector<std::uint8_t> returned_data;
    returned_data.assign(request.GetCallData().begin(), request.GetCallData().end());
    return EvmCallFrameResult::ExecutionRevertedWithData(returned_data);
  }
  virtual void AppendTransactionLog(struct EvmExecutionEnvironment&, ByteSpanConst,
                                    const Span<const Hash>) override {}
  virtual void QueueContractDestructAtEndOfTransaction(const Address&) override {}
};

struct EvmFuzzer {
  ChainParameters chain_parameters;
  VersionedProtocolParameters versioned_parameters;
  StorageDatabase storage_database{NewTestWorkDir("fuzzer"), {}};
  FuzzerHostInterface host_interface;
  EvmExecutionEnvironment execution_environment{chain_parameters, host_interface};
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  TransientStorage transient_storage;
  EvmInterpreter interpreter;
  Address test_account_address{AddressFromInt(1)};

  EvmFuzzer() {
    // Create the singleton state.
    SingletonKey singleton_key;
    world_state_modifier.singleton_state.CreateValue(singleton_key).value();

    // Make our test account into a contract account, to support the SELFDESTRUCT op.
    ExecutionAccountHandleView test_account =
        EXPECT(world_state_modifier.GetOrCreateAccountHandleView(test_account_address));
    test_account->SetAsContractAccount();
    test_account->contract_key = world_state.cabinet.AddContract({});

    // Set a current block, to support the BLOCKHASH op.
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    world_state.chain_state.SetBlock(consensus_block,
                                     VersionedProtocolParameters{}.base_execution_gas_price);
  }

  void RunEVM(const std::vector<std::uint8_t>& call_data, const std::vector<std::uint8_t>& code) {
    // Create the request.
    EvmCallFrameRequest request = EvmCallFrameRequest::CallRequest(
        test_account_address, test_account_address, test_account_address, call_data, 123, false);

    // Create the resource manager with a large gas limit, but small enough to run in a reasonable
    // time in debug mode.
    ExecutionResourceManager resource_manager{10'000'000ull, versioned_parameters};

    // Create the staged contract handle.
    ExecutionStagedContractHandle contract_handle{code};

    // Setup the executor.
    execution_environment.SetupExecution(world_state_modifier, transient_storage,
                                         request.GetTarget(), 0, request, resource_manager,
                                         contract_handle, std::nullopt);

    // Run the interpreter.
    interpreter.Execute(execution_environment, contract_handle);
  }
};

FUZZ_TEST_F(EvmFuzzer, RunEVM);
