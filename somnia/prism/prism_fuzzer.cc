#include "somnia/contracts/contract_loader.h"
#include "somnia/execution/evm_common.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_interpreter.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/parameters.h"
#include "somnia/prism/prism_compiler.h"
#include "somnia/prism/prism_program_storage.h"
#include "somnia/prism/program_loader.h"
#include "somnia/state/execution_state.h"
#include "somnia/test/common.h"

#include "fuzztest/fuzztest.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::prism;

// Stub out calls to host.
struct FuzzerHostInterface : EvmHostInterface {
  virtual EvmCallFrameResult HostInterfaceCall(const EvmCallFrameRequest&,
                                               ExecutionResourceManager&) override {
    // Do nothing and report execution reverted.
    return EvmCallFrameResult::ExecutionRevertedWithData(ByteSpanConst{});
  }
  virtual void AppendTransactionLog(struct EvmExecutionEnvironment&, ByteSpanConst,
                                    const Span<const Hash>) override {}
  virtual void QueueContractDestructAtEndOfTransaction(const Address&) override {}
};

// Shared state we re-use every run.
struct CommonContext {
  static CommonContext& Get() {
    static CommonContext common_context;
    return common_context;
  }

  CommonContext() {
    // "info" kicks out so much spam you can't even Ctrl-C
    spdlog::set_level(spdlog::level::warn);

    SingletonKey singleton_key;
    world_state.singleton_state.CreateValue(singleton_key).value();

    // Set a current block, to support the BLOCKHASH op.
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    world_state.chain_state.SetBlock(consensus_block,
                                     VersionedProtocolParameters{}.base_execution_gas_price);

    // Create a test account.
    uint256 balance = Somi(1);
    ExecutionAccountHandleView account = *world_state.CreateAccount(test_account_address);
    TestBalanceManager::SetBalance(*account, balance);

    // Now back this all up so we can re-use it.
    pre_execution_snapshot = world_state.TakeSnapshot(storage_database);
  }

  void ResetState() {
    world_state.LoadSnapshot(storage_database, pre_execution_snapshot);
  }

  Address test_account_address{AddressFromInt(1)};
  ChainParameters chain_parameters;
  WorldState world_state{chain_parameters};
  StorageDatabase storage_database{NewTestWorkDir("prism"), {}};
  Hash pre_execution_snapshot;
};

ExecutionResourceManager BuildResourceManager() {
  ProtocolParameters& protocol_parameters =
      CommonContext::Get().chain_parameters.protocol_parameters;
  return ExecutionResourceManager{protocol_parameters.maximum_execution_gas_per_consensus_block,
                                  protocol_parameters.GetLatestVersionedParameters()};
}

EvmCallFrameRequest BuildRequest(std::vector<std::uint8_t>& storage) {
  // Imagine that our nonsense contract has an arity-0 function, and encode a call to it.
  SolidityABIEncoding::EncodeFunctionSignature(storage, 0);

  // Create the request.
  Address& address = CommonContext::Get().test_account_address;
  return EvmCallFrameRequest::CallRequest(address, address, address, storage, 0, false);
}

EvmCallFrameResult ExecuteNatively(ExecutionStagedContractHandle& contract_handle,
                                   prism::NativeLoadedProgram& loaded_program) {
  CommonContext& common_context = CommonContext::Get();

  FuzzerHostInterface host_interface;
  EvmExecutionEnvironment executor{common_context.chain_parameters, host_interface};

  WorldStateSimulator world_state_simulator{common_context.world_state};
  world_state_simulator.Start(false);
  WorldStateModifier staged_modifier{world_state_simulator};
  TransientStorage transient_storage;
  std::vector<std::uint8_t> request_storage;
  EvmCallFrameRequest request = BuildRequest(request_storage);
  ExecutionResourceManager resource_manager = BuildResourceManager();

  executor.SetupExecution(staged_modifier, transient_storage, request.GetTarget(), 0, request,
                          resource_manager, contract_handle);

  prism::LoadedProgramParameters loaded_program_parameters;
  return loaded_program.RunProgram(executor, loaded_program_parameters);
}

EvmCallFrameResult ExecuteInterpreted(ExecutionStagedContractHandle& contract_handle) {
  CommonContext& common_context = CommonContext::Get();

  FuzzerHostInterface host_interface;
  EvmExecutionEnvironment executor{common_context.chain_parameters, host_interface};

  WorldStateSimulator world_state_simulator{common_context.world_state};
  world_state_simulator.Start(false);
  WorldStateModifier staged_modifier{world_state_simulator};
  TransientStorage transient_storage;
  std::vector<std::uint8_t> request_storage;
  EvmCallFrameRequest request = BuildRequest(request_storage);
  ExecutionResourceManager resource_manager = BuildResourceManager();

  executor.SetupExecution(staged_modifier, transient_storage, request.GetTarget(), 0, request,
                          resource_manager, contract_handle);

  EvmInterpreter interpreter{};
  return interpreter.Execute(executor, contract_handle);
}

// Treat a test buffer as EVM code and try compiling it to native.
void FuzzCompile(const std::vector<std::uint8_t>& test_buffer) {
  CommonContext::Get();
  ChainParameters chain_parameters;
  prism::PrismCompiler compiler;
  prism::PrismProgramStorage program_storage{chain_parameters};
  auto program_handle = compiler.NativeCompile(test_buffer, program_storage,
                                               chain_parameters.local_parameters.prism_parameters);
  ASSERT_TRUE(program_handle);
}
FUZZ_TEST(PrismFuzzer, FuzzCompile);

// Treat a test buffer as EVM code and try running it in the interpreter.
void FuzzExecute(const std::vector<std::uint8_t>& test_buffer) {
  CommonContext& common_context = CommonContext::Get();

  common_context.ResetState();

  // Make our test account into a contract account, to support the SELFDESTRUCT op.
  ExecutionAccountHandleView test_account =
      *common_context.world_state.GetOrCreateAccountHandleView(common_context.test_account_address);
  test_account->SetAsContractAccount();
  test_account->contract_key = common_context.world_state.cabinet.AddContract(test_buffer);

  ExecutionStagedContractHandle contract_handle{test_buffer};
  ExecuteInterpreted(contract_handle);
}
FUZZ_TEST(PrismFuzzer, FuzzExecute);

// Treat a test buffer as EVM code and try compiling it to native and then running it.
// This is a superset of the compile test, but slower to iterate on.
void FuzzCompileAndExecute(const std::vector<std::uint8_t>& test_buffer) {
  CommonContext& common_context = CommonContext::Get();

  common_context.ResetState();

  prism::PrismCompiler compiler;
  prism::PrismProgramStorage program_storage{common_context.chain_parameters};
  auto program_handle =
      compiler.NativeCompile(test_buffer, program_storage,
                             common_context.chain_parameters.local_parameters.prism_parameters);
  ASSERT_TRUE(program_handle);
  prism::NativeLoadedProgram loaded_program{program_storage, *program_handle};

  // Make our test account into a contract account, to support the SELFDESTRUCT op.
  ExecutionAccountHandleView test_account =
      *common_context.world_state.GetOrCreateAccountHandleView(common_context.test_account_address);
  test_account->SetAsContractAccount();
  test_account->contract_key = common_context.world_state.cabinet.AddContract(test_buffer);

  ExecutionStagedContractHandle contract_handle{test_buffer};
  ExecuteNatively(contract_handle, loaded_program);
}
FUZZ_TEST(PrismFuzzer, FuzzCompileAndExecute);

// Treat a test buffer as EVM code, compile it to native, then run it both ways and check that the
// results are the same. This is a superset of all of the above tests, but slower to iterate on.
void FuzzNativeVsInterpreted(const std::vector<std::uint8_t>& test_buffer) {
  CommonContext& common_context = CommonContext::Get();

  common_context.ResetState();

  prism::PrismCompiler compiler;
  prism::PrismProgramStorage program_storage{common_context.chain_parameters};
  auto program_handle =
      compiler.NativeCompile(test_buffer, program_storage,
                             common_context.chain_parameters.local_parameters.prism_parameters);
  ASSERT_TRUE(program_handle);
  prism::NativeLoadedProgram loaded_program{program_storage, *program_handle};

  // Make our test account into a contract account, to support the SELFDESTRUCT op.
  ExecutionAccountHandleView test_account =
      *common_context.world_state.GetOrCreateAccountHandleView(common_context.test_account_address);
  test_account->SetAsContractAccount();
  test_account->contract_key = common_context.world_state.cabinet.AddContract(test_buffer);

  ExecutionStagedContractHandle contract_handle{test_buffer};

  // Take a snapshot of the world state before executing any transaction.
  Hash pre_execution_snapshot =
      common_context.world_state.TakeSnapshot(common_context.storage_database);

  // Run the transaction on the compiler.
  Optional<EvmCallFrameResult> compiler_result = ExecuteNatively(contract_handle, loaded_program);
  Hash compiler_post_execution_snapshot =
      common_context.world_state.TakeSnapshot(common_context.storage_database);

  // Reset the world state to pre-execution.
  common_context.world_state.LoadSnapshot(common_context.storage_database, pre_execution_snapshot);

  // Run the transaction on the interpreter.
  Optional<EvmCallFrameResult> interpreter_result = ExecuteInterpreted(contract_handle);
  Hash interpreter_post_execution_snapshot =
      common_context.world_state.TakeSnapshot(common_context.storage_database);

  // The compiler and interpreter must yield exactly equal state changes.
  ASSERT_EQ(compiler_result->status, interpreter_result->status);
  ASSERT_EQ(compiler_post_execution_snapshot, interpreter_post_execution_snapshot);
}

// This is currently default disabled as it has result divergences.
// FUZZ_TEST(PrismFuzzer, FuzzNativeVsInterpreted);