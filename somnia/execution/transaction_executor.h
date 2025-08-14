#pragma once

#include "evm_common.h"
#include "evm_interpreter.h"
#include "local_contract_database.h"
#include "precompile_executor.h"
#include "somnia/contracts/contract_loader.h"
#include "somnia/contracts/enshrined_contracts.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/sha256.h"
#include "somnia/parameters/parameters.h"
#include "somnia/prism/prism_stack.h"
#include "somnia/prism/program_loader.h"
#include "somnia/state/balance_manager.h"
#include "somnia/state/transaction.h"
#include "transaction_prefetcher.h"

namespace somnia {

inline ThreadUnsafeCounterMetric<std::uint64_t> kTransactionExecutorGasUnitsExecuted{
    "transaction_executor_gas_units_executed"};

struct TransactionExecutor : EvmHostInterface {
  // A TransactionExecutor can be created from the live world state.
  TransactionExecutor(const ChainParameters& chain_parameters, WorldState& world_state,
                      bool allow_small_stack = false, bool preallocate_memory = true);

  // Or it can alternatively be created from a historical reader.
  TransactionExecutor(const ChainParameters& chain_parameters,
                      WorldStateHistoricalReader& historical_reader);

  struct ExecutionParameters {
    // If set, dynamic receipt data, such as logs, will use this slab allocator.
    Optional<disruptor::DisruptorSlabAllocator&> slab_allocator = std::nullopt;

    // If true, any modifications to the world state will be simulated, and there will be no change
    // to the underlying database as a result of executing this transaction.
    bool should_simulate = false;

    // The state overrides to use when simulating. State is only overridden when `should_simulate`
    // is true.
    Optional<const SimulatorStateOverrides&> simulator_state_overrides = std::nullopt;

    // If true, the transaction will be executed without any gas fee balance check or charge, and
    // without any nonce check or increment.
    bool privileged_execution = false;

    // If `privileged_execution` is true, the nonce is not incremented. Setting this flag will cause
    // it to be.
    bool force_increment_nonce = false;

    // If set, the return data of the root call frame will be filled into this vector. This will be
    // filled in regardless of if this transaction reverted.
    Optional<std::vector<std::uint8_t>&> return_data = std::nullopt;

    // If set, any created contract's will have their created address overwritten to this address.
    // This means that the transaction can only create one contract.
    Optional<Address> created_contract_address;

    // If set, then the tracing will be enabled using the provided transaction tracer.
    Optional<ExecutionTracer&> transaction_tracer;

    // When testing with Ethereum gas semantics, this is the access list which the transaction
    // should start with.
    Optional<EthereumAccessList&> access_list;

    // When set, we will override the chain state in the simulator. This is only supported in
    // simulation mode.
    Optional<ExecutionChainState&> override_chain_state;

    // When set, the transaction executor will apply this recording to the world state simulator
    // before execution. This is only supported in simulation mode.
    Optional<const WorldStateRecording&> input_recording;

    // When set, the transaction executor will save the state which this transaction relied on into
    // this recording.
    Optional<WorldStateRecording&> output_recording;
  };

  FORCE_INLINE void ExecuteTransaction(const TransactionView& transaction,
                                       TransactionReceipt& receipt,
                                       const ExecutionParameters& execution_parameters) {
    RELEASE_ASSERT(!enforce_simulation || execution_parameters.should_simulate);

    // Set the execution parameters for this transaction.
    current_execution_parameters = execution_parameters;

    // Set the nonce of the current transaction.
    current_transaction_nonce = transaction.nonce;

    // Start the world state modifier.
    world_state_modifier.Reset(execution_parameters.should_simulate);

    // Reset the transaction logs.
    transaction_logs.clear();

    // Reset the contracts to destruct.
    contracts_to_destruct_after_transaction.clear();

    // Reset the transient storage
    transient_storage.Reset();

    // Start with no gas consumed, as we have not yet verified the transaction.
    receipt.execution_gas_consumed = 0;

    if constexpr (kTestingWithEthereumGasModel) {
      // Start the ethereum storage gas manager for a new transaction.
      ethereum_storage_gas_manager.OnTransactionStart(world_state_modifier, transaction);
    }

    // Apply the chain state override if given one and we are simulating.
    if (UNLIKELY(execution_parameters.should_simulate &&
                 execution_parameters.override_chain_state)) {
      world_state_modifier.SimulateChainState(*execution_parameters.override_chain_state);
    }

    // Install the recording if given one and we are simulating.
    if (UNLIKELY(execution_parameters.should_simulate && execution_parameters.input_recording)) {
      world_state_modifier.InstallRecording(*execution_parameters.input_recording);
    }

    // Apply simulator state overrides, if simulating.
    if (UNLIKELY(execution_parameters.should_simulate &&
                 execution_parameters.simulator_state_overrides.has_value())) {
      world_state_modifier.ApplyStateOverrides(*execution_parameters.simulator_state_overrides);
    }

    // Notify the tracer that the transaction is starting, providing the world state we are starting
    // with (after applying the appropriate state overrides).
    if (UNLIKELY(current_execution_parameters->transaction_tracer)) {
      current_execution_parameters->transaction_tracer->PreTransaction(transaction,
                                                                       world_state_modifier);
    }

    // Run the transaction logic itself.
    RunTransaction(transaction, receipt, execution_parameters);

    // Notify the tracer that the transaction has finished, providing the world state we are ending
    // with.
    if (UNLIKELY(current_execution_parameters->transaction_tracer)) {
      current_execution_parameters->transaction_tracer->PostTransaction(receipt,
                                                                        world_state_modifier);
    }

    // And tell the local contract database that a transaction has finished.
    local_contract_database.TransactionFinished();

    if (LIKELY(receipt.status == TransactionStatus::SUCCESS)) {
      // This transaction succeeded. Tell the transaction prefetcher that this transaction has
      // finished, along with the access log that shows what the transaction ended up accessing.
      transaction_prefetcher.TransactionExecuted(transaction, world_state_modifier);
    }

    if (UNLIKELY(execution_parameters.output_recording)) {
      // We have been asked to output the recording of this transaction.
      world_state_modifier.CreateRecording(*execution_parameters.output_recording);
    }

    if (UNLIKELY(!execution_parameters.should_simulate &&
                 chain_parameters.local_parameters.enable_historical_state_indices)) {
      // The node has been told to index historical state, which requires the committed writes from
      // each block be recorded. Add these writes using the access log to determine which keys were
      // written.
      world_state_modifier.AddToBlockWrites(current_block_writes);
    }

    if (UNLIKELY(execution_parameters.should_simulate &&
                 world_state_modifier.AnyReadFailedHistoricalReader())) {
      // One of the reads in this simulated transaction could not be loaded due to state being
      // pruned from the storage database. Mark this failure on the receipt.
      receipt.status = TransactionStatus::HISTORICAL_READ_FAILED;
    }

    // We can now flush the cabinet cache, as there are no call frames in progress (so we can
    // invalidate all dereferenced cabinet handles).
    world_state_modifier.UpdateCabinetCache();
  }

  FORCE_INLINE void PrefetchTransaction(const TransactionView& transaction) {
    // Prefetch the account state for the sender and the receiver.
    world_state_modifier.account_state.PrefetchKey(transaction.from);
    world_state_modifier.account_state.PrefetchKey(transaction.to);

    // Potentially prefetch actual EVM storage slots using the transaction prefetcher.
    transaction_prefetcher.PrefetchTransaction(transaction, [&](const auto& key_generator) {
      world_state_modifier.contract_storage_state.PrefetchKey(key_generator);
    });
  }

  // If `enable_historical_state_indices` is set to true, the executor will record all writes made
  // on all non-simulated transactions, and store them into an internal
  // `WorldStateBlockWrites`. This can then be flushed, which will clear out the writes for
  // the next block. If `enable_historical_state_indices`, this will be empty.
  WorldStateBlockWrites FlushBlockWrites() {
    WorldStateBlockWrites writes = std::move(current_block_writes);
    current_block_writes = {};
    current_block_writes.ReserveFromExpectedNumWrites(writes);
    return writes;
  }

  // This is only used for testing purposes, and it will cause all contracts in the local contract
  // database to be re-fetched.
  void ClearLocalContractDatabaseCache() {
    local_contract_database.ClearContractCache();
  }

  void DeployEnshrinedContract(const Address& deployer_account, const Address& contract_address,
                               ByteSpanConst init_code);
  virtual EvmCallFrameResult HostInterfaceCall(const EvmCallFrameRequest& request,
                                               ExecutionResourceManager& resource_manager) override;

private:
  // The TransactionExecutor holds multiple "ExecutionFrames", each one used for one stack frame of
  // the transaction.
  using ExecutionFrameId = std::uint64_t;

  // This is the number of EVM stack frames allowed (a maximum depth index of 1024 means 1025 frames
  // total).
  static constexpr std::size_t kMaxExecutionFrames = 1025;

  struct ExecutionFrame {
    EvmExecutionEnvironment execution_environment;
    EvmInterpreter interpreter;
    prism::LoadedProgramParameters loaded_program_parameters;

    ExecutionFrame(const ChainParameters& chain_parameters, EvmHostInterface& host_interface)
    : execution_environment{chain_parameters, host_interface} {}
  };

  // If execution fails, we revert the state changes made in the call frame.
  struct Checkpoint {
    WorldStateModifier::Checkpoint state_checkpoint;
    TransientStorage::CheckpointId transient_storage_checkpoint;
    std::size_t log_checkpoint;
    std::size_t contracts_to_destruct_checkpoint;
    EthereumStorageGasManager::Checkpoint ethereum_storage_gas_manager_checkpoint;
  };

  ChainParameters chain_parameters;
  WorldStateModifier world_state_modifier;
  TransientStorage transient_storage;
  LocalContractDatabase local_contract_database;
  std::vector<std::unique_ptr<ExecutionFrame>> execution_frames;
  std::size_t current_stack_depth = 0;
  std::vector<EvmTransactionLog> transaction_logs;
  TransactionPrefetcher transaction_prefetcher;
  Optional<const ExecutionParameters&> current_execution_parameters;
  std::uint64_t current_transaction_nonce = 0;
  std::vector<Address> contracts_to_destruct_after_transaction;
  EthereumStorageGasManager ethereum_storage_gas_manager;
  WorldStateBlockWrites current_block_writes;
  bool enforce_simulation = false;

  // A method to call the interpreter with tracing, if it's enabled.
  FORCE_INLINE EvmCallFrameResult InterpreterExecute(ExecutionFrame& execution_frame,
                                                     ExecutionStagedContractHandle& code) {
    if (current_execution_parameters->transaction_tracer.has_value()) {
      // If we have a tracer, execute with tracing enabled.
      return execution_frame.interpreter.ExecuteWithTracer(
          execution_frame.execution_environment, code,
          *current_execution_parameters->transaction_tracer);
    } else {
      return execution_frame.interpreter.Execute(execution_frame.execution_environment, code);
    }
  }

  // A method to call the compiler with tracing, if it's enabled.
  FORCE_INLINE Optional<EvmCallFrameResult>
  TryCompilerExecute(ExecutionFrame& execution_frame,
                     LocalContractDatabase::LocalContractData& local_contract_data) {
    if (!local_contract_data.compiled_program) {
      return std::nullopt;
    }
    // This contract is compiled. Run the compiled program.
    if (current_execution_parameters->transaction_tracer.has_value()) {
      return local_contract_data.compiled_program->RunProgramWithTracer(
          execution_frame.execution_environment, execution_frame.loaded_program_parameters,
          *current_execution_parameters->transaction_tracer);
    } else {
      return local_contract_data.compiled_program->RunProgram(
          execution_frame.execution_environment, execution_frame.loaded_program_parameters);
    }
  }

  FORCE_INLINE ExecutionFrame& GetExecutionFrame(std::uint64_t stack_depth) {
    DEBUG_ASSERT(stack_depth < kMaxExecutionFrames);
    while (execution_frames.size() <= stack_depth) {
      execution_frames.emplace_back(std::make_unique<ExecutionFrame>(chain_parameters, *this));
    }
    return *execution_frames[stack_depth];
  }

  // We define the "destination" address of a call frame to be the address that the user specified
  // in the related EVM call op (target for CALL, the code account for DELEGATECALL, created
  // contract account for CREATE, etc). We charge gas for only this account in the call frame logic,
  // as it is potentially cold or non-existent.
  FORCE_INLINE Result<Optional<ExecutionAccountHandleView>>
  LookupCallFrameDestinationAccount(const Address& address,
                                    ExecutionResourceManager& resource_manager) {
    const auto& versioned_parameters =
        world_state_modifier.GetChainState().CurrentVersionedParameters();
    // We don't charge gas to read the root call frame's target account, as it is disk prefetchable
    // (due to it being included in the transaction data), and we want to match Ethereum's
    // hardcode 21000 native transfer fee as some wallets hardcode this value.
    if (LIKELY(current_stack_depth > 0 && versioned_parameters.charge_destination_account_access)) {
      return world_state_modifier.account_state.GetHandleView(address, resource_manager);
    } else {
      return world_state_modifier.account_state.GetHandleView(address);
    }
  }

  FORCE_INLINE Checkpoint CreateCheckpoint() {
    Checkpoint checkpoint;
    checkpoint.state_checkpoint = world_state_modifier.CreateCheckpoint();
    checkpoint.transient_storage_checkpoint = transient_storage.GetCheckpoint();
    checkpoint.log_checkpoint = transaction_logs.size();
    checkpoint.contracts_to_destruct_checkpoint = contracts_to_destruct_after_transaction.size();
    if constexpr (kTestingWithEthereumGasModel) {
      checkpoint.ethereum_storage_gas_manager_checkpoint =
          ethereum_storage_gas_manager.CreateCheckpoint();
    }
    return checkpoint;
  }

  NO_INLINE void RevertToCheckpoint(const Checkpoint& checkpoint);

  FORCE_INLINE void RunTransaction(const TransactionView& transaction, TransactionReceipt& receipt,
                                   const ExecutionParameters& execution_parameters) {
    // Collect the EVM call frame request for this transaction.
    EvmCallFrameRequest call_frame_request = EvmCallFrameRequestFromTransaction(transaction);

    // Lookup the sender account.
    Optional<ExecutionAccountHandleView> sender_account =
        *world_state_modifier.account_state.GetHandleView(transaction.from);

    if (!sender_account) {
      if (!execution_parameters.should_simulate) {
        // The sender account does not exist.
        receipt.status = TransactionStatus::ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST;
        return;
      }

      // While simulating what the transaction would do, unknown accounts are allowed to continue
      // on. This matches Ethereum RPC semantics.  We need to create one to continue on.
      sender_account = *world_state_modifier.CreateAccount(transaction.from);
    }

    // Verify the account nonce.
    if (!world_state_modifier.GetChainState().CurrentVersionedParameters().TransactionNonceIsValid(
            transaction.nonce, (*sender_account)->account_transaction_nonce) &&
        chain_parameters.protocol_parameters.enforce_nonces &&
        !execution_parameters.privileged_execution) {
      receipt.status = TransactionStatus::ERROR_INCORRECT_NONCE;
      return;
    }

    if (UNLIKELY(!execution_parameters.privileged_execution && (*sender_account)->IsContract())) {
      // EIP-3607 fails the transaction if it is sent from a contract account.
      receipt.status = TransactionStatus::SENDER_IS_NOT_AN_EXTERNAL_ACCOUNT;
      return;
    }

    if (UNLIKELY(transaction.transaction_type == TransactionType::CREATE_CONTRACT &&
                 transaction.data.size() >
                     chain_parameters.protocol_parameters.maximum_contract_initcode_size)) {
      // This transaction is creating a contract and the init-code is too large. Ethereum checks
      // this in the transaction processing logic itself. Nested creations run this check in the
      // caller call frame (so that check is implemented in our CREATE and CREATE2 implementations).
      //
      // For validated transactions this is guaranteed to not be the case, but for simulated
      // transactions via the API this is not necessarily the case.
      receipt.status = TransactionStatus::INIT_CODE_TOO_LARGE;
      return;
    }

    // Setup the resource manager for this transaction.
    ExecutionResourceManager transaction_resource_manager{
        transaction.execution_gas_limit,
        world_state_modifier.GetChainState().CurrentVersionedParameters()};

    // Consume the base gas cost for the transaction. For validated transactions there is guaranteed
    // to be enough gas, but for simulated transactions via the API this is not necessarily the
    // case.
    std::uint64_t base_gas_cost = kTestingWithEthereumGasModel
        ? transaction.GetBaseExecutionGasFeeUnderEthereumGasModel()
        : transaction.GetBaseExecutionGasFee(
              chain_parameters, world_state_modifier.GetChainState().CurrentVersionedParameters());
    if (!transaction_resource_manager.ConsumeGas(base_gas_cost)) {
      receipt.status = TransactionStatus::ERROR_TOO_LOW_BASE_FEE;
      return;
    }

    if constexpr (kTestingWithEthereumGasModel) {
      if (execution_parameters.access_list) {
        // Consume the gas for the access list, which will also mark the access list as warm.
        if (!ethereum_storage_gas_manager.ConsumeAccessListGas(transaction_resource_manager,
                                                               *execution_parameters.access_list)) {
          receipt.status = TransactionStatus::ERROR_TOO_LOW_BASE_FEE;
          return;
        }
      }
    }

    // Load the current gas price.
    uint256 execution_gas_price =
        world_state_modifier.GetChainState().GetGasPriceOracle().ExecutionGasPrice();

    // Verify maximum gas_price_limit is not exceeded by the current execution gas price
    if (UNLIKELY(transaction.gas_price_limit < execution_gas_price)) {
      receipt.status = TransactionStatus::ERROR_GAS_PRICE_LIMIT_EXCEEDED;
      return;
    }

    // Validate that the account has enough balance to run this transaction, and deduct the full gas
    // fee if so. We keep the deducted money in a `BalanceManager::BorrowedMoney` to refund back to
    // the user and node committee contract after execution.
    Optional<BalanceManager::BorrowedMoney> borrowed_full_gas_fee;
    if (!execution_parameters.privileged_execution) {
      if constexpr (kTestingWithEthereumGasModel) {
        // Ethereum checks the user's balance using the `max_fee_per_gas` instead of the
        // standard gas price, but it then charges the transaction gas price. This is implemented in
        // Geth in state_transition.go:buyGas.
        uint256 gas_price_to_charge =
            chain_parameters.protocol_parameters.ethereum_compatibility_parameters.gas_price;
        uint256 gas_price_to_check =
            chain_parameters.protocol_parameters.ethereum_compatibility_parameters.max_fee_per_gas;
        if ((*sender_account)->GetBalance() <
            ((gas_price_to_check * transaction.execution_gas_limit) + transaction.value)) {
          receipt.status = TransactionStatus::ERROR_NOT_ENOUGH_BALANCE;
          return;
        }

        // Then charge the user for the full gas fee.
        RELEASE_ASSERT(gas_price_to_charge <= gas_price_to_check);
        borrowed_full_gas_fee = BalanceManager::BorrowMoney(
            **sender_account, gas_price_to_charge * transaction.execution_gas_limit);
      } else {
        // Somnia just checks and charges the execution gas price.
        RELEASE_ASSERT(execution_gas_price <= kMaxPossibleGasPrice);
        uint256 full_gas_price = execution_gas_price * transaction.execution_gas_limit;
        if ((*sender_account)->GetBalance() < (full_gas_price + transaction.value)) {
          receipt.status = TransactionStatus::ERROR_NOT_ENOUGH_BALANCE;
          return;
        }

        // Then charge the user for the full gas fee.
        borrowed_full_gas_fee = BalanceManager::BorrowMoney(**sender_account, full_gas_price);
      }
    }

    // Increment the account nonce before execution, only if this is not a transaction which creates
    // a contract. This matches the logic in Geth state_transition.go:execute. In that case, the
    // nonce is incremented as part of ExecuteCreateContract.
    //
    // It is important to set the account nonce to the transaction nonce + 1, instead of
    // incrementing, as Somnia allows gaps in the account nonce (see `TransactionNonceIsValid`).
    if ((execution_parameters.force_increment_nonce ||
         !execution_parameters.privileged_execution) &&
        transaction.transaction_type != TransactionType::CREATE_CONTRACT) {
      (*sender_account)->account_transaction_nonce = transaction.nonce + 1;
    }

    // Run the transaction's root call frame.
    current_stack_depth = 0;
    EvmCallFrameResult result =
        RunTransactionCallFrame(call_frame_request, transaction_resource_manager);
    DEBUG_ASSERT(current_stack_depth == 0);

    if constexpr (kTestingWithEthereumGasModel) {
      // We are using the Ethereum gas model for testing. Process the gas refunds from this
      // transaction.
      ethereum_storage_gas_manager.ProcessGasRefunds(transaction_resource_manager);
    }

    // Update the receipt.
    receipt.status = result.status == EvmExecutionStatus::SUCCESS
        ? TransactionStatus::SUCCESS
        : TransactionStatus::ERROR_REVERTED;
    receipt.created_contract_address = result.created_contract_address;

    if (UNLIKELY(execution_parameters.return_data)) {
      // Write out the returned data.
      execution_parameters.return_data->assign(result.data.begin(), result.data.end());
    }

    if (LIKELY(execution_parameters.slab_allocator)) {
      // Write the logs into the output receipt, allocated using the disruptor allocator.
      receipt.logs.resize(*execution_parameters.slab_allocator, transaction_logs.size());
      for (std::size_t i = 0; i < transaction_logs.size(); i++) {
        receipt.logs[i].address = transaction_logs[i].address;
        receipt.logs[i].data.assign(*execution_parameters.slab_allocator, transaction_logs[i].data);
        receipt.logs[i].topics.assign(*execution_parameters.slab_allocator,
                                      transaction_logs[i].topics);
      }
    } else {
      // Write the logs into the output receipt, using the malloc allocator.
      receipt.logs.resize(MallocDynamicSlabAllocator(), transaction_logs.size());
      for (std::size_t i = 0; i < transaction_logs.size(); i++) {
        receipt.logs[i].address = transaction_logs[i].address;
        receipt.logs[i].data.assign(MallocDynamicSlabAllocator(), transaction_logs[i].data);
        receipt.logs[i].topics.assign(MallocDynamicSlabAllocator(), transaction_logs[i].topics);
      }
    }

    // Destruct any staged contract which were destroyed during this transaction.
    for (const Address& contract_address : contracts_to_destruct_after_transaction) {
      // Unstage the contract, so that it is not committed to Cabinet.
      world_state_modifier.contract_stager.Unstage(contract_address);

      // Lookup the contract, which must exist if it was self-destructed.
      ExecutionAccountHandleView contract_account =
          *EXPECT(world_state_modifier.account_state.GetHandleView(contract_address));

      if (contract_account->IsEmpty()) {
        // This account has already been destroyed in this loop, as the same contract can be
        // self-destructed multiple times.
        continue;
      }

      // Ice does not support deleting account entries. Instead, we will mark this contract account
      // as empty so that the account can be re-used. If there is any balance in the account, it is
      // burned (a transaction could have funded a self destructed account after the account was
      // drained during the self destruct routine).
      BalanceManager::Burn<kTestingWithEthereumGasModel>(world_state_modifier, *contract_account,
                                                         contract_account->GetBalance());
      contract_account->SetAsEmptyContractAccount();
    }

    // If the transaction succeeded, commit any contracts which were created in this transaction.
    if (LIKELY(receipt.status == TransactionStatus::SUCCESS)) {
      world_state_modifier.CommitContracts();
    }

    // Update the transaction receipt.
    receipt.execution_gas_consumed = transaction_resource_manager.GetTotalGasConsumed();
    kTransactionExecutorGasUnitsExecuted.Increment(receipt.execution_gas_consumed);

    if (LIKELY(!execution_parameters.privileged_execution)) {
      // Refund the gas which was not used.
      RELEASE_ASSERT(transaction_resource_manager.GetTotalGasConsumed() <=
                     transaction.execution_gas_limit);
      std::uint64_t unused_gas =
          transaction.execution_gas_limit - transaction_resource_manager.GetTotalGasConsumed();
      std::uint64_t used_gas = transaction_resource_manager.GetTotalGasConsumed();
      uint256 gas_refund = execution_gas_price * unused_gas;
      RELEASE_ASSERT(borrowed_full_gas_fee);
      BalanceManager::PartiallyReturnMoney(*borrowed_full_gas_fee, **sender_account, gas_refund);

      if constexpr (kTestingWithEthereumGasModel) {
        // When using Ethereum's gas model, send the spent gas to the coinbase account using the tip
        // price.
        uint256 base_fee =
            chain_parameters.protocol_parameters.ethereum_compatibility_parameters.base_fee;
        uint256 gas_fee_cap =
            chain_parameters.protocol_parameters.ethereum_compatibility_parameters.max_fee_per_gas;
        uint256 gas_tip_cap = chain_parameters.protocol_parameters.ethereum_compatibility_parameters
                                  .max_priority_fee_per_gas;
        RELEASE_ASSERT(gas_fee_cap >= base_fee);
        uint256 effective_tip = gas_fee_cap - base_fee;
        if (effective_tip > gas_tip_cap) {
          effective_tip = gas_tip_cap;
        }

        // Refund the tip to the coinbase.
        uint256 coinbase_fee = effective_tip * transaction_resource_manager.GetTotalGasConsumed();
        ExecutionAccountHandleView coinbase_account =
            EXPECT(world_state_modifier.GetOrCreateAccountHandleView(
                world_state_modifier.GetChainState().CoinbaseAddress(),
                ice::kDefaultNoOpResourceManager));
        BalanceManager::PartiallyReturnMoney(*borrowed_full_gas_fee, *coinbase_account,
                                             coinbase_fee);

        // And burn the rest of the paid for gas fee.
        BalanceManager::Burn<kTestingWithEthereumGasModel>(
            world_state_modifier, *borrowed_full_gas_fee,
            borrowed_full_gas_fee->GetAmountBorrowed());
      } else {
        // Somnia sends all of the non-refunded gas fee to the node committee contract account,
        // which must exist.
        Optional<ExecutionAccountState&> node_committee_account =
            EXPECT(world_state_modifier.account_state.GetReference(
                EnshrinedContracts::kNodeCommitteeAddress));
        RELEASE_ASSERT(node_committee_account);

        // And refund all remaining borrowed money to the node committee account. This is equal to
        // the consumed gas fee, as we refunded the unspent gas.
        RELEASE_ASSERT(borrowed_full_gas_fee->GetAmountBorrowed() ==
                       execution_gas_price * used_gas);
        BalanceManager::ReturnMoney(*borrowed_full_gas_fee, *node_committee_account);
      }
    }
  }

  FORCE_INLINE EvmCallFrameResult RunTransactionCallFrame(
      const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager) {
    if (UNLIKELY(current_execution_parameters->transaction_tracer)) {
      current_execution_parameters->transaction_tracer->PreCallFrame(resource_manager, request);
    }

    EvmCallFrameResult result = [&] FORCE_INLINE_LAMBDA -> EvmCallFrameResult {
      if (LIKELY(request.GetType() == EvmCallFrameRequest::Type::CALL)) {
        return ExecuteCall(request, resource_manager);
      } else if (request.GetType() == EvmCallFrameRequest::Type::DELEGATE_CALL) {
        return ExecuteDelegateCall(request, resource_manager);
      } else if (request.GetType() == EvmCallFrameRequest::Type::STATIC_CALL) {
        return ExecuteStaticCall(request, resource_manager);
      } else if (request.GetType() == EvmCallFrameRequest::Type::CALL_CODE) {
        return ExecuteCallCode(request, resource_manager);
      } else if (request.GetType() == EvmCallFrameRequest::Type::CREATE_CONTRACT) {
        return ExecuteCreateContract(request, resource_manager);
      } else if (request.GetType() == EvmCallFrameRequest::Type::BLS_LINK) {
        return ExecuteBLSLink(request);
      } else {
        RELEASE_ASSERT(false);
        return EvmExecutionStatus::EXECUTION_REVERTED;
      }
    }();

    if (UNLIKELY(current_execution_parameters->transaction_tracer)) {
      current_execution_parameters->transaction_tracer->PostCallFrame(resource_manager, result);
    }

    return result;
  }

  // This executes a CALL EVM call frame. It first determines if it can hit the fast path, which is
  // when this is a contract invocation which is not exchanging native value (and therefore does not
  // need to lookup the sender or receiver accounts). If this is not true, it hits the slow path.
  FORCE_INLINE EvmCallFrameResult ExecuteCall(const EvmCallFrameRequest& request,
                                              ExecutionResourceManager& resource_manager) {
    if (LIKELY(request.GetValue() == 0 &&
               !current_execution_parameters->simulator_state_overrides.has_value())) {
      // This is a call frame which is not moving value, and the target account is the contract
      // account itself, meaning we can potentially use the execution hot path. Lookup the target in
      // the local contract database.
      //
      // We disable running fast path when we have simulator state overrides because this may
      // potentially result in the contract's account ID changing, so the local contract database
      // may have cached the actual/real account ID (or may end up caching the simulated/fake
      // account ID).
      Optional<LocalContractDatabase::LocalContractData&> local_contract_data =
          local_contract_database.GetLocalContractData(request.GetTarget());
      if (LIKELY(local_contract_data)) {
        // We have the contract in our local contract database, and this call frame is not moving
        // value. Run the execution fast path.
        //
        // Note that due to the guarantees of `GetLocalContractData`, this code path will match on
        // all nodes, so it is OK to read from the database in different ways compared to the slow
        // path.
        return ExecuteCallFastPath(request, *local_contract_data, resource_manager);
      }
    }

    // We could not hit the fast path, meaning this is either not an existing contract or the
    // transaction has a non-zero native value. Hit the slow path.
    return ExecuteCallSlowPath(request, resource_manager);
  }

  // This is the equivalent to go-ethereum's evm.go:Call, but a fast path which makes the
  // assumptions asserted on during the function. The comments and control flow have been written to
  // match geth's implementation as closely as possible.
  FORCE_INLINE EvmCallFrameResult
  ExecuteCallFastPath(const EvmCallFrameRequest& request,
                      LocalContractDatabase::LocalContractData& local_contract_data,
                      ExecutionResourceManager& resource_manager) {
    // Fail if we're trying to execute above the call depth limit.
    if (current_stack_depth >= kMaxExecutionFrames) {
      return EvmExecutionStatus::MAX_CALL_DEPTH_EXCEEDED;
    }

    // No need to check the balance, as we are not transferring value in the fast path.
    DEBUG_ASSERT(request.GetValue() == 0);

    // Create a checkpoint before execution.
    Checkpoint checkpoint = CreateCheckpoint();

    // No need to check if this is a precompile, as we know it is not if we are in the fast path.
    DEBUG_ASSERT(!PrecompileExecutor::IsPrecompile(request.GetTarget()));

    // No need to check if the target exists, as we know the target exists and it is a contract when
    // we are in the fast path.
    DEBUG_ASSERT(
        world_state_modifier.account_state.GetWithoutModifyingDatabase(request.GetTarget())
            ->IsContract());

    if (UNLIKELY(current_execution_parameters->output_recording)) {
      // This transaction is collecting a recording, including all accessed state. The fast path of
      // a call does not actually access the target contract, as it is locally cached, so we
      // manually mark it as accessed in this case (note that this is a non-modifying operation).
      world_state_modifier.account_state.MarkKeyAsAccessed(request.GetTarget());
    }

    // No need to transfer any value, as the value is always zero in the fast path.
    DEBUG_ASSERT(request.GetValue() == 0);

    // This is always the case for a CALL.
    DEBUG_ASSERT(request.GetTarget() == request.GetAccountUsedForCode());

    // No need to run the precompile, as we know it is not if we are in the fast path.
    DEBUG_ASSERT(!PrecompileExecutor::IsPrecompile(request.GetTarget()));

    // Execute the contract using the EVM.
    Optional<EvmCallFrameResult> result;
    {
      // Find the execution frame to use for this call frame.
      ExecutionFrame& execution_frame = GetExecutionFrame(current_stack_depth);

      // Setup the execution environment for this call frame.
      execution_frame.execution_environment.SetupExecution(
          world_state_modifier, transient_storage, request.GetTarget(),
          local_contract_data.contract_account_id, request, resource_manager,
          local_contract_data.contract_code, current_execution_parameters->transaction_tracer);

      // Try to execute with the compiler
      result = TryCompilerExecute(execution_frame, local_contract_data);

      if (!result) {
        // This contract is not compiled. Interpret it.
        result = InterpreterExecute(execution_frame, local_contract_data.contract_code);
      }
    }

    DEBUG_ASSERT(result.has_value());

    // When the EVM execution failed, we revert to the checkpoint and consume all remaining gas if
    // there was a non-reverted error.
    if (UNLIKELY(result->status != EvmExecutionStatus::SUCCESS)) {
      RevertToCheckpoint(checkpoint);
      if (result->status != EvmExecutionStatus::EXECUTION_REVERTED) {
        resource_manager.ConsumeAllRemainingGas();
      }
    }

    return *result;
  }

  // This is the equivalent to go-ethereum's evm.go:Call. The comments and control flow have been
  // written to match geth's implementation as closely as possible.
  NO_INLINE EvmCallFrameResult ExecuteCallSlowPath(const EvmCallFrameRequest& request,
                                                   ExecutionResourceManager& resource_manager);
  // This is the equivalent to go-ethereum's evm.go:CallCode. The comments and control flow have
  // been written to match geth's implementation as closely as possible.
  NO_INLINE EvmCallFrameResult ExecuteCallCode(const EvmCallFrameRequest& request,
                                               ExecutionResourceManager& resource_manager);
  // This is the equivalent to go-ethereum's evm.go:DelegateCall. The comments and control flow have
  // been written to match geth's implementation as closely as possible.
  NO_INLINE EvmCallFrameResult ExecuteDelegateCall(const EvmCallFrameRequest& request,
                                                   ExecutionResourceManager& resource_manager);
  // This is the equivalent to go-ethereum's evm.go:StaticCall. The comments and control flow have
  // been written to match geth's implementation as closely as possible.
  NO_INLINE EvmCallFrameResult ExecuteStaticCall(const EvmCallFrameRequest& request,
                                                 ExecutionResourceManager& resource_manager);
  // This is the equivalent to go-ethereum's evm.go:create. The comments and control flow have
  // been written to match geth's implementation as closely as possible.
  NO_INLINE EvmCallFrameResult ExecuteCreateContract(const EvmCallFrameRequest& request,
                                                     ExecutionResourceManager& resource_manager);
  NO_INLINE EvmCallFrameResult ExecuteBLSLink(const EvmCallFrameRequest& request);

  FORCE_INLINE EvmCallFrameRequest
  EvmCallFrameRequestFromTransaction(const TransactionView& transaction) {
    if (LIKELY(transaction.transaction_type == TransactionType::STANDARD_TRANSACTION)) {
      return EvmCallFrameRequest::CallRequest(transaction.from, transaction.from, transaction.to,
                                              transaction.data, transaction.value, false);
    } else if (transaction.transaction_type == TransactionType::CREATE_CONTRACT) {
      return EvmCallFrameRequest::CreateContractRequest(transaction.from, transaction.from,
                                                        transaction.data, transaction.value);
    } else if (transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      return EvmCallFrameRequest::BLSLinkRequest(transaction.from, transaction.data);
    } else {
      // The if conditions above are exhaustive.
      UNREACHABLE;
    }
  }

  virtual void AppendTransactionLog(struct EvmExecutionEnvironment& execution_environment,
                                    ByteSpanConst log_data, const Span<const Hash> topics) override;
  virtual void QueueContractDestructAtEndOfTransaction(const Address& contract_address) override;
  virtual EthereumStorageGasManager& GetEthereumStorageGasManagerForTransaction() override;
};

}  // namespace somnia