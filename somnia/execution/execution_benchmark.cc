// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "somnia/genesis/genesis_state.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/int256.h"
#include "somnia/state/common_state.h"
#include "somnia/test/common.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "somnia/test/transaction_generators/uniswap.h"
#include "transaction_executor.h"

#include <benchmark/benchmark.h>
#include <random>

using namespace somnia;

struct ExecutionBenchmark {
  enum class ExecutorCompilerSetting { INTERPRETED = 0, NATIVE_COMPILED = 1, CLANG_COMPILED = 2 };

  ExecutionBenchmark(ExecutorCompilerSetting compiler_setting) {
    if (compiler_setting == ExecutorCompilerSetting::INTERPRETED) {
      chain_parameters.local_parameters.prism_parameters.enable_compiler = false;
    } else if (compiler_setting == ExecutorCompilerSetting::NATIVE_COMPILED) {
      chain_parameters.local_parameters.prism_parameters.enable_compiler = true;
      chain_parameters.local_parameters.prism_parameters.compiler_use_clang = false;
    } else if (compiler_setting == ExecutorCompilerSetting::CLANG_COMPILED) {
      chain_parameters.local_parameters.prism_parameters.enable_compiler = true;
      chain_parameters.local_parameters.prism_parameters.compiler_use_clang = true;
    }

    // Make sure we wait on contract compilation so we're benchmarking correctly.
    chain_parameters.local_parameters.prism_parameters.compiler_run_in_background = false;

    // Add private keys to the first test user, the genesis user.
    test_user_set[0] = TestUser::CreateNonRandomUser(0, true);

    // Create the genesis block.
    GenesisState genesis_state;
    genesis_state.AddHardcodedAccounts();
    genesis_state.accounts[test_user_set[0].address].balance = uint256(1) << 200;
    genesis_state.accounts[ZeroAddress()].balance = uint256(1) << 200;
    GenesisBlockGenerator genesis_block_generator{
        chain_parameters, storage_database, {*test_user_set[0].public_keys}, genesis_state, true};
    transaction_generator.ApplyGenesisState(test_user_set, genesis_block_generator);
    LedgerBlock genesis_block = genesis_block_generator.Finalise();

    // Load that into the world state.
    world_state.LoadSnapshot(storage_database,
                             genesis_block.execution_block.execution_state_snapshot);

    // And create the executor.
    transaction_executor = std::make_unique<TransactionExecutor>(chain_parameters, world_state);
  }

  void Benchmark(benchmark::State& state) {
    // Create a set of test transactions.
    std::vector<TransactionOwned> transactions;
    std::vector<TransactionView> transaction_views;
    constexpr std::size_t kNumTransactionsToSample = 10 * 1024 * 1024;
    transactions.reserve(kNumTransactionsToSample);
    transaction_views.reserve(kNumTransactionsToSample);
    for (std::size_t i = 0; i < kNumTransactionsToSample; i++) {
      transactions.emplace_back(
          transaction_generator.CreateRandomTransaction(test_user_set, test_user_set));
      transaction_views.emplace_back(transactions.back());
    }

    // Use the test slab allocator.
    TransactionExecutor::ExecutionParameters execution_parameters;
    execution_parameters.slab_allocator = *slab_allocator;

    // Warmup the executor, which potentially compiles the contracts.
    TransactionReceipt receipt;
    std::size_t next_transaction_index = 0;
    for (std::size_t i = 0; i < 32 * 1024; i++) {
      const TransactionView& transaction = transaction_views[next_transaction_index];
      transaction_executor->ExecuteTransaction(transaction, receipt, execution_parameters);
      RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
      slab_allocator.Reset();
      next_transaction_index = (next_transaction_index + 1) % kNumTransactionsToSample;
    }

    // Then run the transactions.
    spdlog::info("Starting");
    for (auto _ : state) {
      // Prefetch the next transaction before we run this one.
      transaction_executor->PrefetchTransaction(
          transaction_views[(next_transaction_index + 1) % kNumTransactionsToSample]);

      const TransactionView& transaction = transaction_views[next_transaction_index];
      transaction_executor->ExecuteTransaction(transaction, receipt, execution_parameters);
      RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
      slab_allocator.Reset();
      next_transaction_index = (next_transaction_index + 1) % kNumTransactionsToSample;
    }
  }

private:
  static constexpr std::size_t kNumUsers = 1024 * 1024;

  std::string kStorageDatabaseDataDir = NewTestWorkDir("execution");
  ChainParameters chain_parameters = []() {
    ChainParameters parameters;
    parameters.protocol_parameters.enforce_nonces = false;
    parameters.protocol_parameters.world_state_protocol_parameters.account_state_parameters
        .initial_in_memory_cache_size_elements = kNumUsers * 2;
    parameters.protocol_parameters.world_state_protocol_parameters.contract_storage_parameters
        .initial_in_memory_cache_size_elements = kNumUsers * 2;
    parameters.protocol_parameters.ForEachVersionedParameters(
        [](VersionedProtocolParameters& parameters) {
          parameters.account_state_cache_size = kNumUsers * 2;
          parameters.contract_storage_cache_size = kNumUsers * 2;
        });
    return parameters;
  }();
  StorageDatabase storage_database{kStorageDatabaseDataDir, {}};
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, kNumUsers, false);
  ERC20TransactionGenerator transaction_generator;
  WorldState world_state{chain_parameters};
  std::unique_ptr<TransactionExecutor> transaction_executor;
  disruptor::TestDisruptorSlabAllocator slab_allocator;
};

static void ClangCompiledExecutionBenchmark(benchmark::State& state) {
  ExecutionBenchmark benchmark{ExecutionBenchmark::ExecutorCompilerSetting::CLANG_COMPILED};
  benchmark.Benchmark(state);
}
BENCHMARK(ClangCompiledExecutionBenchmark)
    ->Unit(benchmark::TimeUnit::kNanosecond)
    ->Iterations(1000000);

static void NativeCompiledExecutionBenchmark(benchmark::State& state) {
  ExecutionBenchmark benchmark{ExecutionBenchmark::ExecutorCompilerSetting::NATIVE_COMPILED};
  benchmark.Benchmark(state);
}
BENCHMARK(NativeCompiledExecutionBenchmark)
    ->Unit(benchmark::TimeUnit::kNanosecond)
    ->Iterations(1000000);

static void InterpretedExecutionBenchmark(benchmark::State& state) {
  ExecutionBenchmark benchmark{ExecutionBenchmark::ExecutorCompilerSetting::INTERPRETED};
  benchmark.Benchmark(state);
}
BENCHMARK(InterpretedExecutionBenchmark)
    ->Unit(benchmark::TimeUnit::kNanosecond)
    ->Iterations(1000000);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}