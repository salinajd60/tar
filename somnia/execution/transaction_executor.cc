#include "somnia/execution/transaction_executor.h"

namespace somnia {

TransactionExecutor::TransactionExecutor(const ChainParameters& chain_parameters,
                                         WorldState& world_state, bool allow_small_stack,
                                         bool preallocate_memory)
: chain_parameters{chain_parameters}
, world_state_modifier{world_state}
, local_contract_database{chain_parameters, world_state_modifier, preallocate_memory} {
  if (preallocate_memory) {
    // Pre-allocate the maximum execution frame.
    GetExecutionFrame(kMaxExecutionFrames - 1);
  }

  // Ensure the `Kzg4844` library is loaded. We do this before executing anything so that we know
  // up front if there is an issue loading the library (instead of waiting for the first
  // transaction which calls this precompile).
  Kzg4844::EnsureLibraryIsLoaded();

  // Ensure that the current thread has the required stack size needed for execution. If we are on
  // the main thread, we skip this check as we know that we are not running on the backend (for
  // example we are in a test). If you would like to run a TransactionExecutor on a background
  // thread, you must launch the `BackgroundThread` with a stack size of
  // `kExecutionThreadStackSize`.
  if (!allow_small_stack && !DynamicStackRawThread::CurrentThreadIsMainThread()) {
    RELEASE_ASSERT(DynamicStackRawThread::GetCurrentThreadStackSize() == kExecutionThreadStackSize);
  }
}

TransactionExecutor::TransactionExecutor(const ChainParameters& chain_parameters,
                                         WorldStateHistoricalReader& historical_reader)
: chain_parameters{chain_parameters}
, world_state_modifier{historical_reader}
, local_contract_database{chain_parameters, world_state_modifier, false, true} {}

void TransactionExecutor::DeployEnshrinedContract(const Address& deployer_account,
                                                  const Address& contract_address,
                                                  ByteSpanConst init_code) {
  // Create the transaction to create the contract.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::CREATE_CONTRACT;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = deployer_account;
  transaction.to = ZeroAddress();
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = init_code;

  // Then execute the transaction, overriding the created contract address.
  ExecutionParameters execution_parameters;
  std::vector<std::uint8_t> return_data;
  execution_parameters.created_contract_address = contract_address;
  execution_parameters.privileged_execution = true;
  execution_parameters.return_data = return_data;
  TransactionReceipt receipt;
  ExecuteTransaction(transaction, receipt, execution_parameters);
  if (receipt.status != TransactionStatus::SUCCESS) {
    std::string error;
    if (!SolidityABIDecoding::DecodeSolidityRevert(return_data, error)) {
      error = "unknown";
    }
    spdlog::error("Enshrined contract creation failed: {} {}", receipt.status, error);
    RELEASE_ASSERT(false);
  }
  RELEASE_ASSERT(receipt.created_contract_address == Optional(contract_address));
}

EvmCallFrameResult
TransactionExecutor::HostInterfaceCall(const EvmCallFrameRequest& request,
                                       ExecutionResourceManager& resource_manager) {
  // Increment the stack depth.
  current_stack_depth++;

  // Then execute the call frame.
  EvmCallFrameResult result = RunTransactionCallFrame(request, resource_manager);

  // Then decrement the stack depth again.
  DEBUG_ASSERT(current_stack_depth > 0);
  current_stack_depth--;

  return result;
}

NO_INLINE void TransactionExecutor::RevertToCheckpoint(const Checkpoint& checkpoint) {
  world_state_modifier.RevertToCheckpoint(checkpoint.state_checkpoint);
  transient_storage.RevertToCheckpoint(checkpoint.transient_storage_checkpoint);
  transaction_logs.resize(checkpoint.log_checkpoint);
  contracts_to_destruct_after_transaction.resize(checkpoint.contracts_to_destruct_checkpoint);
  if constexpr (kTestingWithEthereumGasModel) {
    ethereum_storage_gas_manager.RevertToCheckpoint(
        checkpoint.ethereum_storage_gas_manager_checkpoint);
  }
}

NO_INLINE EvmCallFrameResult TransactionExecutor::ExecuteCallSlowPath(
    const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager) {
  // Fail if we're trying to execute above the call depth limit.
  if (current_stack_depth >= kMaxExecutionFrames) {
    return EvmExecutionStatus::MAX_CALL_DEPTH_EXCEEDED;
  }

  // Create a checkpoint before looking up any accounts (so that the Ice handles don't have to
  // re-fetch the data after our checkpoint is taken).
  Checkpoint checkpoint = CreateCheckpoint();

  // Fail if we're trying to transfer more than the available balance. We only lookup the caller
  // if the value is non-zero, as that is the only reason we need to access the caller account.
  Optional<ExecutionAccountHandleView> caller_account;
  if (request.GetValue() > 0) {
    // Lookup the calling account handle. We don't charge gas for this read as the caller must have
    // already been recently read and therefore in L1 cache.
    caller_account = EXPECT(world_state_modifier.account_state.GetHandleView(request.GetCaller()));
    if (!caller_account) {
      // The sending account does not exist, meaning a default account with zero balance cannot
      // transfer the funds.
      return EvmExecutionStatus::INSUFFICIENT_BALANCE;
    }

    // Make sure the caller has enough balance to transfer the value.
    if ((*caller_account)->GetBalance() < request.GetValue()) {
      return EvmExecutionStatus::INSUFFICIENT_BALANCE;
    }
  }

  // Determine if this is a call to a precompile.
  bool is_precompile = PrecompileExecutor::IsPrecompile(request.GetTarget());

  // Lookup the target account for this call frame.
  auto target_account = TRY_WITH_RETURNED_ERROR(
      LookupCallFrameDestinationAccount(request.GetTarget(), resource_manager),
      EvmExecutionStatus::OUT_OF_GAS);

  if (UNLIKELY(!target_account)) {
    // The target account does not exist.
    if (!is_precompile && request.GetValue() == 0) {
      // We are calling a non-existent account with no transfer of value, return successfully
      // without creating an account (this matches go-ethereum:Call).
      return EvmExecutionStatus::SUCCESS;
    }

    // Create the target account.
    target_account = TRY_WITH_RETURNED_ERROR(
        world_state_modifier.CreateAccount(request.GetTarget(), resource_manager),
        EvmExecutionStatus::OUT_OF_GAS);
  }

  // Transfer the value from the caller to the target account.
  if (request.GetValue() != 0) {
    DEBUG_ASSERT(caller_account);
    BalanceManager::Transfer(**caller_account, **target_account, request.GetValue());
  }

  // Execute the call.
  Optional<EvmCallFrameResult> result;

  if (is_precompile) {
    // This is a precompile. Return with the execution result of the precompile.
    result = PrecompileExecutor::ExecutePrecompile(
        request, resource_manager,
        world_state_modifier.GetChainState().CurrentVersionedParameters());
  } else if (!(*target_account)->IsContract()) {
    // This is a call to a non-contract. Return successfully with no gas consumption.
    result = EvmExecutionStatus::SUCCESS;
  } else {
    // This is an EVM contract. Execute the contract using the EVM. First Lookup the contract
    // code.
    ExecutionStagedContractHandle contract_code =
        world_state_modifier.GetContractHandle(*target_account);

    // Find the execution frame to use for this call frame.
    ExecutionFrame& execution_frame = GetExecutionFrame(current_stack_depth);

    // Setup the execution environment for this call frame.
    execution_frame.execution_environment.SetupExecution(
        world_state_modifier, transient_storage, request.GetTarget(), (*target_account)->account_id,
        request, resource_manager, contract_code, current_execution_parameters->transaction_tracer);

    // Run the call frame using the interpreter.
    result = InterpreterExecute(execution_frame, contract_code);
  }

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

NO_INLINE EvmCallFrameResult TransactionExecutor::ExecuteCallCode(
    const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager) {
  // Fail if we're trying to execute above the call depth limit.
  if (current_stack_depth >= kMaxExecutionFrames) {
    return EvmExecutionStatus::MAX_CALL_DEPTH_EXCEEDED;
  }

  // Create a checkpoint before looking up any accounts (so that the Ice handles don't have to
  // re-fetch the data after our checkpoint is taken).
  Checkpoint checkpoint = CreateCheckpoint();

  // For CALLCODE, Ethereum does look up the caller account and makes sure it has enough money for
  // the transfer of value, despite not then transferring it. We match these semantics.
  if (UNLIKELY(request.GetValue() != 0)) {
    auto caller_account =
        EXPECT(world_state_modifier.account_state.GetHandleView(request.GetCaller()));
    if (!caller_account) {
      // The calling account does not exist, meaning a default account with zero balance cannot
      // transfer the funds.
      return EvmExecutionStatus::INSUFFICIENT_BALANCE;
    }

    // Make sure the caller has enough balance to transfer the value.
    if ((*caller_account)->GetBalance() < request.GetValue()) {
      return EvmExecutionStatus::INSUFFICIENT_BALANCE;
    }
  }

  // If this is a precompile, execute it. We don't need to revert the checkpoint in the case of a
  // failure as the precompiles do not modify any state.
  if (PrecompileExecutor::IsPrecompile(request.GetAccountUsedForCode())) {
    EvmCallFrameResult result = PrecompileExecutor::ExecutePrecompile(
        request, resource_manager,
        world_state_modifier.GetChainState().CurrentVersionedParameters());
    if (UNLIKELY(result.status != EvmExecutionStatus::SUCCESS)) {
      // Consume all gas if the precompile reverts.
      RELEASE_ASSERT(result.status != EvmExecutionStatus::EXECUTION_REVERTED);
      resource_manager.ConsumeAllRemainingGas();
    }
    return result;
  }

  // Then look up the target account, which is being used for storage. This must exist and be in the
  // CPU cache, as it is the executing account of a call frame in this transaction.
  ExecutionAccountHandleView target_account =
      EXPECT(world_state_modifier.account_state.GetHandleView(request.GetTarget())).value_checked();

  // Then look up the account which is being used for the code.
  auto code_account = TRY_WITH_RETURNED_ERROR(
      LookupCallFrameDestinationAccount(request.GetAccountUsedForCode(), resource_manager),
      EvmExecutionStatus::OUT_OF_GAS);

  if (UNLIKELY(!code_account)) {
    // The contract account does not exist. Ethereum treats this as empty bytecode, which results
    // in a successful execution with no returned data.
    return EvmExecutionStatus::SUCCESS;
  }

  if (!(*code_account)->IsContract()) {
    // The code account is not a contract, which Ethereum also treats as empty bytecode, so this
    // also results in a successful execution with no returned data.
    return EvmExecutionStatus::SUCCESS;
  }

  // Execute the contract using the EVM.
  Optional<EvmCallFrameResult> result;
  {
    // Lookup the contract code.
    ExecutionStagedContractHandle contract_code =
        world_state_modifier.GetContractHandle(*code_account);

    // Find the execution frame to use for this call frame.
    ExecutionFrame& execution_frame = GetExecutionFrame(current_stack_depth);

    // Setup the execution environment for this call frame.
    execution_frame.execution_environment.SetupExecution(
        world_state_modifier, transient_storage, request.GetTarget(), target_account->account_id,
        request, resource_manager, contract_code, current_execution_parameters->transaction_tracer);

    // Run the call frame using the interpreter.
    result = InterpreterExecute(execution_frame, contract_code);
  }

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

NO_INLINE EvmCallFrameResult TransactionExecutor::ExecuteDelegateCall(
    const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager) {
  // Fail if we're trying to execute above the call depth limit.
  if (current_stack_depth >= kMaxExecutionFrames) {
    return EvmExecutionStatus::MAX_CALL_DEPTH_EXCEEDED;
  }

  // If this is a pre-compile, execute it. There is no need to take a checkpoint before the
  // precompile, as precompiles themselves do not change state.
  if (PrecompileExecutor::IsPrecompile(request.GetAccountUsedForCode())) {
    EvmCallFrameResult result = PrecompileExecutor::ExecutePrecompile(
        request, resource_manager,
        world_state_modifier.GetChainState().CurrentVersionedParameters());
    if (UNLIKELY(result.status != EvmExecutionStatus::SUCCESS)) {
      // Consume all gas if the precompile reverts.
      RELEASE_ASSERT(result.status != EvmExecutionStatus::EXECUTION_REVERTED);
      resource_manager.ConsumeAllRemainingGas();
    }
    return result;
  }

  // Create a checkpoint before looking up any accounts (so that the Ice handles don't have to
  // re-fetch the data after our checkpoint is taken).
  Checkpoint checkpoint = CreateCheckpoint();

  // Then look up the target account, which is being used for storage. This must exist and be in the
  // CPU cache, as it is the executing account of a call frame in this transaction.
  ExecutionAccountHandleView target_account =
      EXPECT(world_state_modifier.account_state.GetHandleView(request.GetTarget())).value_checked();

  // Then look up the account which is being used for the code.
  auto code_account = TRY_WITH_RETURNED_ERROR(
      LookupCallFrameDestinationAccount(request.GetAccountUsedForCode(), resource_manager),
      EvmExecutionStatus::OUT_OF_GAS);

  if (!code_account) {
    // The contract account does not exist. Ethereum treats this as empty bytecode, which results
    // in a successful execution with no returned data.
    return EvmExecutionStatus::SUCCESS;
  }

  if (!(*code_account)->IsContract()) {
    // The code account is not a contract, which Ethereum also treats as empty bytecode, so this
    // also results in a successful execution with no returned data.
    return EvmExecutionStatus::SUCCESS;
  }

  // Execute the contract using the EVM.
  Optional<EvmCallFrameResult> result;
  {
    // Lookup the contract code.
    ExecutionStagedContractHandle contract_code =
        world_state_modifier.GetContractHandle(*code_account);

    // Find the execution frame to use for this call frame.
    ExecutionFrame& execution_frame = GetExecutionFrame(current_stack_depth);

    // Setup the execution environment for this call frame.
    execution_frame.execution_environment.SetupExecution(
        world_state_modifier, transient_storage, request.GetTarget(), target_account->account_id,
        request, resource_manager, contract_code, current_execution_parameters->transaction_tracer);

    // Run the call frame using the interpreter.
    result = InterpreterExecute(execution_frame, contract_code);
  }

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

NO_INLINE EvmCallFrameResult TransactionExecutor::ExecuteStaticCall(
    const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager) {
  // Fail if we're trying to execute above the call depth limit.
  if (current_stack_depth >= kMaxExecutionFrames) {
    return EvmExecutionStatus::MAX_CALL_DEPTH_EXCEEDED;
  }

  // If this is a pre-compile, execute it.
  if (PrecompileExecutor::IsPrecompile(request.GetAccountUsedForCode())) {
    EvmCallFrameResult result = PrecompileExecutor::ExecutePrecompile(
        request, resource_manager,
        world_state_modifier.GetChainState().CurrentVersionedParameters());
    if (UNLIKELY(result.status != EvmExecutionStatus::SUCCESS)) {
      // Consume all gas if the precompile reverts.
      RELEASE_ASSERT(result.status != EvmExecutionStatus::EXECUTION_REVERTED);
      resource_manager.ConsumeAllRemainingGas();
    }
    return result;
  }

  // Create a checkpoint before looking up any accounts (so that the Ice handles don't have to
  // re-fetch the data after our checkpoint is taken). Although this is a static call so actual
  // world state is not changing, we still need to checkpoint the warm and cold access sets when
  // using the Ethereum testing mode (and the cost of a checkpoint is very cheap).
  Checkpoint checkpoint = CreateCheckpoint();

  // Then look up the target account, which is being used for the code.
  auto target_account = TRY_WITH_RETURNED_ERROR(
      LookupCallFrameDestinationAccount(request.GetAccountUsedForCode(), resource_manager),
      EvmExecutionStatus::OUT_OF_GAS);

  if (!target_account) {
    // The target account does not exist. Ethereum treats this as empty bytecode, which results
    // in a successful execution with no returned data.
    return EvmExecutionStatus::SUCCESS;
  }

  if (!(*target_account)->IsContract()) {
    // The target account is not a contract, which Ethereum also treats as empty bytecode, so this
    // also results in a successful execution with no returned data.
    return EvmExecutionStatus::SUCCESS;
  }

  // Execute the contract using the EVM.
  Optional<EvmCallFrameResult> result;
  {
    // Lookup the contract code.
    ExecutionStagedContractHandle contract_code =
        world_state_modifier.GetContractHandle(*target_account);

    // Find the execution frame to use for this call frame.
    ExecutionFrame& execution_frame = GetExecutionFrame(current_stack_depth);

    // Setup the execution environment for this call frame.
    execution_frame.execution_environment.SetupExecution(
        world_state_modifier, transient_storage, request.GetTarget(), (*target_account)->account_id,
        request, resource_manager, contract_code, current_execution_parameters->transaction_tracer);

    // Run the call frame using the interpreter.
    result = InterpreterExecute(execution_frame, contract_code);
  }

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

NO_INLINE EvmCallFrameResult TransactionExecutor::ExecuteCreateContract(
    const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager) {
  // Fail if we're trying to execute above the call depth limit.
  if (current_stack_depth >= kMaxExecutionFrames) {
    return EvmExecutionStatus::MAX_CALL_DEPTH_EXCEEDED;
  }

  // Lookup the caller account handle, which must exist as it is already a call frame target, or the
  // transaction execution logic has checked that the sender account already exists.
  auto caller_account =
      EXPECT(world_state_modifier.account_state.GetHandleView(request.GetCaller())).value_checked();
  uint256 caller_account_balance = caller_account->GetBalance();
  std::uint64_t caller_account_nonce = caller_account->account_transaction_nonce;

  // Calculate the address of the new contract.
  Address contract_address;
  if (current_execution_parameters->created_contract_address && current_stack_depth == 0) {
    // The caller has asked us to use an explicit contract address for the created contract, but
    // this only applies to the root call frame and not any contracts which the first created
    // contract created in its init-code.
    contract_address = *current_execution_parameters->created_contract_address;
  } else {
    // Calculate the address for the new contract.
    if (auto salt = request.GetContractAddressSalt()) {
      // This contract is created via CREATE2. We need to extract the contract init code from the
      // request call data to create the contract address.
      ByteSpanConst init_code = request.GetCallData();

      // We then need to run the Keccak256 hash over the init code. The gas for this has been
      // payed in the CREATE2 implementation.
      Hash init_code_hash = Keccak256::HashData(init_code);

      // Then use this hash to calculate the address.
      contract_address = CreateContractAddressSalted(request.GetCaller(), *salt, init_code_hash);
    } else {
      // This contract is created via CREATE.
      contract_address = CreateContractAddress(request.GetCaller(), caller_account_nonce);
    }
  }

  // Add an assertion that the created address is not a precompile address. This is practically
  // impossible as the address is always the result of a hash, but we add the check here just in
  // case (and protection against us deploying to a precompile address using a manual override).
  RELEASE_ASSERT(!PrecompileExecutor::IsPrecompile(contract_address));

  // Check to see if the caller can transfer the value.
  if (caller_account_balance < request.GetValue()) {
    return EvmCallFrameResult::ErrorWithCreatedContractAddress(
        EvmExecutionStatus::INSUFFICIENT_BALANCE, contract_address);
  }

  // Check to see if incrementing the calling account's nonce will overflow.
  if (caller_account_nonce == std::numeric_limits<std::uint64_t>::max()) {
    return EvmCallFrameResult::ErrorWithCreatedContractAddress(EvmExecutionStatus::NONCE_OVERFLOW,
                                                               contract_address);
  }

  if constexpr (kTestingWithEthereumGasModel) {
    // Add the contract address to the Ethereum warm addresses set, before taking the checkpoint,
    // so that the addition persists even if the creation code reverts.
    ethereum_storage_gas_manager.MarkAddressAsWarm(contract_address);
  }

  // Increment the calling account's nonce. This is done before the checkpoint is taken as this is
  // left incremented regardless of the success of the creation.
  if (current_stack_depth == 0) {
    // This is the transaction's root call frame, meaning this is an EOA account. In this case we
    // must set the nonce to the transaction nonce + 1, instead of just incrementing, as Somnia
    // allows gaps in the EOA account nonces (see `TransactionNonceIsValid`).
    //
    // We don't change the nonce in privileged mode, the same as normal transactions.
    if (current_execution_parameters->force_increment_nonce ||
        !current_execution_parameters->privileged_execution) {
      caller_account->account_transaction_nonce = current_transaction_nonce + 1;
    }
  } else {
    // This is a contract creating a contract. Increment the account nonce.
    RELEASE_ASSERT(caller_account->IsContract());
    caller_account->account_transaction_nonce = caller_account_nonce + 1;
  }

  // Create a checkpoint after the nonce has been incremented.
  Checkpoint checkpoint = CreateCheckpoint();

  // Create the contract account, checking that it is not already in use.
  Optional<ExecutionAccountHandleView> contract_account;
  {
    contract_account = TRY_WITH_RETURNED_ERROR(
        LookupCallFrameDestinationAccount(contract_address, resource_manager),
        EvmCallFrameResult::ErrorWithCreatedContractAddress(EvmExecutionStatus::OUT_OF_GAS,
                                                            contract_address));

    if (contract_account) {
      // There is already an account at this address. Ethereum does not allow a collision unless
      // the account has a zero nonce, no storage, and no code. It does allow this contract to
      // "take" an account that contains balance.
      if (!(*contract_account)->IsEmptyExceptBalance()) {
        // This address belongs to an active account. Consume all gas and abort.
        resource_manager.ConsumeAllRemainingGas();
        return EvmCallFrameResult::ErrorWithCreatedContractAddress(
            EvmExecutionStatus::CONTRACT_ADDRESS_COLLISION, contract_address);
      }

      // This account is empty, meaning it's address is available to use.
      // Set this as the contract account and skip account creation.
      RELEASE_ASSERT((*contract_account)->contract_key == cabinet::Cabinet::ContractKey::Zero());

      // If this used to be a contract account which was destructed, the account ID may point to
      // existing storage. We take a new account ID to effectively clear this storage (as all
      // storage is namespaced by account ID).
      (*contract_account)->account_id =
          (*world_state_modifier.singleton_state.GetReference({}))->GetNewAccountId();
    } else {
      // This is a new account. Try and create it.
      contract_account = TRY_WITH_RETURNED_ERROR(
          world_state_modifier.CreateAccount(contract_address, resource_manager),
          EvmCallFrameResult::ErrorWithCreatedContractAddress(EvmExecutionStatus::OUT_OF_GAS,
                                                              contract_address));
    }
  }

  // Make this a contract account, which also initialises the account nonce to 1.
  (*contract_account)->SetAsContractAccount();

  // Stage the contract to have empty code. This is required in case the contract creation itself
  // runs a CALL for this contract. This semantics matches Ethereum.
  world_state_modifier.contract_stager.Stage(contract_address, ByteSpanConst{});

  // Transfer the value to this account.
  BalanceManager::Transfer(*caller_account, **contract_account, request.GetValue());

  // Execute the contract using the EVM.
  Optional<EvmCallFrameResult> result;
  {
    // Find the execution frame to use for this call frame.
    ExecutionFrame& execution_frame = GetExecutionFrame(current_stack_depth);

    // Use the call frame's call data as the contract code.
    ExecutionStagedContractHandle contract_code_handle{request.GetCallData()};

    // Contract creations are executed with no call data, so we copy the request for execution and
    // clear the call data.
    EvmCallFrameRequest request_to_execute = request;
    request_to_execute.ClearCallData();

    // Setup the execution environment for this call frame.
    execution_frame.execution_environment.SetupExecution(
        world_state_modifier, transient_storage, contract_address, (*contract_account)->account_id,
        request_to_execute, resource_manager, contract_code_handle,
        current_execution_parameters->transaction_tracer);

    // Run the call frame using the interpreter, using the request call data as the contract code.
    result = InterpreterExecute(execution_frame, contract_code_handle);
  }

  if (LIKELY(result->status == EvmExecutionStatus::SUCCESS)) {
    // The call frame running the init code was successful, meaning the returned data is the
    // contract's code. Check the created contract and charge the correct gas for the creation.
    if (UNLIKELY(result->data.size() >
                 chain_parameters.protocol_parameters.maximum_contract_bytecode_size)) {
      // The resulting bytecode was too large. Revert the creation.
      result = EvmExecutionStatus::MAX_CODE_SIZE_EXCEEDED;
    } else if (UNLIKELY(result->data.size() >= 1 && result->data[0] == 0xEF)) {
      // Bytecode cannot start with 0xEF since EIP-3541.
      result = EvmExecutionStatus::INVALID_CODE;
    } else {
      // Calculate the gas required to create this contract.
      std::uint64_t gas_to_create_contract = world_state_modifier.GetChainState()
                                                 .CurrentVersionedParameters()
                                                 .execution_gas_per_byte_of_created_contract_code *
          result->data.size();
      if (!resource_manager.ConsumeGas(gas_to_create_contract)) {
        // We do not have enough gas to deploy this contract. Revert the call frame.
        result = EvmExecutionStatus::OUT_OF_GAS;
      }
    }
  }

  if (LIKELY(result->status == EvmExecutionStatus::SUCCESS)) {
    // Stage this contract to be added later.
    world_state_modifier.contract_stager.Stage(contract_address, result->data);

    // Add the created contract address to our result.
    result->created_contract_address.emplace(contract_address);
    return *result;
  } else {
    // Call frame was reverted. Revert the state checkpoint.
    RevertToCheckpoint(checkpoint);

    // And consume all gas if it was not an execution revertion.
    if (result->status != EvmExecutionStatus::EXECUTION_REVERTED) {
      resource_manager.ConsumeAllRemainingGas();
    }

    // Add the created contract address to our result, even if it failed.
    result->created_contract_address.emplace(contract_address);
    return *result;
  }
}

NO_INLINE EvmCallFrameResult
TransactionExecutor::ExecuteBLSLink(const EvmCallFrameRequest& request) {
  if (!chain_parameters.protocol_parameters.allow_transaction_batches) {
    // Transaction batches are not supported on this chain, so we do not allow account links either.
    // Note that all account link transactions should have been deemed invalid, and therefore not
    // reached execution, but we also check here in the cases of simulated transactions.
    return EvmExecutionStatus::EXECUTION_REVERTED;
  }

  // This transaction is an account BLS link. Decode the account link from the transaction data.
  // Deserialisation should succeed, as this has already been checked in the validate stage.
  AccountBLSLink account_bls_link;
  RELEASE_ASSERT(smash::DeserialiseFromBuffer(request.GetCallData(), account_bls_link));

  // Link the account key at the current block number. If this fails (e.g. because a link already
  // exists), then revert.
  if (!world_state_modifier.LinkAccountBLSKey(
          world_state_modifier.GetChainState().BlockNumber(), request.GetCaller(),
          bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(
              account_bls_link.bls_public_key))) {
    return EvmExecutionStatus::EXECUTION_REVERTED;
  }

  return EvmExecutionStatus::SUCCESS;
}

void TransactionExecutor::AppendTransactionLog(
    struct EvmExecutionEnvironment& execution_environment, ByteSpanConst log_data,
    const Span<const Hash> topics) {
  // Build the log.
  auto transaction_log = EvmTransactionLog::FromSpans(
      execution_environment.GetExecutingAccountAddress(), log_data, topics);

  // Tell the tracer.
  if (current_execution_parameters->transaction_tracer) {
    current_execution_parameters->transaction_tracer->LogAdded(transaction_log);
  }

  // And add to our logs.
  transaction_logs.emplace_back(std::move(transaction_log));
}

void TransactionExecutor::QueueContractDestructAtEndOfTransaction(const Address& contract_address) {
  contracts_to_destruct_after_transaction.emplace_back(contract_address);
}

EthereumStorageGasManager& TransactionExecutor::GetEthereumStorageGasManagerForTransaction() {
  return ethereum_storage_gas_manager;
}

}  // namespace somnia