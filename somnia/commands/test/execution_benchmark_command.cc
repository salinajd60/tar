#include "somnia/commands/test/execution_benchmark_command.h"

#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/parameters/parameters.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "somnia/test/transaction_generators/native_token.h"

namespace somnia {
namespace commands {

CLI::App* ExecutionBenchmarkCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("execution-benchmark", "Locally benchmark Somnia execution");
  return cmd;
}

int ExecutionBenchmarkCommand::Execute(const CLI::App* app) {
  {
    ERC20TransactionGenerator transaction_generator;
    RunBenchmark("ERC-20", transaction_generator);
    spdlog::info("");
    spdlog::info("");
    spdlog::info("");
  }

  {
    NativeBalanceTransactionGenerator transaction_generator;
    RunBenchmark("Native", transaction_generator);
  }
  return 0;
}

void ExecutionBenchmarkCommand::RunBenchmark(const std::string& name,
                                             TransactionGenerator& transaction_generator) {
  spdlog::info(ANSI_GREEN("Running benchmark {}"), name);

  // Set the number of accounts to randomly send transactions between.
  static constexpr std::size_t kNumUsers = 1024 * 1024;

  // Set the chain parameters for the test.
  ChainParameters chain_parameters;
  chain_parameters.protocol_parameters.enforce_nonces = false;
  chain_parameters.protocol_parameters.world_state_protocol_parameters.account_state_parameters
      .initial_in_memory_cache_size_elements = kNumUsers * 2;
  chain_parameters.protocol_parameters.world_state_protocol_parameters.contract_storage_parameters
      .initial_in_memory_cache_size_elements = kNumUsers * 2;
  chain_parameters.local_parameters.prism_parameters.enable_compiler = true;
  chain_parameters.local_parameters.prism_parameters.compiler_use_clang = false;
  chain_parameters.local_parameters.prism_parameters.compiler_run_in_background = false;
  chain_parameters.protocol_parameters.ForEachVersionedParameters(
      [](VersionedProtocolParameters& parameters) {
        parameters.account_state_cache_size = kNumUsers * 2;
        parameters.contract_storage_cache_size = kNumUsers * 2;
      });

  // Open a storage database in a random directory.
  StorageDatabase storage_database{CreateTemporaryDirectory(), {}};

  // Create a test user set to run transactions from.
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, kNumUsers, false);

  // Create the world state.
  WorldState world_state{chain_parameters};

  // And the transaction executor.
  TransactionExecutor transaction_executor{chain_parameters, world_state, true};

  // And an allocator for the receipts.
  disruptor::TestDisruptorSlabAllocator slab_allocator;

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
    transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
    RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
    slab_allocator.Reset();
    next_transaction_index = (next_transaction_index + 1) % kNumTransactionsToSample;
  }

  // Then run the transactions.
  spdlog::info("Setup complete. Starting benchmark");
  static constexpr std::size_t kNumIterations = 10000000;
  auto start_time = MonotonicClock::now();
  std::uint64_t total_gas_consumed = 0;
  for (std::size_t i = 0; i < kNumIterations; i++) {
    // Prefetch the next transaction before we run this one. This matches the behaviour in the
    // backend.
    transaction_executor.PrefetchTransaction(
        transaction_views[(next_transaction_index + 1) % kNumTransactionsToSample]);

    const TransactionView& transaction = transaction_views[next_transaction_index];
    transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
    RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
    total_gas_consumed += receipt.execution_gas_consumed;
    slab_allocator.Reset();
    next_transaction_index = (next_transaction_index + 1) % kNumTransactionsToSample;
  }
  auto end_time = MonotonicClock::now();
  double duration = DurationToDoubleSeconds(end_time - start_time);

  // And print the result.
  spdlog::info(ANSI_GREEN("{}: Average transaction time: {:.2f} nanoseconds"), name,
               static_cast<double>(1'000'000'000) * duration / static_cast<double>(kNumIterations));
  spdlog::info(ANSI_GREEN("{}: Transactions per second: {:.2f}"), name,
               static_cast<double>(kNumIterations) / duration);
  spdlog::info(
      ANSI_GREEN("{}: Giga-gas per second: {:.2f}"), name,
      (static_cast<double>(total_gas_consumed) / duration) / static_cast<double>(1'000'000'000));
}

}  // namespace commands
}  // namespace somnia