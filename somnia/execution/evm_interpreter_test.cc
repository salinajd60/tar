#include "evm_interpreter.h"

#include "evm_common.h"
#include "evm_execution_environment.h"
#include "somnia/ice/common.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/block.h"
#include "somnia/state/execution_chain_state.h"
#include "somnia/state/transaction.h"
#include "somnia/test/common.h"

#include <gtest/gtest.h>
#include <vector>

using namespace somnia;

// Mock host interface
struct TestHostInterface : EvmHostInterface {
  ice::IceHashedUnorderedMap<uint256, uint256> storage;
  std::vector<EvmTransactionLog> transaction_logs;

  virtual EvmCallFrameResult
  HostInterfaceCall(const EvmCallFrameRequest& request,
                    ExecutionResourceManager& resource_manager) override {
    RELEASE_ASSERT(false);
  }

  virtual void AppendTransactionLog(struct EvmExecutionEnvironment& execution_environment,
                                    ByteSpanConst log_data,
                                    const Span<const Hash> topics) override {
    transaction_logs.emplace_back(EvmTransactionLog::FromSpans(
        execution_environment.GetExecutingAccountAddress(), log_data, topics));
  }

  virtual void QueueContractDestructAtEndOfTransaction(const Address& contract_address) override {
    RELEASE_ASSERT(false);
  }
};

// A number of EVM ops are dependent on the state of the block chain. This is a helper struct to
// generate a deterministic set of mock consensus blocks to check the interpreter correctness
// against.
struct TestConsensusBlockGenerator {
  // Generates a deterministic ConsensusBlock for a given block_number
  static ConsensusBlock GetMockBlock(std::uint64_t block_number) {
    static constexpr std::uint64_t kTimestamp = 64;
    static constexpr std::uint64_t kGasLimit = 256;

    // Deterministically set values accessible by the execution.
    ConsensusBlock consensus_block;
    consensus_block.block_number = block_number;
    consensus_block.proposer_address = AddressFromInt(block_number);
    consensus_block.timestamp = block_number * kTimestamp;
    consensus_block.block_resources.validation_gas = block_number * kGasLimit;

    // Zero out consensus block values which are not relevant to execution.
    consensus_block.delayed_ledger_block_number = 0;
    consensus_block.delayed_ledger_block_hash = ZeroHash();
    consensus_block.parent_consensus_block_hash = ZeroHash();

    // And calculate the block hash.
    consensus_block.consensus_block_hash = consensus_block.CalculateHash();

    return consensus_block;
  }

  static std::vector<ConsensusBlock> GetMockBlocks(std::uint64_t max_block_number) {
    std::vector<ConsensusBlock> result;
    for (std::uint64_t block_number = 0; block_number <= max_block_number; block_number++) {
      result.emplace_back(GetMockBlock(block_number));
    }

    return result;
  }
};

struct InterpreterState {
  std::vector<uint256> stack;
  std::vector<uint256> memory;
  std::map<uint256, uint256> storage;
  std::map<uint256, uint256> transient_storage;
};

struct SingleOpTestCase {
  std::string name;
  EVMOpCode opcode;
  InterpreterState before;
  InterpreterState expected_after;
  std::uint64_t expected_execution_gas;
};

static const std::uint64_t kExecutionBlockNumber = 512;
static const Address kCallerAddress = AddressFromInt(1);
static const Address kTargetAddress = AddressFromInt(2);
static const uint256 kCallValue = 300;
static const std::vector<std::uint8_t> kCallData = StringToBytes("test");
static const uint256 kCallDataAsInteger = [] {
  // Load the call data into an integer.
  uint256 value = 0;
  memcpy(&value, kCallData.data(), kCallData.size());

  // Then convert to little endian.
  return SwapEndian(value);
}();

struct InterpreterTest : public testing::Test, testing::WithParamInterface<SingleOpTestCase> {
  InterpreterTest() {
    // Mock out consensus blocks prior to execution, in order to test correctness of EVM ops that
    // check the state of the block chain.
    auto mock_consensus_blocks = TestConsensusBlockGenerator::GetMockBlocks(kExecutionBlockNumber);
    for (auto& consensus_block : mock_consensus_blocks) {
      world_state.chain_state.SetBlock(consensus_block,
                                       VersionedProtocolParameters{}.base_execution_gas_price);
    }

    // And add the consensus blocks as if they are the ledger blocks.
    for (const auto& block : mock_consensus_blocks) {
      world_state.chain_state.SetLedgerBlockHash(block.block_number, block.consensus_block_hash);
    }

    // Create the singleton state.
    SingletonKey singleton_key;
    EXPECT(world_state_modifier.singleton_state.CreateValue(singleton_key));

    // Create the caller and target accounts.
    TestBalanceManager::SetBalance(
        *EXPECT(world_state_modifier.GetOrCreateAccountHandleView(kCallerAddress)), 100);
    ExecutionAccountState& target_account_state =
        *EXPECT(world_state_modifier.GetOrCreateAccountHandleView(kTargetAddress));
    TestBalanceManager::SetBalance(target_account_state, 200);
    target_account_state.SetAsContractAccount();
    target_account_id = target_account_state.account_id;
  }

  EvmCallFrameRequest GetRequest() {
    return EvmCallFrameRequest::CallRequest(kCallerAddress, kCallerAddress, kTargetAddress,
                                            kCallData, kCallValue, false);
  }

  ChainParameters chain_parameters;
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  TransientStorage transient_storage;

  TestHostInterface host_interface;
  ExecutionResourceManager resource_manager{kMaxPossibleGas, {}};
  EvmExecutionEnvironment executor{chain_parameters, host_interface};
  EvmInterpreter interpreter;
  std::uint64_t target_account_id;
};

TEST_P(InterpreterTest, SingleOp) {
  auto test_case = GetParam();

  // Create the code.
  std::uint8_t code[] = {static_cast<std::uint8_t>(test_case.opcode)};
  ExecutionStagedContractHandle code_handle{code};
  EXPECT(world_state_modifier.account_state.GetReference(kTargetAddress))->contract_key =
      world_state.cabinet.AddContract(code);

  // Initialise interpreter
  EvmCallFrameRequest request = GetRequest();
  executor.SetupExecution(world_state_modifier, transient_storage, kTargetAddress,
                          target_account_id, request, resource_manager, code_handle, std::nullopt);
  interpreter.TestInitialise(executor, code_handle);

  // Setup input stack
  for (auto value : test_case.before.stack) {
    interpreter.TestPushToStack(value);
  }

  // Setup memory
  executor.ClearMemory();
  for (std::size_t i = 0; i < test_case.before.memory.size(); i++) {
    auto result = executor.RunMSTORE(32 * i, test_case.before.memory[i]);
    ALLOW_UNUSED(result);
    DEBUG_ASSERT(result);
  }

  // Setup storage
  for (const auto [key, value] : test_case.before.storage) {
    EvmExecutionEnvironment::StackEntry stack_entry_key =
        EvmExecutionEnvironment::StackEntry::FromValue(key);
    ASSERT_TRUE(executor.TryRunSSTORE(stack_entry_key, value));
  }

  // Setup transient storage
  for (const auto [key, value] : test_case.before.transient_storage) {
    EXPECT(executor.RunTSTORE(key, value));
  }

  auto initial_gas_consumed = resource_manager.GetTotalGasConsumed();

  // Execute the op
  ASSERT_FALSE(interpreter.TestStep().has_value());

  auto after_gas_consumed = resource_manager.GetTotalGasConsumed();

  // Assert the stack is as expected
  auto stack_after = interpreter.TestPeekStack();
  ASSERT_EQ(test_case.expected_after.stack.size(), stack_after.size());
  for (std::size_t i = 0; i < stack_after.size(); i++) {
    ASSERT_EQ(test_case.expected_after.stack[i], executor.GetStackEntryValue(stack_after[i]));
  }

  // Assert that memory is as expected
  // (Note this is not exhaustive, so it doesn't check that memory outside of the range
  // specified in the test case's `expected_after`)
  for (std::size_t i = 0; i < test_case.expected_after.memory.size(); i++) {
    uint256 value;
    auto result = executor.RunMLOAD(32 * i, value);
    ALLOW_UNUSED(result);
    DEBUG_ASSERT(result);
    ASSERT_EQ(value, test_case.expected_after.memory[i]);
  }

  // Assert that storage is as expected (also not exhaustive)
  for (auto [key, value] : test_case.expected_after.storage) {
    uint256 actual_value;
    EvmExecutionEnvironment::StackEntry stack_entry_key =
        EvmExecutionEnvironment::StackEntry::FromValue(key);
    ASSERT_TRUE(executor.TryRunSLOAD(stack_entry_key, actual_value));
    ASSERT_EQ(actual_value, value);
  }

  // Assert that storage is as expected (also not exhaustive)
  for (auto [key, value] : test_case.expected_after.transient_storage) {
    uint256 actual_value;
    executor.RunTLOAD(key, actual_value);
    ASSERT_EQ(actual_value, value);
  }

  // Assert expected gas was used
  ASSERT_EQ(after_gas_consumed - initial_gas_consumed, test_case.expected_execution_gas);
}

TEST_P(InterpreterTest, DISABLED_GasBenchmark) {
  // This is a benchmark which uses the test cases in this file to estimate the number of gas units
  // per nanosecond of wall clock execution time. We use this to correct the largest outliers in our
  // gas model. Note that we do not need to be ultra sensitive here, as we have dynamic pricing
  // based on real execution latency, but we need the correct relative order of magnitude. The
  // average is around 5 gas per nanosecond.
  //
  // Note that this is disabled during testing runs but can be ran explicitly and manually.

  auto test_case = GetParam();
  OpCodeInfo op_code_info = OpCodeInfo::Get(test_case.opcode);

  // Each op is ran in groups of this size to hide the execution overhead.
  constexpr std::size_t kGroupSize = 10000;

  // This is the number of times the op is executed in the benchmark, and make this a multiple of
  // the group size.
  std::size_t num_benchmark_iterations =
      IntCeilDiv(20'000'000 / test_case.expected_execution_gas, kGroupSize) * kGroupSize;

  // We write some EVM which runs the operation repeatedly, in a loop which aims to minimise
  // overheads. We then time the execution of this loop with and without the actual op being tested,
  // and use the difference to estimate the time cost of the operation itself.
  auto measure_execution_time = [&](bool run_as_baseline) {
    // Create the EVM code.
    std::vector<std::uint8_t> code;

    // Start by pushing the elements needed for the op onto the stack.
    for (auto value : test_case.before.stack) {
      code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH32));
      Hash value_hash = HashFromInt(value);
      code.insert(code.end(), value_hash.begin(), value_hash.end());
    }

    // Then push the loop counter onto the stack. We loop N groups to make up the number of
    // iterations.
    {
      std::size_t num_groups = num_benchmark_iterations / kGroupSize;
      code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH32));
      Hash value_hash = HashFromInt(num_groups);
      code.insert(code.end(), value_hash.begin(), value_hash.end());
    }

    // Then add a JUMPDEST so we can jump back to the beginning.
    std::uint64_t jump_location = code.size();
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::JUMPDEST));

    // Then add the operation a number of times in a row to form each group.
    for (std::size_t i = 0; i < kGroupSize; i++) {
      // Duplicate the elements from the bottom of the stack, skipping past the loop counter.
      for (std::size_t j = 0; j < op_code_info.num_elements_popped; j++) {
        code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::DUP1) +
                          op_code_info.num_elements_popped);
      }

      if (!run_as_baseline) {
        // Run the op code.
        code.emplace_back(static_cast<std::uint8_t>(test_case.opcode));
      } else {
        // We are not actually running the operation, so that we can measure a baseline. Pop or push
        // what the op would have done instead.
        if (op_code_info.num_elements_popped > op_code_info.num_elements_added) {
          // This operation reduces the size of the stack.
          for (std::size_t j = 0;
               j < op_code_info.num_elements_popped - op_code_info.num_elements_added; j++) {
            code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::POP));
          }
        } else if (op_code_info.num_elements_added > op_code_info.num_elements_popped) {
          // This operation adds to the size of the stack.
          for (std::size_t j = 0;
               j < op_code_info.num_elements_added - op_code_info.num_elements_popped; j++) {
            code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH0));
          }
        }
      }

      // And pop the created elements.
      for (std::size_t j = 0; j < op_code_info.num_elements_added; j++) {
        code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::POP));
      }
    }

    // Decrement the loop counter, which is currently at the top of the stack.
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH1));
    code.emplace_back(1);
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::SWAP1));
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::SUB));

    // And add a conditional jump to the beginning of the op group, conditional on the loop counter
    // being non 0. Otherwise the program will stop.
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::DUP1));
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH1));
    RELEASE_ASSERT(jump_location < 256);
    code.emplace_back(static_cast<std::uint8_t>(jump_location));
    code.emplace_back(static_cast<std::uint8_t>(EVMOpCode::JUMPI));

    // Initialise interpreter
    ExecutionStagedContractHandle code_handle{code};
    EXPECT(world_state_modifier.account_state.GetReference(kTargetAddress))->contract_key =
        world_state.cabinet.AddContract(code);
    EvmCallFrameRequest request = GetRequest();
    executor.SetupExecution(world_state_modifier, transient_storage, kTargetAddress,
                            target_account_id, request, resource_manager, code_handle,
                            std::nullopt);

    // Setup memory
    executor.ClearMemory();
    for (std::size_t i = 0; i < test_case.before.memory.size(); i++) {
      auto result = executor.RunMSTORE(32 * i, test_case.before.memory[i]);
      DEBUG_ASSERT(result);
    }

    // Setup storage
    for (const auto [key, value] : test_case.before.storage) {
      EvmExecutionEnvironment::StackEntry stack_entry_key =
          EvmExecutionEnvironment::StackEntry::FromValue(key);
      RELEASE_ASSERT(executor.TryRunSSTORE(stack_entry_key, value));
    }

    // Setup transient storage
    for (const auto [key, value] : test_case.before.transient_storage) {
      EXPECT(executor.RunTSTORE(key, value));
    }

    // Then run the interpreter.
    auto start_time = MonotonicClock::now();
    auto result = interpreter.Execute(executor, code_handle);
    auto end_time = MonotonicClock::now();
    RELEASE_ASSERT(result.status == EvmExecutionStatus::SUCCESS);

    // Then return the nanoseconds elapsed, and the gas consumed.
    return std::make_tuple(DurationToDoubleSeconds(end_time - start_time) * 1'000'000'000,
                           resource_manager.GetTotalGasConsumed());
  };

  constexpr std::size_t kNumOuterIterations = 20;
  std::vector<double> nanos_per_op_samples;
  std::vector<double> gas_per_nanos_samples;
  for (std::size_t iteration_index = 0; iteration_index < kNumOuterIterations; iteration_index++) {
    spdlog::info("Running iteration {}", iteration_index);

    // Run the baseline.
    auto [baseline_ns, baseline_gas] = measure_execution_time(true);

    // Run the non baseline.
    auto [non_baseline_ns, non_baseline_gas] = measure_execution_time(false);

    if (baseline_ns > non_baseline_ns) {
      spdlog::warn("{}: had baseline {} above non baseline {}", test_case.opcode, baseline_ns,
                   non_baseline_ns);
    }

    // Then measure the time spent in the op.
    double total_op_ns = non_baseline_ns - baseline_ns;
    double nanoseconds_per_op = total_op_ns / num_benchmark_iterations;

    // And calculate the gas spend on the op.
    RELEASE_ASSERT(non_baseline_gas > baseline_gas);
    double total_op_gas = non_baseline_gas - baseline_gas;
    double gas_per_nanosecond = total_op_gas / total_op_ns;

    nanos_per_op_samples.emplace_back(nanoseconds_per_op);
    gas_per_nanos_samples.emplace_back(gas_per_nanosecond);
    spdlog::info("\t{}: {:.2f} ns per op.", test_case.opcode, nanoseconds_per_op);
    spdlog::info("\t{}: {:.2f} gas per ns.", test_case.opcode, gas_per_nanosecond);
  }

  auto calculate_median = [](std::vector<double> values) -> double {
    std::sort(values.begin(), values.end());
    if (values.size() % 2 == 0) {
      return (values[values.size() / 2 - 1] + values[values.size() / 2]) / 2.0;
    } else {
      return values[values.size() / 2];
    }
  };
  spdlog::info("\t{}: Median: {:.2f} ns per op.", test_case.opcode,
               calculate_median(nanos_per_op_samples));
  spdlog::info("\t{}: Median: {:.2f} gas per ns.", test_case.opcode,
               calculate_median(gas_per_nanos_samples));
}

// Note that the stacks are in order of bottom of stack -> top of stack
// so in most cases, the first argument is the right-most value.
const SingleOpTestCase single_op_test_cases[] = {
    {"ADD_1", EVMOpCode::ADD, {{10, 10}}, {{20}}, 3},
    {"ADD_2", EVMOpCode::ADD, {{1, UINT256_MAX}}, {{0}}, 3},
    {"MUL_1", EVMOpCode::MUL, {{10, 10}}, {{100}}, 5},
    {"MUL_2", EVMOpCode::MUL, {{2, UINT256_MAX}}, {{UINT256_MAX - 1}}, 5},
    {"SUB_1", EVMOpCode::SUB, {{10, 10}}, {{0}}, 3},
    {"SUB_2", EVMOpCode::SUB, {{1, 0}}, {{UINT256_MAX}}, 3},
    {"DIV_1", EVMOpCode::DIV, {{10, 10}}, {{1}}, 5},
    {"DIV_2", EVMOpCode::DIV, {{2, 1}}, {{0}}, 5},
    {"SDIV_1", EVMOpCode::SDIV, {{10, 10}}, {{1}}, 5},
    {"SDIV_2", EVMOpCode::SDIV, {{UINT256_MAX, UINT256_MAX - 1}}, {{2}}, 5},
    {"MOD_1", EVMOpCode::MOD, {{3, 10}}, {{1}}, 5},
    {"MOD_2", EVMOpCode::MOD, {{5, 17}}, {{2}}, 5},
    {"SMOD_1", EVMOpCode::SMOD, {{3, 10}}, {{1}}, 5},
    {"SMOD_2", EVMOpCode::SMOD, {{UINT256_MAX - 2, UINT256_MAX - 7}}, {{UINT256_MAX - 1}}, 5},
    {"ADDMOD_1", EVMOpCode::ADDMOD, {{8, 10, 10}}, {{4}}, 358},
    {"ADDMOD_2", EVMOpCode::ADDMOD, {{2, 2, UINT256_MAX}}, {{1}}, 358},
    {"ADDMOD_3", EVMOpCode::ADDMOD, {{11, UINT256_MAX, UINT256_MAX}}, {{5}}, 358},
    {"MULMOD_1", EVMOpCode::MULMOD, {{8, 10, 10}}, {{4}}, 358},
    {"MULMOD_2", EVMOpCode::MULMOD, {{12, UINT256_MAX, UINT256_MAX}}, {{9}}, 358},
    {"MULMOD_3",
     EVMOpCode::MULMOD,
     {{UINT256_MAX - 1, UINT256_MAX - 2, UINT256_MAX - 2}},
     {{1}},
     358},
    {"EXP_1", EVMOpCode::EXP, {{2, 10}}, {{100}}, 60},
    {"EXP_2", EVMOpCode::EXP, {{2, 2}}, {{4}}, 60},
    {"SIGNEXTEND_1", EVMOpCode::SIGNEXTEND, {{0xff, 0}}, {{UINT256_MAX}}, 5},
    {"SIGNEXTEND_2", EVMOpCode::SIGNEXTEND, {{0x7f, 0}}, {{0x7f}}, 5},
    {"LT_1", EVMOpCode::LT, {{10, 9}}, {{1}}, 3},
    {"LT_2", EVMOpCode::LT, {{10, 10}}, {{0}}, 3},
    {"GT_1", EVMOpCode::GT, {{9, 10}}, {{1}}, 3},
    {"GT_2", EVMOpCode::GT, {{10, 10}}, {{0}}, 3},
    {"SLT_1", EVMOpCode::SLT, {{0, UINT256_MAX}}, {{1}}, 3},
    {"SLT_2", EVMOpCode::SLT, {{10, 10}}, {{0}}, 3},
    {"SGT_1", EVMOpCode::SGT, {{UINT256_MAX, 0}}, {{1}}, 3},
    {"SGT_2", EVMOpCode::SGT, {{10, 10}}, {{0}}, 3},
    {"EQ_1", EVMOpCode::EQ, {{10, 10}}, {{1}}, 3},
    {"EQ_2", EVMOpCode::EQ, {{5, 10}}, {{0}}, 3},
    {"ISZERO_1", EVMOpCode::ISZERO, {{10}}, {{0}}, 3},
    {"ISZERO_2", EVMOpCode::ISZERO, {{0}}, {{1}}, 3},
    {"AND_1", EVMOpCode::AND, {{0xf, 0xf}}, {{0xf}}, 3},
    {"AND_2", EVMOpCode::AND, {{0, 0xf}}, {{0}}, 3},
    {"OR_1", EVMOpCode::OR, {{0xf, 0xf0}}, {{0xff}}, 3},
    {"OR_2", EVMOpCode::OR, {{0xff, 0xff}}, {{0xff}}, 3},
    {"XOR_1", EVMOpCode::XOR, {{0xf, 0xf0}}, {{0xff}}, 3},
    {"XOR_2", EVMOpCode::XOR, {{0xff, 0xff}}, {{0}}, 3},
    {"NOT_1", EVMOpCode::NOT, {{0}}, {{UINT256_MAX}}, 3},
    {"BYTE_1", EVMOpCode::BYTE, {{0xff, 31}}, {{0xff}}, 3},
    {"BYTE_2", EVMOpCode::BYTE, {{0xff00, 30}}, {{0xff}}, 3},
    {"SHL_1", EVMOpCode::SHL, {{1, 1}}, {{2}}, 3},
    {"SHL_2",
     EVMOpCode::SHL,
     {{LoadU256Constant(0xFF) << 248, 4}},
     {{LoadU256Constant(0xF) << 252}},
     3},
    {"SHR_1", EVMOpCode::SHR, {{2, 1}}, {{1}}, 3},
    {"SHR_2", EVMOpCode::SHR, {{0xff, 4}}, {{0xf}}, 3},
    {"SAR_1", EVMOpCode::SAR, {{2, 1}}, {{1}}, 3},
    {"SAR_2", EVMOpCode::SAR, {{UINT256_MAX - 0xf, 4}}, {{UINT256_MAX}}, 3},
    {"KECCAK256_1",
     EVMOpCode::KECCAK256,
     {{4, 0}, {UINT256_MAX}},
     {{uint256::FromHexString("29045A592007D0C246EF02C2223570DA9522D0CF0F73282C79A1BC8F0BB2C238")}},
     1550},
    {"ADDRESS", EVMOpCode::ADDRESS, {{}}, {{AddressToUint256(kTargetAddress)}}, 2},
    {"BALANCE", EVMOpCode::BALANCE, {{AddressToUint256(kCallerAddress)}}, {{100}}, 100},
    {"ORIGIN", EVMOpCode::ORIGIN, {{}}, {{AddressToUint256(kCallerAddress)}}, 2},
    {"CALLER", EVMOpCode::CALLER, {{}}, {{AddressToUint256(kCallerAddress)}}, 2},
    {"CALLVALUE", EVMOpCode::CALLVALUE, {{}}, {{kCallValue}}, 2},
    {"CALLDATALOAD", EVMOpCode::CALLDATALOAD, {{0}}, {{kCallDataAsInteger}}, 3},
    {"CALLDATASIZE", EVMOpCode::CALLDATASIZE, {{}}, {{kCallData.size()}}, 2},
    {"CALLDATACOPY",
     EVMOpCode::CALLDATACOPY,
     {{kCallData.size(), 0, 0}},
     {{}, {kCallDataAsInteger}},
     9},
    {"CODESIZE", EVMOpCode::CODESIZE, {{}}, {{1}}, 2},
    {"CODECOPY",
     EVMOpCode::CODECOPY,
     {{1, 0, 0}},
     {{}, {SwapEndian<uint256>(static_cast<std::uint8_t>(EVMOpCode::CODECOPY))}},
     9},
    {"GASPRICE",
     EVMOpCode::GASPRICE,
     {{}},
     {{VersionedProtocolParameters{}.base_execution_gas_price}},
     2},
    {"EXTCODESIZE", EVMOpCode::EXTCODESIZE, {{AddressToUint256(kTargetAddress)}}, {{1}}, 100},
    {"EXTCODECOPY",
     EVMOpCode::EXTCODECOPY,
     {{1, 0, 0, AddressToUint256(kTargetAddress)}},
     {{}, {SwapEndian<uint256>(static_cast<std::uint8_t>(EVMOpCode::EXTCODECOPY))}},
     106},
    {"RETURNDATASIZE", EVMOpCode::RETURNDATASIZE, {{}}, {{0}}, 2},
    {"RETURNDATACOPY", EVMOpCode::RETURNDATACOPY, {{0, 0, 0}}, {{}, {0}}, 3},
    {"EXTCODEHASH",
     EVMOpCode::EXTCODEHASH,
     {{AddressToUint256(kTargetAddress)}},
     {{uint256::FromHexString(
         "0x5f179612d7132c8ed24ba0e286d60d398c4aa1c234eb2274ca1bba47718e9d31")}},
     1650},
    {"BLOCKHASH_1", EVMOpCode::BLOCKHASH, {{kExecutionBlockNumber}}, {{0}}, 20},
    {"BLOCKHASH_2",
     EVMOpCode::BLOCKHASH,
     {{kExecutionBlockNumber - 1}},
     {{Uint256FromHash(TestConsensusBlockGenerator::GetMockBlock(kExecutionBlockNumber - 1)
                           .consensus_block_hash)}},
     20},
    {"BLOCKHASH_3", EVMOpCode::BLOCKHASH, {{kExecutionBlockNumber - 257}}, {{0}}, 20},
    {"COINBASE",
     EVMOpCode::COINBASE,
     {{}},
     {{AddressToUint256(
         TestConsensusBlockGenerator::GetMockBlock(kExecutionBlockNumber).proposer_address)}},
     2},
    {"TIMESTAMP",
     EVMOpCode::TIMESTAMP,
     {{}},
     {{TestConsensusBlockGenerator::GetMockBlock(kExecutionBlockNumber).timestamp / 1000}},
     2},
    {"NUMBER", EVMOpCode::NUMBER, {{}}, {{kExecutionBlockNumber}}, 2},
    {"PREVRANDAO",
     EVMOpCode::PREVRANDAO,
     {{}},
     {{ExecutionChainState::GetRANDAOMixForBlock(
         TestConsensusBlockGenerator::GetMockBlock(kExecutionBlockNumber))}},
     2},
    {"GASLIMIT",
     EVMOpCode::GASLIMIT,
     {{}},
     {{ProtocolParameters{}.maximum_execution_gas_per_consensus_block}},
     2},
    {"CHAINID", EVMOpCode::CHAINID, {{}}, {{ProtocolParameters{}.chain_id}}, 2},
    {"SELFBALANCE", EVMOpCode::SELFBALANCE, {{}}, {{200}}, 305},
    {"BASEFEE",
     EVMOpCode::BASEFEE,
     {{}},
     {{VersionedProtocolParameters{}.base_execution_gas_price}},
     2},
    {"BLOBHASH", EVMOpCode::BLOBHASH, {{0}}, {{0}}, 3},
    {"BLOBBASEFEE", EVMOpCode::BLOBBASEFEE, {{}}, {{0}}, 2},
    {"POP_1", EVMOpCode::POP, {{125985}}, {}, 2},
    {"MLOAD_1", EVMOpCode::MLOAD, {{0}, {0xff}}, {{0xff}}, 3},
    {"MLOAD_2", EVMOpCode::MLOAD, {{1}, {0xff}}, {{0xff00}}, 6},
    {"MSTORE_1", EVMOpCode::MSTORE, {{0xff, 0}}, {{}, {0xff}}, 6},
    {"MSTORE_2",
     EVMOpCode::MSTORE,
     {{0xff, 1}, {0xff}},
     {{}, {0, LoadU256Constant(0xff) << 248}},
     6},
    {"MSTORE8_1",
     EVMOpCode::MSTORE8,
     {
         {0xffff, 0},
     },
     {{}, {LoadU256Constant(0xff) << 248}},
     6},
    {"MSTORE8_2",
     EVMOpCode::MSTORE8,
     {{0xff, 1}, {LoadU256Constant(0xff) << 248}},
     {{}, {LoadU256Constant(0xffff) << 240}},
     3},
    // TODO: test SLOAD and SSTORE
    // TODO: test 57 - 5b (JUMP - JUMPDEST)
    {"TLOAD_1", EVMOpCode::TLOAD, {{0}, {}, {}, {{0, 46}}}, {{46}}, 100},
    {"TLOAD_2", EVMOpCode::TLOAD, {{1}, {}, {}, {{0, 46}}}, {{0}}, 100},
    {"TSTORE_1", EVMOpCode::TSTORE, {{0xffff, 0}}, {{}, {}, {}, {{0, 0xffff}}}, 100},
    {"TSTORE_2",
     EVMOpCode::TSTORE,
     {{0xff, 8965}, {}, {}, {{0, 0xffff}}},
     {{}, {}, {}, {{0, 0xffff}, {8965, 0xff}}},
     100},
    {"MCOPY_1",
     EVMOpCode::MCOPY,
     {{32, 32, 0},
      {uint256::FromHexString("0000000000000000000000000000000000000000000000000000000000000000"),
       uint256::FromHexString("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")}},
     {{},
      {uint256::FromHexString("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"),
       uint256::FromHexString("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")}},
     6}};

INSTANTIATE_TEST_SUITE_P(SingleOpTestSuite, InterpreterTest,
                         testing::ValuesIn(single_op_test_cases),
                         [](const testing::TestParamInfo<SingleOpTestCase>& info) {
                           return info.param.name;
                         });

TEST_F(InterpreterTest, TestLogOps) {
  // Initialise interpreter
  std::uint8_t code[] = {
      static_cast<std::uint8_t>(EVMOpCode::LOG0), static_cast<std::uint8_t>(EVMOpCode::LOG1),
      static_cast<std::uint8_t>(EVMOpCode::LOG2), static_cast<std::uint8_t>(EVMOpCode::LOG3),
      static_cast<std::uint8_t>(EVMOpCode::LOG4),
  };
  ExecutionStagedContractHandle code_handle{code};

  EvmCallFrameRequest request{};
  Address executing_account_address = ZeroAddress();
  executor.SetupExecution(world_state_modifier, transient_storage, executing_account_address, 0,
                          request, resource_manager, code_handle, std::nullopt);
  interpreter.TestInitialise(executor, code_handle);

  // Setup memory
  std::uint8_t memory[] = "LOG0 testLOG1 testLOG2 testLOG3 testLOG4 test";
  executor.ClearMemory();
  for (std::size_t i = 0; i < std::size(memory); i++) {
    auto result = executor.RunMSTORE8(i, memory[i]);
    ALLOW_UNUSED(result);
    DEBUG_ASSERT(result);
  }
  uint256 size = 9;
  uint256 offset0 = size * 0;
  uint256 offset1 = size * 1;
  uint256 offset2 = size * 2;
  uint256 offset3 = size * 3;
  uint256 offset4 = size * 4;

  // Setup stack
  uint256 stack[] = {
      // LOG4 inputs
      4,
      3,
      2,
      1,
      size,
      offset4,
      // LOG3 inputs
      3,
      2,
      1,
      size,
      offset3,
      // LOG2 inputs
      2,
      1,
      size,
      offset2,
      // LOG1 inputs
      1,
      size,
      offset1,
      // LOG0 inputs
      size,
      offset0,
  };
  for (auto value : stack) {
    interpreter.TestPushToStack(value);
  }

  auto initial_gas_consumed = resource_manager.GetTotalGasConsumed();

  // Execute the op.
  ASSERT_FALSE(interpreter.TestStep().has_value());
  ASSERT_FALSE(interpreter.TestStep().has_value());
  ASSERT_FALSE(interpreter.TestStep().has_value());
  ASSERT_FALSE(interpreter.TestStep().has_value());
  ASSERT_FALSE(interpreter.TestStep().has_value());

  auto after_gas_consumed = resource_manager.GetTotalGasConsumed();

  // Assert that 5 logs were emitted
  ASSERT_EQ(host_interface.transaction_logs.size(), 5);

  // Assert LOG0 ran correctly
  ASSERT_EQ(
      memcmp(host_interface.transaction_logs[0].data.data(), "LOG0 test", size.To64BitUnsafe()), 0);
  ASSERT_EQ(host_interface.transaction_logs[0].topics.size(), 0);

  // Assert LOG1 ran correctly
  ASSERT_EQ(
      memcmp(host_interface.transaction_logs[1].data.data(), "LOG1 test", size.To64BitUnsafe()), 0);
  ASSERT_EQ(host_interface.transaction_logs[1].topics.size(), 1);
  ASSERT_EQ(host_interface.transaction_logs[1].topics[0], HashFromInt(1));

  // Assert LOG2 ran correctly
  ASSERT_EQ(
      memcmp(host_interface.transaction_logs[2].data.data(), "LOG2 test", size.To64BitUnsafe()), 0);
  ASSERT_EQ(host_interface.transaction_logs[2].topics.size(), 2);
  ASSERT_EQ(host_interface.transaction_logs[2].topics[0], HashFromInt(1));
  ASSERT_EQ(host_interface.transaction_logs[2].topics[1], HashFromInt(2));

  // Assert LOG3 ran correctly
  ASSERT_EQ(
      memcmp(host_interface.transaction_logs[3].data.data(), "LOG3 test", size.To64BitUnsafe()), 0);
  ASSERT_EQ(host_interface.transaction_logs[3].topics.size(), 3);
  ASSERT_EQ(host_interface.transaction_logs[3].topics[0], HashFromInt(1));
  ASSERT_EQ(host_interface.transaction_logs[3].topics[1], HashFromInt(2));
  ASSERT_EQ(host_interface.transaction_logs[3].topics[2], HashFromInt(3));

  // Assert that LOG4 ran correctly
  ASSERT_EQ(
      memcmp(host_interface.transaction_logs[4].data.data(), "LOG4 test", size.To64BitUnsafe()), 0);
  ASSERT_EQ(host_interface.transaction_logs[4].topics.size(), 4);
  ASSERT_EQ(host_interface.transaction_logs[4].topics[0], HashFromInt(1));
  ASSERT_EQ(host_interface.transaction_logs[4].topics[1], HashFromInt(2));
  ASSERT_EQ(host_interface.transaction_logs[4].topics[2], HashFromInt(3));
  ASSERT_EQ(host_interface.transaction_logs[4].topics[3], HashFromInt(4));

  // Assert stack is empty
  ASSERT_EQ(interpreter.TestPeekStack().size(), 0);

  // Assert expect gas usage
  auto gas_used = after_gas_consumed - initial_gas_consumed;
  ASSERT_EQ(gas_used, 74400);
}