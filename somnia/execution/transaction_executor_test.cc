#include "somnia/execution/transaction_executor.h"
#include "somnia/contracts/contract_loader.h"

#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/execution/evm_common.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/ice/common.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/gas_price_oracle.h"
#include "somnia/test/common.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;
enum class ExecutorCompilerSetting { INTERPRETED = 0, NATIVE_COMPILED = 1, CLANG_COMPILED = 2 };
template <typename TransactionExecutorType>
struct BaseTransactionExecutorTest : public testing::Test,
                                     public testing::WithParamInterface<ExecutorCompilerSetting> {
  ChainParameters chain_parameters = [] {
    auto compiler_setting = GetParam();
    ChainParameters parameters;
    if (compiler_setting == ExecutorCompilerSetting::INTERPRETED) {
      parameters.local_parameters.prism_parameters.enable_compiler = false;
    } else if (compiler_setting == ExecutorCompilerSetting::NATIVE_COMPILED) {
      parameters.local_parameters.prism_parameters.enable_compiler = true;
      parameters.local_parameters.prism_parameters.compiler_run_in_background = false;
      parameters.local_parameters.prism_parameters.compiler_use_clang = false;
    } else if (compiler_setting == ExecutorCompilerSetting::CLANG_COMPILED) {
      parameters.local_parameters.prism_parameters.enable_compiler = true;
      parameters.local_parameters.prism_parameters.compiler_run_in_background = false;
      parameters.local_parameters.prism_parameters.compiler_use_clang = true;
    }
    return parameters;
  }();
  VersionedProtocolParameters versioned_parameters;
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  SharedWorldState shared_world_state{world_state};
  TransactionExecutorType transaction_executor{chain_parameters, world_state};
  Contract test_contract = ContractLoader::LoadContract("TestContract");
  uint256 execution_gas_price = versioned_parameters.base_execution_gas_price;

  BaseTransactionExecutorTest() {
    // Create the singleton state.
    SingletonKey singleton_key;
    world_state_modifier.singleton_state.CreateValue(singleton_key).value();

    // Set a chain state snapshot.
    ExecutionChainState::Snapshot chain_state_snapshot;
    chain_state_snapshot.block_number = 1000;
    chain_state_snapshot.block_timestamp = 200000;
    chain_state_snapshot.coinbase_address = NonRandomAddress(1);
    chain_state_snapshot.block_randao_mix = 12345;
    chain_state_snapshot.block_hash_store_snapshot.current_block_being_executed =
        chain_state_snapshot.block_number;
    for (std::size_t i = chain_state_snapshot.block_number - 256;
         i < chain_state_snapshot.block_number; i++) {
      chain_state_snapshot.block_hash_store_snapshot.all_blocks_before_current_block.emplace_back(
          HashFromInt(i));
    }
    world_state.chain_state.LoadSnapshot(chain_state_snapshot);

    // Create the account for the node committee contract to receive the gas refunds.
    EXPECT(world_state_modifier.GetOrCreateAccountHandleView(
        EnshrinedContracts::kNodeCommitteeAddress));
  }

  Address CreateAccount(uint256 balance = Somi(1000)) {
    Address address = AddressFromInt(next_account_integer++);
    ice::NoOpResourceManager resource_manager;
    ExecutionAccountHandleView account_state =
        *world_state_modifier.CreateAccount(address, resource_manager);
    GenesisBalanceManager::SetGenesisBalance(*account_state, balance);
    return address;
  }

  ExecutionAccountState& GetAccountState(const Address& address) {
    return **world_state_modifier.account_state.GetReference(address);
  }

  Address CreateContractAccount(const Contract& contract) {
    // Create a normal account.
    Address contract_address = CreateAccount();
    ExecutionAccountState& account_state = GetAccountState(contract_address);

    // Add the runtime code to the blob store.
    auto contract_key = world_state.cabinet.AddContract(contract.GetRuntimeCode());

    // Make it a contract.
    account_state.SetAsContractAccount();
    account_state.contract_key = contract_key;
    return contract_address;
  }

  Address CreateTestContractAccount() {
    return CreateContractAccount(test_contract);
  }

  template <typename... Parameters>
  TransactionOwned TestContractTransaction(const Address& test_contract_address,
                                           const Address& from, const std::string& function_name,
                                           Parameters... parameters) {
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.from = from;
    transaction.to = test_contract_address;
    transaction.execution_gas_limit = 10000000;
    transaction.value = 0;
    transaction.gas_price_limit = execution_gas_price;
    transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;
    test_contract.EncodeFunctionCall(transaction.data, function_name, parameters...);

    return transaction;
  }

  TransactionOwned TestContractCreateTransaction(const Address& creator_account) {
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::CREATE_CONTRACT;
    transaction.from = creator_account;
    transaction.to = ZeroAddress();
    transaction.execution_gas_limit = 100000000;
    transaction.value = 0;
    transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;
    transaction.data = test_contract.GetDeploymentCode();
    transaction.gas_price_limit = execution_gas_price;
    return transaction;
  }

  TransactionOwned CreateContractWithZeroedBytecode(std::size_t bytecode_size) {
    // Create the transaction.
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::CREATE_CONTRACT;
    transaction.from = CreateAccount(uint256(1) << 200);
    transaction.to = CreateAccount(Somi(1000));
    transaction.value = 0;
    // Set a huge gas limit in order to be able to create any size contract.
    transaction.execution_gas_limit = kMaxPossibleGas;
    transaction.gas_price_limit = execution_gas_price;

    // Write some bytecode to return a the bytecode (just calling RETURN with two constants);
    // PUSH8 bytecode_size
    transaction.data.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH8));
    transaction.data.resize(transaction.data.size() + 8);
    std::uint64_t big_endian_bytecode_size = SwapEndian(bytecode_size);
    memcpy(&transaction.data[1], &big_endian_bytecode_size, 8);
    // PUSH1 offset (0)
    transaction.data.emplace_back(static_cast<std::uint8_t>(EVMOpCode::PUSH1));
    transaction.data.emplace_back(0);
    // RETURN
    transaction.data.emplace_back(static_cast<std::uint8_t>(EVMOpCode::RETURN));

    return transaction;
  }

  TransactionReceipt
  ExecuteTransaction(TransactionOwned transaction,
                     TransactionExecutor::ExecutionParameters execution_parameters = {}) {
    TransactionReceipt receipt;
    transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
    return receipt;
  }

private:
  std::uint64_t next_account_integer = 1000;
};

using TransactionExecutorTest = BaseTransactionExecutorTest<TransactionExecutor>;

TEST_P(TransactionExecutorTest, NativeTransfer) {
  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(100);
  transaction.gas_price_limit = this->execution_gas_price;
  transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;

  ExecutionAccountState& account_state = GetAccountState(transaction.from);
  ASSERT_EQ(account_state.GetBalance(), Somi(1000));
  ASSERT_EQ(GetAccountState(transaction.to).GetBalance(), Somi(1000));

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that balance has moved.
  ASSERT_LE(GetAccountState(transaction.from).GetBalance(), Somi(900));
  ASSERT_EQ(GetAccountState(transaction.to).GetBalance(), Somi(1100));
}

TEST_P(TransactionExecutorTest, EvmSuccessfulTransfer) {
  Address contract_account = CreateTestContractAccount();
  Address sender = CreateAccount();
  Address receiver = CreateAccount();

  // Add a transaction to set some balance for the sender.
  TransactionOwned set_balance_transaction =
      TestContractTransaction(contract_account, CreateAccount(), "set_balance", sender, Somi(500));

  // Create a transfer transaction.
  TransactionOwned transfer_transaction =
      TestContractTransaction(contract_account, sender, "transfer", receiver, Somi(100));

  // Execute the transactions.
  auto set_balance_receipt = ExecuteTransaction(set_balance_transaction);
  ASSERT_EQ(set_balance_receipt.status, TransactionStatus::SUCCESS);

  auto transfer_receipt = ExecuteTransaction(transfer_transaction);
  ASSERT_EQ(transfer_receipt.status, TransactionStatus::SUCCESS);
}

TEST_P(TransactionExecutorTest, EvmFailedTransfer) {
  Address contract_account = CreateTestContractAccount();
  Address sender = CreateAccount();
  Address receiver = CreateAccount();

  // Add a transaction to set some balance for the sender.
  TransactionOwned set_balance_transaction =
      TestContractTransaction(contract_account, CreateAccount(), "set_balance", sender, 500);

  // Create a transfer transaction for more than that balance.
  TransactionOwned transfer_transaction =
      TestContractTransaction(contract_account, sender, "transfer", receiver, 1000);

  // Execute the transactions.
  auto set_balance_receipt = ExecuteTransaction(set_balance_transaction);
  ASSERT_EQ(set_balance_receipt.status, TransactionStatus::SUCCESS);

  auto transfer_receipt = ExecuteTransaction(transfer_transaction);
  ASSERT_EQ(transfer_receipt.status, TransactionStatus::ERROR_REVERTED);
}

TEST_P(TransactionExecutorTest, EvmCreateContract) {
  // This is the account which will create the contract.
  Address creator_account = CreateAccount();

  // Create a transaction which should create the contract.
  TransactionOwned create_transaction = TestContractCreateTransaction(creator_account);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(create_transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);
  ASSERT_TRUE(receipt.created_contract_address);

  Address contract_address = *receipt.created_contract_address;

  // Then try and used this contract.
  Address sender = CreateAccount();
  Address receiver = CreateAccount();

  // Add a transaction to set some balance for the sender.
  TransactionOwned set_balance_transaction =
      TestContractTransaction(contract_address, CreateAccount(), "set_balance", sender, 500);

  // Create a transfer transaction.
  TransactionOwned transfer_transaction =
      TestContractTransaction(contract_address, sender, "transfer", receiver, 100);

  // Execute the transactions.
  auto set_balance_receipt = ExecuteTransaction(set_balance_transaction);
  ASSERT_EQ(set_balance_receipt.status, TransactionStatus::SUCCESS);

  auto transfer_receipt = ExecuteTransaction(transfer_transaction);
  ASSERT_EQ(transfer_receipt.status, TransactionStatus::SUCCESS);
}

TEST_P(TransactionExecutorTest, IncorrectNonce) {
  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.execution_gas_limit = 1000000;
  transaction.value = Somi(100);
  transaction.gas_price_limit = this->execution_gas_price;

  // Set the nonce to the correct account nonce.
  transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;

  // Execute the transaction. This must succeed.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Try and execute the transaction again with the same nonce. This should now fail.
  receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_INCORRECT_NONCE);

  // Reset the nonce to the new account nonce.
  transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;

  // This should now succeed.
  receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);
}

TEST_P(TransactionExecutorTest, NotEnoughBalanceForGasFee) {
  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.execution_gas_limit = 1000000;
  transaction.value = 0;
  transaction.gas_price_limit = this->execution_gas_price;

  const uint256& gas_price = this->versioned_parameters.base_execution_gas_price;

  // Set the sender balance to not cover the gas fee.
  TestBalanceManager::SetBalance(GetAccountState(transaction.from), gas_price * 10000);

  // Execute the transaction. This must fail.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_NOT_ENOUGH_BALANCE);
}

TEST_P(TransactionExecutorTest, NotEnoughBalanceForValue) {
  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.execution_gas_limit = 1000000;
  transaction.value = Somi(100000);
  transaction.gas_price_limit = this->execution_gas_price;

  // Set the sender balance to not cover the value (but cover the gas fee).
  TestBalanceManager::SetBalance(GetAccountState(transaction.from), Somi(1000));

  // Execute the transaction. This must fail.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_NOT_ENOUGH_BALANCE);
}

TEST_P(TransactionExecutorTest, GasPriceLimitExceeded) {
  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.execution_gas_limit = 1000000;
  transaction.value = Somi(100000);
  transaction.gas_price_limit = this->execution_gas_price - 1;

  TestBalanceManager::SetBalance(GetAccountState(transaction.from), Somi(1000000));

  // Execute the transaction. This must fail.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_GAS_PRICE_LIMIT_EXCEEDED);
}

TEST_P(TransactionExecutorTest, ContractCreationWithoutEnoughGas) {
  // Create a transaction to create a contract with some init code, but with the gas limit set only
  // to the base transaction fee.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::CREATE_CONTRACT;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.value = 0;
  transaction.data = test_contract.GetDeploymentCode();
  transaction.execution_gas_limit = transaction.GetBaseExecutionGasFee(
      chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters());
  transaction.gas_price_limit = this->execution_gas_price;

  // Execute the transaction. This must fail.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_REVERTED);

  // But the created contract address must be set.
  ASSERT_TRUE(receipt.created_contract_address);
}

TEST_P(TransactionExecutorTest, ContractCreationWithRevertion) {
  // Create a transaction to create a contract with some init code which ends up reverting.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::CREATE_CONTRACT;
  transaction.from = CreateAccount(Somi(1000));
  transaction.to = CreateAccount(Somi(1000));
  transaction.execution_gas_limit = 1000000;
  transaction.value = 0;
  transaction.data = {static_cast<std::uint8_t>(EVMOpCode::INVALID)};
  transaction.gas_price_limit = this->execution_gas_price;

  // Execute the transaction. This must fail.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_REVERTED);

  // But the created contract address must be set.
  ASSERT_TRUE(receipt.created_contract_address);
}

TEST_P(TransactionExecutorTest, ContractCreatingContract) {
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create a transaction to call testContractCreation.
  TransactionOwned transaction =
      TestContractTransaction(contract_account, sender_account, "testContractCreation");

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 4);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using WorkOutput = std::tuple<std::string, uint256>;

  ContextInfo ctx_parent;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, ctx_parent));
  {
    const auto& [origin, sender, target, value] = ctx_parent;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, sender_account);
    ASSERT_EQ(target, contract_account);
    ASSERT_EQ(value, 0);
  }

  Address child_address = receipt.logs[1].address;
  ContextInfo ctx_child_constructor;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_child_constructor));
  {
    const auto& [origin, sender, target, value] = ctx_child_constructor;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, child_address);
    ASSERT_EQ(value, 0);
  }

  ASSERT_EQ(receipt.logs[2].address, child_address);
  ContextInfo ctx_child_call;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[2].data, ctx_child_call));
  {
    const auto& [origin, sender, target, value] = ctx_child_call;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, child_address);
    ASSERT_EQ(value, 0);
  }

  WorkOutput child_work;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[3].data, child_work));
  {
    const auto& [name, output] = child_work;
    ASSERT_EQ(name, "Contract A");
    ASSERT_EQ(output, 3);
  }
}

TEST_P(TransactionExecutorTest, ContractCreatingContractSalted) {
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create a transaction to call testSaltedContractCreation.
  uint256 created_contract_address_salt = 10;
  TransactionOwned transaction =
      TestContractTransaction(contract_account, sender_account, "testSaltedContractCreation",
                              created_contract_address_salt);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 4);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using WorkOutput = std::tuple<std::string, uint256>;

  ContextInfo ctx_parent;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, ctx_parent));
  {
    const auto& [origin, sender, target, value] = ctx_parent;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, sender_account);
    ASSERT_EQ(target, contract_account);
    ASSERT_EQ(value, 0);
  }

  Address created_contract_address = receipt.logs[1].address;

  // Match the contract constructor argument with the test case `testSaltedContractCreation()` in
  // `TestContract.sol`.
  Contract created_contract = ContractLoader::LoadContract("TestContractCreationInner");
  std::string constructor_arg_1 = "Contract A";
  std::vector<std::uint8_t> created_contract_init_code =
      created_contract.GetDeploymentCode(constructor_arg_1);

  // The created constract must have a deterministic address based on its init_code, constructor
  // arguments, and the given salt.
  ASSERT_EQ(created_contract_address,
            CreateContractAddressSalted(contract_account, created_contract_address_salt,
                                        Keccak256::HashData(created_contract_init_code)));

  ContextInfo ctx_child_constructor;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_child_constructor));
  {
    const auto& [origin, sender, target, value] = ctx_child_constructor;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, created_contract_address);
    ASSERT_EQ(value, 0);
  }

  ASSERT_EQ(receipt.logs[2].address, created_contract_address);
  ContextInfo ctx_created_contract_call;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[2].data, ctx_created_contract_call));
  {
    const auto& [origin, sender, target, value] = ctx_created_contract_call;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, created_contract_address);
    ASSERT_EQ(value, 0);
  }

  WorkOutput created_contract_work;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[3].data, created_contract_work));
  {
    const auto& [name, output] = created_contract_work;
    ASSERT_EQ(name, "Contract A");
    ASSERT_EQ(output, 3);
  }
}

TEST_P(TransactionExecutorTest, StaticCall) {
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create and deploy the TestCallee contract.
  Contract callee_contract = ContractLoader::LoadContract("TestCallee");
  Address callee_contract_address = CreateContractAccount(callee_contract);

  // Create a transaction to call testStaticCall.
  TransactionOwned transaction = TestContractTransaction(contract_account, sender_account,
                                                         "testStaticCall", callee_contract_address);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 2);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using CallResult = std::tuple<uint256>;

  ASSERT_EQ(receipt.logs[0].address, contract_account);
  CallResult call_result;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, call_result));
  {
    const auto& [result] = call_result;
    ASSERT_EQ(result, 1);
  }

  ASSERT_EQ(receipt.logs[1].address, contract_account);
  ContextInfo ctx_static_call;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_static_call));
  {
    const auto& [origin, sender, target, value] = ctx_static_call;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, callee_contract_address);
    ASSERT_EQ(value, 0);
  }
}

TEST_P(TransactionExecutorTest, DelegateCallContext) {
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create and deploy the TestCallee contract.
  Contract callee_contract = ContractLoader::LoadContract("TestCallee");
  Address callee_contract_address = CreateContractAccount(callee_contract);

  // Create a transaction to call testDelegateCall.
  TransactionOwned transaction = TestContractTransaction(
      contract_account, sender_account, "testDelegateCall", callee_contract_address);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 2);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using CallResult = std::tuple<uint256>;

  ASSERT_EQ(receipt.logs[0].address, contract_account);
  CallResult call_result;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, call_result));
  {
    const auto& [result] = call_result;
    ASSERT_EQ(result, 1);
  }

  ASSERT_EQ(receipt.logs[1].address, contract_account);
  ContextInfo ctx_static_call;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_static_call));
  {
    const auto& [origin, sender, target, value] = ctx_static_call;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, sender_account);
    ASSERT_EQ(target, contract_account);
    ASSERT_EQ(value, 0);
  }
}

TEST_P(TransactionExecutorTest, BlockData) {
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create a transaction to call testBlockData.
  TransactionOwned transaction =
      TestContractTransaction(contract_account, sender_account, "testBlockData");

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 1);

  using BlockData = std::tuple<uint256, uint256, uint256, uint256, Address, Hash>;

  ASSERT_EQ(receipt.logs[0].address, contract_account);
  BlockData block_data;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, block_data));
  {
    const auto& [block_number, timestamp, execution_gas_limit, randao_mix, coinbase,
                 previous_block_hash] = block_data;
    ASSERT_EQ(block_number, world_state.chain_state.BlockNumber());
    // The contract receives the timestamp in seconds.
    ASSERT_EQ(timestamp, world_state.chain_state.Timestamp() / 1000);
    ASSERT_EQ(execution_gas_limit,
              chain_parameters.protocol_parameters.maximum_execution_gas_per_consensus_block);
    ASSERT_EQ(randao_mix, world_state.chain_state.RANDAOMix());
    ASSERT_EQ(coinbase, world_state.chain_state.CoinbaseAddress());
    ASSERT_EQ(previous_block_hash,
              world_state.chain_state.BlockHash(block_number.To64BitUnsafe() - 1));
  }
}

TEST_P(TransactionExecutorTest, SelfDestructSameTransaction) {
  // Test case:
  // - Start transaction
  // - CREATE contract A
  // - CREATE contract B
  // - SELFDESTRUCT contract A, to beneficiary X
  // - End transaction
  //
  // Expect:
  // - Contract A to be destroyed
  // - Contract B to be committed
  // - Account X to receive the full balance of account A
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create the address which receives the balance of the destroyed contract
  Address beneficiary_address = CreateAccount(0);
  uint256 destroyed_contract_value = 1000;

  // Create a transaction to call testContractSelfDestruct.
  TransactionOwned transaction =
      TestContractTransaction(contract_account, sender_account, "testContractSelfDestruct",
                              beneficiary_address, destroyed_contract_value);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 3);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using ContractDestructionContext = std::tuple<Address, uint256>;

  Address destroyed_contract_address = receipt.logs[0].address;
  ContextInfo ctx_destroyed_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, ctx_destroyed_contract));
  {
    const auto& [origin, sender, target, value] = ctx_destroyed_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, destroyed_contract_address);
    ASSERT_EQ(value, destroyed_contract_value);
  }

  Address survivor_contract_address = receipt.logs[1].address;
  ContextInfo ctx_survivor_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_survivor_contract));
  {
    const auto& [origin, sender, target, value] = ctx_survivor_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, survivor_contract_address);
    ASSERT_EQ(value, 0);
  }

  ContractDestructionContext ctx_contract_destruction;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[2].data, ctx_contract_destruction));
  {
    const auto& [beneficiary, balance] = ctx_contract_destruction;
    ASSERT_EQ(beneficiary, beneficiary_address);
    ASSERT_EQ(balance, destroyed_contract_value);
  }

  // The destroyed contract must not have been committed, therefore its account will not have a
  // contract key.
  auto destroyed_contract_account =
      *world_state_modifier.account_state.GetReference(destroyed_contract_address);
  Optional<cabinet::Cabinet::ContractKey> destroyed_contract_key =
      destroyed_contract_account->GetContractKey();
  RELEASE_ASSERT(!destroyed_contract_key.has_value());

  // The survivor contract must be committed, and must have a contract key.
  auto survivor_contract_account =
      *world_state_modifier.account_state.GetReference(survivor_contract_address);
  Optional<cabinet::Cabinet::ContractKey> survivor_contract_key =
      survivor_contract_account->GetContractKey();
  RELEASE_ASSERT(survivor_contract_key.has_value());

  // The contract which called self destruct must have drained its balance.
  ASSERT_EQ(destroyed_contract_account->GetBalance(), 0);
  // The contract which called self destruct must be non-active.
  ASSERT_EQ(destroyed_contract_account->IsEmpty(), true);

  // And the beneficiary must have received it
  auto beneficiary_account = *world_state_modifier.account_state.GetReference(beneficiary_address);
  ASSERT_EQ(beneficiary_account->GetBalance(), destroyed_contract_value);
}

TEST_P(TransactionExecutorTest, SelfDestructSameTransactionSelfBeneficiary) {
  // Test case:
  // - Start transaction
  // - CREATE contract A
  // - SELFDESTRUCT contract A, to beneficiary A
  // - End transaction
  //
  // Expect:
  // - Contract A to be destroyed
  // - Balance of Account A to be burned
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // The balance of the destroyed contract.
  uint256 destroyed_contract_value = 1000;

  // Create a transaction to call testContractSelfDestructWithSelfBeneficiary.
  TransactionOwned transaction = TestContractTransaction(
      contract_account, sender_account, "testContractSelfDestructWithSelfBeneficiary",
      destroyed_contract_value);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 2);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using ContractDestructionContext = std::tuple<Address, uint256>;

  Address destroyed_contract_address = receipt.logs[0].address;
  ContextInfo ctx_destroyed_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, ctx_destroyed_contract));
  {
    const auto& [origin, sender, target, value] = ctx_destroyed_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, destroyed_contract_address);
    ASSERT_EQ(value, destroyed_contract_value);
  }

  ContractDestructionContext ctx_contract_destruction;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_contract_destruction));
  {
    const auto& [beneficiary, balance] = ctx_contract_destruction;
    ASSERT_EQ(beneficiary, destroyed_contract_address);
    ASSERT_EQ(balance, destroyed_contract_value);
  }

  {
    // The destroyed contract must not have been committed, therefore its account will not have a
    // contract key.
    auto created_contract_account =
        *world_state_modifier.account_state.GetReference(destroyed_contract_address);
    Optional<cabinet::Cabinet::ContractKey> created_contract_key =
        created_contract_account->GetContractKey();
    ASSERT_TRUE(!created_contract_key.has_value());

    // The contract account which called self destruct must have burned its balance.
    ASSERT_EQ(created_contract_account->GetBalance(), 0);
  }
}

TEST_P(TransactionExecutorTest, SelfDestructSameTransactionReuseAddress) {
  // Test case:
  // - Start transaction
  // - CREATE2 contract A to address P
  // - SELFDESTRUCT contract A, to beneficiary X
  // - CREATE2 contract B to address P
  // - End transaction
  //
  // Expect:
  // - Contract B be created successfully
  // - Account X to receive the full balance of account A
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // The address which receives the balance of the destroyed contract
  Address beneficiary_address = CreateAccount(0);
  uint256 destroyed_contract_value = 1000;

  // The created constract must have a deterministic address based on its init_code, constructor
  // arguments, and the given salt.
  uint256 created_contract_address_salt = 10;

  // The contract value given to contract B.
  uint256 second_contract_value = 500;

  // Create a transaction to call testContractSelfDestructReuseAddress.
  TransactionOwned transaction = TestContractTransaction(
      contract_account, sender_account, "testContractSelfDestructReuseAddress", beneficiary_address,
      created_contract_address_salt, destroyed_contract_value, second_contract_value);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 3);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using ContractDestructionContext = std::tuple<Address, uint256>;

  Address created_contract_address = receipt.logs[0].address;
  ContextInfo ctx_destroyed_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, ctx_destroyed_contract));
  {
    const auto& [origin, sender, target, value] = ctx_destroyed_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, created_contract_address);
    ASSERT_EQ(value, destroyed_contract_value);
  }

  ContractDestructionContext ctx_contract_destruction;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, ctx_contract_destruction));
  {
    const auto& [beneficiary, balance] = ctx_contract_destruction;
    ASSERT_EQ(beneficiary, beneficiary_address);
    ASSERT_EQ(balance, destroyed_contract_value);
  }

  Address second_contract_address = receipt.logs[2].address;
  ContextInfo ctx_second_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[2].data, ctx_second_contract));
  {
    const auto& [origin, sender, target, value] = ctx_second_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, second_contract_address);
    ASSERT_EQ(value, second_contract_value);
  }

  {
    // The new contract account must have the expected new balance.
    auto created_contract_account =
        *world_state_modifier.account_state.GetReference(second_contract_address);
    ASSERT_EQ(created_contract_account->GetBalance(), second_contract_value);
  }

  {
    // The beneficiary account must have received the first contract's balance.
    auto beneficiary_account =
        *world_state_modifier.account_state.GetReference(beneficiary_address);
    ASSERT_EQ(beneficiary_account->GetBalance(), destroyed_contract_value);
  }
}

TEST_P(TransactionExecutorTest, SelfDestructDifferentTransaction) {
  // Test case:
  // - Start transaction
  // - CREATE contract A
  // - End transaction
  // - Start transaction
  // - SELFDESTRUCT contract A, to beneficiary X
  // - End transaction
  //
  // Expect:
  // - Contract A to not be destroyed
  // - Account X to receive the full balance of account A

  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // The address which receives the balance of the destroyed contract
  Address beneficiary_address = CreateAccount(0);
  uint256 destroyed_contract_value = 1000;

  // Create a transaction to call testContractCreationWithValue.
  TransactionOwned create_transaction = TestContractTransaction(
      contract_account, sender_account, "testContractCreationWithValue", destroyed_contract_value);

  // Execute the transaction.
  auto create_receipt = ExecuteTransaction(create_transaction);
  ASSERT_EQ(create_receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(create_receipt.logs.size(), 4);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;

  ContextInfo ctx_creator_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(create_receipt.logs[0].data, ctx_creator_contract));
  {
    const auto& [origin, sender, target, value] = ctx_creator_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, sender_account);
    ASSERT_EQ(target, contract_account);
    ASSERT_EQ(value, 0);
  }

  Address created_contract_address = create_receipt.logs[1].address;
  ContextInfo ctx_created_contract;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(create_receipt.logs[1].data, ctx_created_contract));
  {
    const auto& [origin, sender, target, value] = ctx_created_contract;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, contract_account);
    ASSERT_EQ(target, created_contract_address);
    ASSERT_EQ(value, destroyed_contract_value);
  }

  // Then create a transaction to destroy this new contract.
  Contract created_contract = ContractLoader::LoadContract("TestContractCreationInner");
  TransactionOwned destroy_transaction;
  destroy_transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  destroy_transaction.from = sender_account;
  destroy_transaction.to = created_contract_address;
  destroy_transaction.execution_gas_limit = 1000000;
  destroy_transaction.value = 0;
  destroy_transaction.gas_price_limit = this->execution_gas_price;
  destroy_transaction.nonce = GetAccountState(destroy_transaction.from).account_transaction_nonce;
  created_contract.EncodeFunctionCall(destroy_transaction.data, "selfDestruct",
                                      beneficiary_address);

  // Execute the transaction.
  auto destroy_receipt = ExecuteTransaction(destroy_transaction);
  ASSERT_EQ(create_receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(destroy_receipt.logs.size(), 1);

  using ContractDestructionContext = std::tuple<Address, uint256>;

  ASSERT_EQ(created_contract_address, destroy_receipt.logs[0].address);
  ContractDestructionContext ctx_contract_destruction;
  ASSERT_TRUE(
      SolidityABIDecoding::DecodeValue(destroy_receipt.logs[0].data, ctx_contract_destruction));
  {
    const auto& [beneficiary, balance] = ctx_contract_destruction;
    ASSERT_EQ(beneficiary, beneficiary_address);
    ASSERT_EQ(balance, destroyed_contract_value);
  }

  // The contract must not have been destroyed since it's already been committed, hence the contract
  // key for the account must still exist.
  auto created_contract_account =
      *world_state_modifier.account_state.GetReference(created_contract_address);
  Optional<cabinet::Cabinet::ContractKey> created_contract_key =
      created_contract_account->GetContractKey();
  RELEASE_ASSERT(created_contract_key.has_value());

  // The contract which called self destruct must have drained its balance.
  ASSERT_EQ(created_contract_account->GetBalance(), 0);

  // And the beneficiary must have received it
  auto beneficiary_account = *world_state_modifier.account_state.GetReference(beneficiary_address);
  ASSERT_EQ(beneficiary_account->GetBalance(), destroyed_contract_value);
}

TEST_P(TransactionExecutorTest, CallGasLimit) {
  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create and deploy the TestCallee contract.
  Contract callee_contract = ContractLoader::LoadContract("TestCallee");
  Address callee_contract_address = CreateContractAccount(callee_contract);

  // Create a transaction to call callee contract with 0 gas limit.
  TransactionOwned transaction = TestContractTransaction(
      contract_account, sender_account, "testCallGasLimit", callee_contract_address, 0);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);

  // We expect the transaction to succeed despite the called function reverting.
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 1);

  using CallResult = std::tuple<uint256>;

  ASSERT_EQ(receipt.logs[0].address, contract_account);
  CallResult call_result;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, call_result));
  {
    const auto& [result] = call_result;
    // The called function must fail due to running out of gas.
    ASSERT_EQ(result, 0);
  }
}

TEST_P(TransactionExecutorTest, RealTransactionUnknownSender) {
  const Address receiver = CreateAccount();

  // Create a transfer transaction with an unknown sender
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = AddressFromInt(static_cast<std::uint64_t>(-1));
  transaction.to = receiver;
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(750);
  transaction.gas_price_limit = this->execution_gas_price;
  transaction.nonce = 0;

  // Setup execution parameters
  TransactionExecutor::ExecutionParameters execution_parameters;

  // Execute the transaction, this should fail.
  auto receipt1 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt1.status, TransactionStatus::ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST);
}

TEST_P(TransactionExecutorTest, SimulatedTransactionUnknownSender) {
  const Address receiver = CreateAccount();

  // Create a transfer transaction with an unknown sender
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = AddressFromInt(static_cast<std::uint64_t>(-1));
  transaction.to = receiver;
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(750);
  transaction.gas_price_limit = this->execution_gas_price;
  transaction.nonce = 0;

  // Setup execution parameters
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.should_simulate = true;

  // Simulate the transaction, this should fail but not because of an unknown sender
  auto receipt1 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt1.status, TransactionStatus::ERROR_NOT_ENOUGH_BALANCE);
}

TEST_P(TransactionExecutorTest, SimulatedTransactionWithBalanceOverride) {
  const Address sender = CreateAccount(Somi(500));
  const Address receiver = CreateAccount();

  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = sender;
  transaction.to = receiver;
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(750);
  transaction.gas_price_limit = this->execution_gas_price;
  transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;

  // Setup execution parameters
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.should_simulate = true;

  // Simulate the transaction, this should fail.
  auto receipt1 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt1.status, TransactionStatus::ERROR_NOT_ENOUGH_BALANCE);

  // Now override the balance of the sender.
  SimulatorStateOverrides state_overrides;
  SimulatorAccountStateOverrides sender_state_override;
  sender_state_override.balance.emplace(Somi(1000));
  state_overrides.account_state_overrides.emplace(sender, sender_state_override);
  execution_parameters.simulator_state_overrides.emplace(state_overrides);

  // Simulate the transaction again, this should now succeed.
  auto receipt2 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt2.status, TransactionStatus::SUCCESS);
}

TEST_P(TransactionExecutorTest, SimulatedTransactionWithNonceOverride) {
  const Address sender = CreateAccount(Somi(1000));
  const Address receiver = CreateAccount();

  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = sender;
  transaction.to = receiver;
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(100);
  transaction.gas_price_limit = this->execution_gas_price;
  transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;

  // Setup execution parameters
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.should_simulate = true;

  // Simulate the transaction, this should succeed.
  auto receipt1 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt1.status, TransactionStatus::SUCCESS);

  // Now override the nonce of the sender
  SimulatorStateOverrides state_overrides;
  SimulatorAccountStateOverrides sender_state_override;
  sender_state_override.nonce.emplace(10);
  state_overrides.account_state_overrides.emplace(sender, sender_state_override);
  execution_parameters.simulator_state_overrides.emplace(state_overrides);

  // Simulate the transaction again, this should now fail as the nonce is invalid.
  auto receipt2 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt2.status, TransactionStatus::ERROR_INCORRECT_NONCE);
}

TEST_P(TransactionExecutorTest, SimulatedTransactionWithCodeOverride) {
  const Address sender = CreateAccount(Somi(1000));
  const Address receiver = CreateAccount();

  // Create a transfer transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.from = sender;
  transaction.to = receiver;
  transaction.execution_gas_limit = 100000;
  transaction.value = Somi(100);
  transaction.gas_price_limit = this->execution_gas_price;
  transaction.nonce = GetAccountState(transaction.from).account_transaction_nonce;

  // Setup execution parameters to enable simulation.
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.should_simulate = true;

  // Simulate the transaction, this should succeed (as there is no code to execute).
  auto receipt1 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt1.status, TransactionStatus::SUCCESS);

  // Now override the code of the target/receiver to a single REVERT op.
  SimulatorStateOverrides state_overrides;
  SimulatorAccountStateOverrides receiver_state_override;
  std::vector<std::uint8_t> code = {static_cast<std::uint8_t>(EVMOpCode::REVERT)};
  receiver_state_override.code.emplace(code);
  state_overrides.account_state_overrides.emplace(receiver, receiver_state_override);
  execution_parameters.simulator_state_overrides.emplace(state_overrides);

  // Simulate the transaction again, this should now fail after hitting the REVERT op.
  auto receipt2 = ExecuteTransaction(transaction, execution_parameters);
  ASSERT_EQ(receipt2.status, TransactionStatus::ERROR_REVERTED);
}

TEST_P(TransactionExecutorTest, SimulatedTransactionWithStateOverride) {
  Address contract_account = CreateTestContractAccount();
  Address sender = CreateAccount();
  Address receiver = CreateAccount();

  // Add a transaction to set some balance for the sender.
  TransactionOwned set_balance_transaction =
      TestContractTransaction(contract_account, CreateAccount(), "set_balance", sender, Somi(500));

  // Execute the set_balance transaction.
  auto set_balance_receipt = ExecuteTransaction(set_balance_transaction);
  ASSERT_EQ(set_balance_receipt.status, TransactionStatus::SUCCESS);

  // Setup execution parameters to enable simulation.
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.should_simulate = true;

  // Create a transfer transaction.
  TransactionOwned transfer_transaction =
      TestContractTransaction(contract_account, sender, "transfer", receiver, Somi(100));

  // Simulate the transfer, this should succeed.
  auto transfer_receipt1 = ExecuteTransaction(transfer_transaction, execution_parameters);
  ASSERT_EQ(transfer_receipt1.status, TransactionStatus::SUCCESS);

  // Now override the contract state to reset everything to zero.
  SimulatorStateOverrides state_overrides;
  SimulatorAccountStateOverrides& contract_state_override =
      state_overrides.account_state_overrides
          .emplace(contract_account, SimulatorAccountStateOverrides{})
          .first->second;
  contract_state_override.clear_state = true;
  execution_parameters.simulator_state_overrides.emplace(state_overrides);

  // Simulate the transfer, this should now fail.
  auto transfer_receipt2 = ExecuteTransaction(transfer_transaction, execution_parameters);
  ASSERT_EQ(transfer_receipt2.status, TransactionStatus::ERROR_REVERTED);

  // Now override the balance itself to be enough for the transfer again.
  std::vector<std::uint8_t> state_key_pre_hash;
  uint256 sender_balance_state_key = CalculateSolidityMappingStorageSlot(1, sender);
  contract_state_override.state.emplace(sender_balance_state_key, Somi(300));

  // Simulate the transfer again, this should now succeed.
  auto transfer_receipt3 = ExecuteTransaction(transfer_transaction, execution_parameters);
  ASSERT_EQ(transfer_receipt3.status, TransactionStatus::SUCCESS);
}

TEST_P(TransactionExecutorTest, HistoricalReaderExecution) {
  // Set the balance on some accounts.
  Address contract_account = CreateTestContractAccount();
  for (std::size_t i = 0; i < 20; i++) {
    TransactionOwned set_balance_transaction = TestContractTransaction(
        contract_account, CreateAccount(), "set_balance", AddressFromInt(i), Somi(500));
    ASSERT_EQ(ExecuteTransaction(set_balance_transaction).status, TransactionStatus::SUCCESS);
  }

  // Create a storage database.
  StorageDatabase storage_database{NewTestWorkDir("executor"), {}};

  // Then take a world snapshot.
  Hash state_snapshot = world_state.TakeSnapshot(storage_database);

  // Then create a historical reader.
  auto historical_reader = shared_world_state.CreateHistoricalReader(storage_database);

  // And load this snapshot.
  EXPECT(historical_reader->ResetToSnapshot(0, state_snapshot));

  // Then create a transaction executor using this historical reader.
  TransactionExecutor historical_transaction_executor{chain_parameters, *historical_reader};

  // And get the balances of those accounts using the reader.
  for (std::size_t i = 0; i < 20; i++) {
    TransactionOwned get_balance_transaction = TestContractTransaction(
        contract_account, CreateAccount(), "get_balance", AddressFromInt(i));
    std::vector<std::uint8_t> output;
    TransactionExecutor::ExecutionParameters execution_parameters;
    execution_parameters.return_data = output;
    ASSERT_EQ(ExecuteTransaction(get_balance_transaction, execution_parameters).status,
              TransactionStatus::SUCCESS);
    uint256 balance;
    ASSERT_TRUE(SolidityABIDecoding::DecodeValue(output, balance));
    ASSERT_EQ(balance, Somi(500));
  }
}

// The GasTestTransactionExecutor hooks to the call logic of the TransactionExecutor to check that
// subcontexts fail correctly due to insufficient gas. This must be checked internally as a reverted
// callee context does not necessarily revert the caller context.
struct GasTestTransactionExecutor : public TransactionExecutor {
  struct TestParameters {
    // The expected call request type.
    EvmCallFrameRequest::Type expected_call_request_type = EvmCallFrameRequest::Type::CALL;

    // Whether to drain the caller remaining gas before the execution of the call.
    bool should_drain_gas_for_call = false;

    // The expected outcome of the call.
    bool expected_call_success = true;
  };

  GasTestTransactionExecutor(const ChainParameters& chain_parameters, WorldState& world_state)
  : TransactionExecutor{chain_parameters, world_state} {}

  virtual EvmCallFrameResult
  HostInterfaceCall(const EvmCallFrameRequest& request,
                    ExecutionResourceManager& resource_manager) override {
    // Check that this is the request type we expect.
    RELEASE_ASSERT(request.GetType() == test_parameters.expected_call_request_type);

    std::uint64_t gas_before_drain = resource_manager.GetGasRemaining();
    if (test_parameters.should_drain_gas_for_call) {
      // Drain the gas of the caller context before executing the call.
      resource_manager.SetGasRemaining(0);
    }

    // Execute the transaction via the TransactionExecutor and assert that the result is expected.
    auto result = TransactionExecutor::HostInterfaceCall(request, resource_manager);
    RELEASE_ASSERT(result.status == EvmExecutionStatus::SUCCESS ==
                   test_parameters.expected_call_success);

    if (test_parameters.should_drain_gas_for_call) {
      // And return the caller gas, so the caller context may complete successfully.
      resource_manager.SetGasRemaining(gas_before_drain);
    }

    return result;
  }

  void SetTestParameter(TestParameters in_test_parameters) {
    test_parameters = in_test_parameters;
  }

private:
  TestParameters test_parameters;
};

using TransactionExecutorGasTest = BaseTransactionExecutorTest<GasTestTransactionExecutor>;

TEST_P(TransactionExecutorGasTest, CallWithInsufficientGas) {
  GasTestTransactionExecutor::TestParameters gas_test_parameter;
  gas_test_parameter.expected_call_request_type = EvmCallFrameRequest::Type::CALL;
  // Drain the caller gas before completing the CALL request.
  gas_test_parameter.should_drain_gas_for_call = true;
  // The CALL context should revert, but the transaction should still succeed.
  gas_test_parameter.expected_call_success = false;

  transaction_executor.SetTestParameter(gas_test_parameter);

  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create and deploy the TestCallee contract.
  Contract callee_contract = ContractLoader::LoadContract("TestCallee");
  Address callee_contract_address = CreateContractAccount(callee_contract);

  // Create a transaction to call callee contract with a high gas limit.
  TransactionOwned transaction = TestContractTransaction(
      contract_account, sender_account, "testCallGasLimit", callee_contract_address, 5000000);

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);

  // The called transaction is expected to succeed despite the called function reverting.
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 1);

  using CallResult = std::tuple<uint256>;

  ASSERT_EQ(receipt.logs[0].address, contract_account);
  CallResult call_result;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, call_result));
  {
    const auto& [result] = call_result;
    // The called function must fail due to running out of gas.
    ASSERT_EQ(result, 0);
  }
}

TEST_P(TransactionExecutorGasTest, ContractCreatingContract) {
  GasTestTransactionExecutor::TestParameters gas_test_parameter;
  gas_test_parameter.expected_call_request_type = EvmCallFrameRequest::Type::CREATE_CONTRACT;
  // Drain the caller gas before completing the CREATE request.
  gas_test_parameter.should_drain_gas_for_call = true;
  // The CREATE must fail, but the transaction should still succeed.
  gas_test_parameter.expected_call_success = false;

  transaction_executor.SetTestParameter(gas_test_parameter);

  Address contract_account = CreateTestContractAccount();
  Address sender_account = CreateAccount();

  // Create a transaction to call testContractCreation.
  TransactionOwned transaction =
      TestContractTransaction(contract_account, sender_account, "testContractCreation");

  // Execute the transaction.
  auto receipt = ExecuteTransaction(transaction);

  // The called transaction is expected to succeed despite contract creation failing.
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);

  // Assert that logs are as expected.
  ASSERT_EQ(receipt.logs.size(), 2);

  using ContextInfo = std::tuple<Address, Address, Address, uint256>;
  using CallResult = std::tuple<uint256>;

  ContextInfo ctx_parent;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[0].data, ctx_parent));
  {
    const auto& [origin, sender, target, value] = ctx_parent;
    ASSERT_EQ(origin, sender_account);
    ASSERT_EQ(sender, sender_account);
    ASSERT_EQ(target, contract_account);
    ASSERT_EQ(value, 0);
  }

  CallResult call_result;
  ASSERT_TRUE(SolidityABIDecoding::DecodeValue(receipt.logs[1].data, call_result));
  {
    const auto& [result] = call_result;
    // The contract creation must fail due to running out of gas.
    ASSERT_EQ(result, 0);
  }
}

TEST_P(TransactionExecutorGasTest, CreatedContractTooLarge) {
  // Create a transaction to create a contract with some init code that returns a contract which is
  // too large to be created.
  //
  // Create the bytecode as just over the contract size limit.
  std::uint64_t kBytecodeSize =
      chain_parameters.protocol_parameters.maximum_contract_bytecode_size + 1;
  TransactionOwned transaction = CreateContractWithZeroedBytecode(kBytecodeSize);

  // Execute the transaction. This must fail.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::ERROR_REVERTED);

  // But the created contract address must be set.
  ASSERT_TRUE(receipt.created_contract_address);
}

TEST_P(TransactionExecutorGasTest, CreatedContractOnSizeLimit) {
  // Create a transaction to create a contract with some init code that returns a contract which is
  // the largest allowed to be created.
  std::uint64_t kBytecodeSize = chain_parameters.protocol_parameters.maximum_contract_bytecode_size;
  TransactionOwned transaction = CreateContractWithZeroedBytecode(kBytecodeSize);

  // Execute the transaction. This must succeed.
  auto receipt = ExecuteTransaction(transaction);
  ASSERT_EQ(receipt.status, TransactionStatus::SUCCESS);
}

INSTANTIATE_TEST_SUITE_P(TransactionExecutorTest, TransactionExecutorTest,
                         testing::Values(ExecutorCompilerSetting::INTERPRETED,
                                         ExecutorCompilerSetting::NATIVE_COMPILED));

INSTANTIATE_TEST_SUITE_P(TransactionExecutorGasTest, TransactionExecutorGasTest,
                         testing::Values(ExecutorCompilerSetting::INTERPRETED,
                                         ExecutorCompilerSetting::NATIVE_COMPILED));
