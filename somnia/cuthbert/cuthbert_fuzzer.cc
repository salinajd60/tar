#include "fuzztest/fuzztest.h"
#include "somnia/cuthbert/cuthbert.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/test/common.h"

#include <gtest/gtest.h>

using namespace somnia;

// The `CuthbertFuzzer` is a differential fuzzer which creates a contract with fuzzed EVM code, and
// then runs the transaction through Somnia, then through Cuthbert, the latter of which asserts that
// the execution output is identical. This effectively fuzzes that Somnia's execution matches
// `evmone`, a popular third-party EVM implementation.
struct CuthbertFuzzer {
  ChainParameters chain_parameters;
  StorageDatabase storage_database{NewTestWorkDir("cuthbert"), {}};
  VersionedProtocolParameters versioned_parameters;
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  cuthbert::Cuthbert cuthbert{chain_parameters, storage_database, world_state, false};
  TransactionExecutor transaction_executor{chain_parameters, world_state, true, false};
  Address sender_address = NonRandomAddress(1);
  Address contract_address = NonRandomAddress(2);
  Optional<ExecutionAccountHandleView> sender_account;
  Optional<ExecutionAccountHandleView> contract_account;
  LedgerBlock block;

  CuthbertFuzzer() {
    // Create the singleton state.
    SingletonKey singleton_key;
    world_state_modifier.singleton_state.CreateValue(singleton_key).value();

    // Set a current block, to support the BLOCKHASH op.
    block.consensus_block.block_number = 0;
    block.execution_block.execution_gas_price =
        VersionedProtocolParameters{}.base_execution_gas_price;
    world_state.chain_state.SetBlock(block.consensus_block,
                                     *block.execution_block.execution_gas_price);

    // Create the sender and contract account.
    sender_account = EXPECT(world_state_modifier.CreateAccount(sender_address));
    contract_account = EXPECT(world_state_modifier.CreateAccount(contract_address));
    contract_account.value()->SetAsContractAccount();

    // Create the node committee account, as it gets sent the gas fees from the transactions.
    EXPECT(world_state_modifier.CreateAccount(EnshrinedContracts::kNodeCommitteeAddress));

    // Hide the spammy debug logs.
    spdlog::set_level(spdlog::level::info);
  }

  void Run(const std::vector<std::uint8_t>& call_data, const std::vector<std::uint8_t>& code,
           std::uint64_t transaction_value) {
    // Setup the contract in the contract account.
    contract_account.value()->contract_key = world_state.cabinet.AddContract(code);

    // Clear the local contract database so that the new contract is re-fetched.
    transaction_executor.ClearLocalContractDatabaseCache();

    // Set enough balance on the sender.
    TestBalanceManager::SetBalance(**sender_account, Somi(1000000));

    // Then create the transaction.
    TransactionView transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.from = sender_address;
    transaction.to = contract_address;
    transaction.value = transaction_value;
    transaction.nonce = sender_account.value()->account_transaction_nonce;
    transaction.data = call_data;
    // Set a large gas limit, but small enough to run in a reasonable time in debug mode.
    transaction.execution_gas_limit = 10'000'000ull;

    // Then execute the transaction, building a recording.
    TransactionReceipt transaction_receipt;
    WorldStateRecording recording;
    {
      DebugPrintExecutionTracer debug_tracer;
      TransactionExecutor::ExecutionParameters execution_parameters;
      execution_parameters.output_recording = recording;
      execution_parameters.should_simulate = true;
      if (spdlog::get_level() <= spdlog::level::debug) {
        execution_parameters.transaction_tracer = debug_tracer;
      }
      transaction_executor.ExecuteTransaction(transaction, transaction_receipt,
                                              execution_parameters);
    }

    // Then we replay through cuthbert.
    RELEASE_ASSERT(cuthbert.StartExecutingBlock(block));
    bool success =
        cuthbert.ExecuteTransaction(ZeroHash(), transaction, transaction_receipt, recording, false);
    RELEASE_ASSERT(success);

    // And move to the next block, as Cuthbert expects sequential blocks.
    world_state.chain_state.SetLedgerBlockHash(block.consensus_block.block_number,
                                               HashFromInt(block.consensus_block.block_number));
    block.consensus_block.block_number++;
    world_state.chain_state.SetBlock(block.consensus_block,
                                     *block.execution_block.execution_gas_price);
  }
};

FUZZ_TEST_F(CuthbertFuzzer, Run);
