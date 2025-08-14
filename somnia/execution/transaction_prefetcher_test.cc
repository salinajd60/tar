#include "somnia/execution/transaction_prefetcher.h"

#include "evm_execution_environment.h"
#include "somnia/contracts/contract_loader.h"
#include "somnia/test/common.h"
#include "transaction_executor.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <limits>

using namespace somnia;

struct TransactionPrefetcherTest : public testing::Test, public EvmHostInterface {
  ChainParameters chain_parameters{};
  WorldState world_state{chain_parameters};
  WorldStateSimulator world_state_simulator{world_state};
  WorldStateModifier world_state_modifier{world_state_simulator};
  TransientStorage transient_storage;
  ExecutionResourceManager resource_manager{1000000, chain_parameters};
  TransactionExecutor transaction_executor{chain_parameters, world_state};
  Contract contract = ContractLoader::LoadContract("TestToken");
  Address contract_address = NonRandomAddress(0);
  Optional<ExecutionStagedContractHandle> contract_cabinet_handle;
  AccountId contract_account_id;

  std::size_t next_account_seed = 1;
  Address deployer_address;

  TransactionPrefetcherTest() {
    // Create the singleton state.
    SingletonKey singleton_key;
    world_state.singleton_state.CreateValue(singleton_key).value();

    // Create the deployer account.
    deployer_address = CreateAccount(Somi(1000));

    // Deploy the ERC-20 test token using the sender account.
    transaction_executor.DeployEnshrinedContract(deployer_address, contract_address,
                                                 contract.GetDeploymentCode());

    // Then pull out the contract account ID.
    ExecutionAccountState& contract_account =
        **world_state.account_state.GetReference(contract_address);
    contract_account_id = contract_account.account_id;

    // And the cabinet handle.
    contract_cabinet_handle.emplace(world_state.GetContractHandle(contract_account));
  }

  virtual EvmCallFrameResult
  HostInterfaceCall(const EvmCallFrameRequest& request,
                    ExecutionResourceManager& resource_manager) override {
    RELEASE_ASSERT(false);
    return EvmExecutionStatus::SUCCESS;
  }

  virtual void AppendTransactionLog(struct EvmExecutionEnvironment& execution_environment,
                                    ByteSpanConst log_data,
                                    const Span<const Hash> topics) override {}

  virtual void QueueContractDestructAtEndOfTransaction(const Address& contract_address) override {}

  Address CreateAccount(uint256 balance) {
    Address address = NonRandomAddress(next_account_seed++);
    ice::NoOpResourceManager resource_manager;
    ExecutionAccountHandleView account_state =
        *world_state.CreateAccount(address, resource_manager);
    TestBalanceManager::SetBalance(*account_state, balance);
    return address;
  }

  TransactionOwned CreateTransferTransaction(Address sender_address, Address receiver_address) {
    TransactionOwned transaction;
    transaction.from = sender_address;
    transaction.to = contract_address;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.execution_gas_limit = 10000000;
    transaction.nonce = 0;
    transaction.value = 0;
    contract.EncodeFunctionCall(transaction.data, "transfer", receiver_address,
                                static_cast<uint256>(100));
    return transaction;
  }

  void ExecuteTransaction(const TransactionOwned& transaction) {
    // Reset the access log and the transient storage.
    world_state_modifier.ResetAll();
    transient_storage.Reset();

    // Setup the transaction.
    EvmCallFrameRequest request =
        EvmCallFrameRequest::CallRequest(transaction.from, transaction.from, contract_address,
                                         transaction.data, transaction.value, false);
    EvmExecutionEnvironment execution_environment{chain_parameters, *this};
    ExecutionResourceManager resource_manager{transaction.execution_gas_limit, chain_parameters};
    execution_environment.SetupExecution(world_state_modifier, transient_storage, contract_address,
                                         contract_account_id, request, resource_manager,
                                         *contract_cabinet_handle);

    // Execute call frame.
    EvmInterpreter interpreter;
    EvmCallFrameResult result =
        interpreter.Execute(execution_environment, *contract_cabinet_handle);

    // Assert this didnt fail.
    RELEASE_ASSERT(result.status == EvmExecutionStatus::SUCCESS);
  }

  ContractStorage::ContractKey GenerateSolidityContractKey(const Address& address,
                                                           std::uint8_t mapping_index) {
    // The solidity key is the 20 byte address and then the mapping index.
    std::array<std::uint8_t, 64> hashed_payload = {};
    hashed_payload[63] = mapping_index;
    static_assert(sizeof(address) == 20);
    memcpy(&hashed_payload[12], address.data(), sizeof(address));

    // Then use this to create the "type B matching" contract storage key.
    RELEASE_ASSERT(ContractStorage::HashedPayloadMatchesCheapHash(hashed_payload));
    return ContractStorage::ContractKey::TypeBWithMatchingPayloadKey(contract_account_id,
                                                                     hashed_payload);
  }

private:
  std::vector<std::vector<std::uint8_t>> storage;
};

TEST_F(TransactionPrefetcherTest, TokenTransfer) {
  // Load the ERC-20 contract.
  Contract token_contract = ContractLoader::LoadContract("TestToken");

  // And accounts to receive token.
  Address receiver_address_a = CreateAccount(Somi(10000));
  Address receiver_address_b = CreateAccount(Somi(10000));

  // Run a transfer transaction to train.
  TransactionOwned training_transaction =
      CreateTransferTransaction(deployer_address, receiver_address_a);
  ExecuteTransaction(training_transaction);

  // Create the prefetcher, and train the contract by adding many samples from this execution.
  TransactionPrefetcher transaction_prefetcher;
  for (std::size_t i = 0; i < 100000; i++) {
    transaction_prefetcher.TransactionExecuted(training_transaction, world_state,
                                               world_state_modifier);
  }

  // Then create a transaction to prefetch, with a different receiver.
  TransactionOwned prefetch_transaction =
      CreateTransferTransaction(deployer_address, receiver_address_b);

  // And prefetch this transaction.
  std::vector<ContractStorage::ContractKey> prefetched_keys;
  transaction_prefetcher.PrefetchTransaction(
      prefetch_transaction, [&](const auto& key) { prefetched_keys.emplace_back(key); });

  // This should prefetch both the sender and receiver keys with a mapping index of zero (the
  // mapping used in the TestToken).
  ASSERT_EQ(prefetched_keys.size(), 2);
  ASSERT_EQ(prefetched_keys[0], GenerateSolidityContractKey(deployer_address, 0));
  ASSERT_EQ(prefetched_keys[1], GenerateSolidityContractKey(receiver_address_b, 0));
}
