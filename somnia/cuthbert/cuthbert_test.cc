#include "somnia/cuthbert/cuthbert.h"

#include "somnia/api/tracing/api_gas_correction_tracer.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/test/common.h"
#include "somnia/test/transaction_generators/erc20_token.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::cuthbert;

TEST(CuthbertTest, Test) {
  // Create the chain parameters.
  ChainParameters chain_parameters;

  // Open a storage database.
  StorageDatabase storage_database{NewTestWorkDir("cuthbert"), {}};

  // Create a test user set to run transactions from.
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, 10, true);

  // Create the world state.
  WorldState world_state{chain_parameters};

  // Create a test ledger block.
  LedgerBlock ledger_block;
  ledger_block.consensus_block.block_number = 0;
  ledger_block.execution_block.execution_gas_price =
      chain_parameters.protocol_parameters.GetLatestVersionedParameters().base_execution_gas_price;

  // And the transaction executor.
  TransactionExecutor transaction_executor{chain_parameters, world_state, true};

  // Create the transaction generator.
  ERC20TransactionGenerator transaction_generator;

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

  // Then create a transaction to run.
  TransactionOwned transaction =
      transaction_generator.CreateRandomTransaction(test_user_set, test_user_set);
  spdlog::info("Executing {}", transaction);

  // And execute that transaction in order to generate the pre-state.
  WorldStateRecording recording;
  TransactionReceipt transaction_receipt;
  {
    TransactionExecutor::ExecutionParameters execution_parameters;
    execution_parameters.output_recording = recording;
    execution_parameters.should_simulate = true;
    DebugPrintExecutionTracer debug_tracer;
    execution_parameters.transaction_tracer = debug_tracer;
    transaction_executor.ExecuteTransaction(transaction, transaction_receipt, execution_parameters);
    spdlog::info("Executed with {}", transaction_receipt);
    ASSERT_EQ(transaction_receipt.status, TransactionStatus::SUCCESS);
  }

  {
    TransactionExecutor::ExecutionParameters execution_parameters;
    execution_parameters.input_recording = recording;
    execution_parameters.should_simulate = true;
    DebugPrintExecutionTracer debug_tracer;
    execution_parameters.transaction_tracer = debug_tracer;
    transaction_executor.ExecuteTransaction(transaction, transaction_receipt, execution_parameters);
    spdlog::info("Re-executed with {}", transaction_receipt);
    ASSERT_EQ(transaction_receipt.status, TransactionStatus::SUCCESS);
  }

  // Then we execute through cuthbert.
  Cuthbert cuthbert{chain_parameters, storage_database, world_state, true};
  RELEASE_ASSERT(cuthbert.StartExecutingBlock(ledger_block));
  bool result =
      cuthbert.ExecuteTransaction(ZeroHash(), transaction, transaction_receipt, recording, false);
  ASSERT_TRUE(result);
}
