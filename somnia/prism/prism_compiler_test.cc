#include "somnia/prism/prism_compiler.h"
#include "somnia/contracts/contract_loader.h"
#include "somnia/execution/evm_common.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_interpreter.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/ice/ice_modifier.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/ops.h"
#include "somnia/prism/prism_program_storage.h"
#include "somnia/prism/prism_stack.h"
#include "somnia/prism/program_loader.h"
#include "somnia/state/execution_state.h"
#include "somnia/test/common.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <limits>

using namespace somnia;

// A simple ExecutionTracer implementation that logs the inputs and output of EVM ops for
// debugging.
struct TestTracer : public ExecutionTracer {
  virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                            const EvmCallFrameRequest& request) override {
    return;
  }
  virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                             const EvmCallFrameResult& execution_result) override {
    return;
  }

  virtual void IntepreterPreOp(EvmExecutionEnvironment& execution_environment,
                               const PreOpTrace& pre_op_trace) override {
    auto op_code = pre_op_trace.next_opcode;
    auto op_info = OpCodeInfo::Get(op_code);
    auto stack = pre_op_trace.stack;

    expecting_output = op_info.num_elements_added == 1;

    spdlog::info("Op: {}", op_code);

    RELEASE_ASSERT(op_info.num_elements_popped <= stack.size());

    if (IsSwap(op_code)) {
      spdlog::info("Input 0: {}", stack[stack.size() - 1].unsafe_value);
      spdlog::info("Input {}: {}", SwapIndex(op_code),
                   stack[stack.size() - 1 - SwapIndex(op_code)].unsafe_value);
      return;
    }

    if (IsDup(op_code)) {
      spdlog::info("Input: {}", stack[stack.size() - DupIndex(op_code)].unsafe_value);
      return;
    }

    for (int i = 0; i < op_info.num_elements_popped; i++) {
      spdlog::info("Input {}: {}", i, stack[stack.size() - 1 - i].unsafe_value);
    }
    return;
  }

  virtual void IntepreterPostOp(EvmExecutionEnvironment& execution_environment,
                                const PostOpTrace& post_op_trace) override {
    if (expecting_output) {
      spdlog::info("Output: {}", post_op_trace.stack[post_op_trace.stack.size() - 1].unsafe_value);
    }
    expecting_output = false;
  };

  bool expecting_output = false;
};

struct HostInterface : EvmHostInterface {
  ice::IceHashedUnorderedMap<uint256, uint256> storage;

  virtual EvmCallFrameResult
  HostInterfaceCall(const EvmCallFrameRequest& request,
                    ExecutionResourceManager& resource_manager) override {
    // Not implemented.
    RELEASE_ASSERT(false);
  }

  virtual void AppendTransactionLog(struct EvmExecutionEnvironment& execution_environment,
                                    ByteSpanConst log_data,
                                    const Span<const Hash> topics) override {
    // Not implemented.
    RELEASE_ASSERT(false);
  }

  virtual void QueueContractDestructAtEndOfTransaction(const Address& contract_address) override {
    // Not implemented.
    RELEASE_ASSERT(false);
  }
};

// Tests for equivalent state changes on the SimpleToken contract.
TEST(PrismCompilerTest, SimpleToken) {
  ChainParameters chain_parameters;

  // Load the contract.
  Contract token_contract = ContractLoader::LoadContract("SimpleToken");

  // Compile the contract.
  prism::PrismCompiler compiler;
  prism::PrismProgramStorage program_storage{chain_parameters};
  auto program_handle = compiler.NativeCompile(token_contract.GetRuntimeCode(), program_storage,
                                               chain_parameters.local_parameters.prism_parameters);
  ASSERT_TRUE(program_handle);

  prism::NativeLoadedProgram loaded_program{program_storage, *program_handle};

  // Create a world state.
  StorageDatabase storage_database{NewTestWorkDir("compiler"), {}};
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  SingletonKey singleton_key;
  world_state_modifier.singleton_state.CreateValue(singleton_key).value();

  auto create_account = [&](uint256 balance, Optional<Contract&> contract = std::nullopt) {
    static std::size_t next_address = 1;
    Address address = AddressFromInt(next_address++);
    ExecutionAccountHandleView account = *world_state_modifier.CreateAccount(address);
    TestBalanceManager::SetBalance(*account, balance);

    if (contract) {
      account->SetAsContractAccount();
      account->contract_key = world_state.cabinet.AddContract(contract->GetRuntimeCode());
    }
    return address;
  };

  Address sender = create_account(1000000);
  Address receiver = create_account(1000000);

  // Create an executor.

  HostInterface host_interface;
  ExecutionResourceManager resource_manager{
      std::numeric_limits<std::uint64_t>::max(),
      chain_parameters.protocol_parameters.GetLatestVersionedParameters()};
  EvmExecutionEnvironment executor{chain_parameters, host_interface};
  prism::LoadedProgramParameters loaded_program_parameters;

  // Setup a transfer transaction, which is expected to return a true boolean.
  std::vector<std::uint8_t> storage;
  token_contract.EncodeFunctionCall(storage, "transfer", receiver, 10);
  const auto expected_execution_output =
      HexToBytes("0x0000000000000000000000000000000000000000000000000000000000000001");

  // Create the request.
  EvmCallFrameRequest request =
      EvmCallFrameRequest::CallRequest(sender, sender, ZeroAddress(), storage, 0, false);
  ExecutionStagedContractHandle contract_handle{token_contract.GetRuntimeCode()};

  // Take a snapshot of the world state before executing any transaction.
  Hash pre_execution_snapshot = world_state.TakeSnapshot(storage_database);

  // Run the transaction on the compiler.
  Hash compiler_post_execution_snapshot;
  {
    TransientStorage transient_storage;
    executor.SetupExecution(world_state_modifier, transient_storage, request.GetTarget(), 0,
                            request, resource_manager, contract_handle, std::nullopt);

    auto result = loaded_program.RunProgram(executor, loaded_program_parameters);

    ASSERT_TRUE(result.status == somnia::EvmExecutionStatus::SUCCESS);
    ASSERT_EQ(std::vector(result.data.begin(), result.data.end()), expected_execution_output);

    // And take a post-execution snapshot.
    compiler_post_execution_snapshot = world_state.TakeSnapshot(storage_database);
  }

  // Reset the world state to pre-execution.
  world_state.LoadSnapshot(storage_database, pre_execution_snapshot);

  // Run the transaction on the interpreter.
  Hash interpreter_post_execution_snapshot;
  {
    TransientStorage transient_storage;
    executor.SetupExecution(world_state_modifier, transient_storage, request.GetTarget(), 0,
                            request, resource_manager, contract_handle, std::nullopt);

    EvmInterpreter interpreter{};
    TestTracer tracer{};
    auto result = interpreter.ExecuteWithTracer(executor, contract_handle, tracer);

    ASSERT_TRUE(result.status == somnia::EvmExecutionStatus::SUCCESS);
    ASSERT_EQ(std::vector(result.data.begin(), result.data.end()), expected_execution_output);

    // And take a post-execution snapshot.
    interpreter_post_execution_snapshot = world_state.TakeSnapshot(storage_database);
  }

  // The compiler and interpreter must yield exactly equal state changes.
  ASSERT_EQ(compiler_post_execution_snapshot, interpreter_post_execution_snapshot);
  ASSERT_NE(pre_execution_snapshot, interpreter_post_execution_snapshot);
}
