#include "somnia/execution/evm_execution_environment.h"

#include "evm_tracing.h"
#include "somnia/cabinet/contract_stager.h"
#include "somnia/execution/evm_common.h"
#include "somnia/ice/common.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/keccak.h"
#include "somnia/lib/result.h"
#include "somnia/parameters/parameters.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/balance_manager.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/state/execution_state.h"
#include <cstring>
#include <limits>
#include <optional>

namespace somnia {

void EvmExecutionEnvironment::SetupExecution(
    struct WorldStateModifier& in_world_state, TransientStorage& in_transient_storage,
    const Address& in_executing_account_address, AccountId in_executing_account_id,
    const EvmCallFrameRequest& in_request, ExecutionResourceManager& in_resource_manager,
    ExecutionStagedContractHandle& code, Optional<ExecutionTracer&> in_tracer) {
  world_state = &in_world_state;
  transient_storage = &in_transient_storage;
  request = &in_request;
  executing_account_address = in_executing_account_address;
  executing_account_id = in_executing_account_id;
  resource_manager = &in_resource_manager;
  code_being_executed = &code;
  memory.clear();
  current_memory_cost = 0;
  lazy_hash_payloads.clear();
  lazy_hash_bump_allocator.clear();
  evaluated_64_byte_lazy_hash_indices.clear();
  tracer = in_tracer;
  ClearReturnDataBuffer();
}

EvmResult<void> EvmExecutionEnvironment::RunCALL(uint256 gas_big, uint256 address, uint256 value,
                                                 uint256 args_offset_big, uint256 args_size_big,
                                                 uint256 return_offset_big, uint256 return_size_big,
                                                 uint256& output_success) {
  // Downcast the inputs.
  std::uint64_t args_offset = args_offset_big.ClampTo48Bit();
  std::uint64_t args_size = args_size_big.ClampTo48Bit();
  std::uint64_t return_offset = return_offset_big.ClampTo48Bit();
  std::uint64_t return_size = return_size_big.ClampTo48Bit();
  std::uint64_t requested_gas_limit = gas_big.ClampTo48Bit();

  // Running CALL from a STATICCALL context with a non-zero value is an error case.
  if (IsStateReadOnly() && value != 0) {
    return EvmExecutionStatus::WRITE_PROTECTION;
  }

  if constexpr (kTestingWithEthereumGasModel) {
    // Consume the gas to access the target address.
    TRY_CONSUME_GAS(
        host_interface.GetEthereumStorageGasManagerForTransaction().ConsumeAccountAccessGas(
            *resource_manager, WordToAddress(address)));
  }

  const VersionedProtocolParameters& versioned_parameters =
      world_state->GetChainState().CurrentVersionedParameters();
  if (versioned_parameters.call_value_transfer_charge && value > 0) {
    // Consume the fee for the value being transferred.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(9000));
  }

  // Before we started charging gas for the account access and creation, we charged the gas here for
  // a potentially new account. This matches Ethereum gas semantics.
  if (!versioned_parameters.charge_destination_account_access && value > 0) {
    // Consume a further 25000 gas when there is value being transferred to a non-existent account
    // (as it will create that account).
    Optional<const ExecutionAccountState&> target_account =
        EXPECT(world_state->account_state.GetConstReference(WordToAddress(address)));
    if (!target_account || target_account->IsEmpty()) {
      TRY_CONSUME_GAS(resource_manager->ConsumeGas(25000));
    }
  }

  // Try to allocate the call data and return data, consuming any gas required to expand the memory.
  const auto [call_data, return_data] = TRY(TryGetMemorySpans<2>(
      {std::make_pair(args_offset, args_size), std::make_pair(return_offset, return_size)}));

  // Calculate the gas limit for the called call frame. This is the requested limit bounded by 63/64
  // of the gas remaining.
  std::uint64_t gas_limit = std::min(requested_gas_limit, resource_manager->GetAllButOne64th());

  // And spend this full gas limit. Any unused gas gets refunded in `RunCallFrame`. This must
  // succeed as it is capped by our current gas.
  EXPECT(resource_manager->ConsumeGas(gas_limit));

  // Add a call gas stipend if the value is non-zero.
  if (UNLIKELY(versioned_parameters.call_frame_value_gas_stipend && value > 0)) {
    gas_limit += 2300;
  }

  // Build the request for this call.
  EvmCallFrameRequest call_frame_request = EvmCallFrameRequest::CallRequest(
      request->GetOrigin(), executing_account_address, WordToAddress(address), call_data, value,
      request->GetReadOnlyState());

  // And execute the call.
  return RunCallFrame(call_frame_request, gas_limit, return_data, output_success);
}

EvmResult<void>
EvmExecutionEnvironment::RunSTATICCALL(uint256 gas_big, uint256 address, uint256 args_offset_big,
                                       uint256 args_size_big, uint256 return_offset_big,
                                       uint256 return_size_big, uint256& output_success) {
  // Downcast the inputs.
  std::uint64_t args_offset = args_offset_big.ClampTo48Bit();
  std::uint64_t args_size = args_size_big.ClampTo48Bit();
  std::uint64_t return_offset = return_offset_big.ClampTo48Bit();
  std::uint64_t return_size = return_size_big.ClampTo48Bit();
  std::uint64_t requested_gas_limit = gas_big.ClampTo48Bit();

  if constexpr (kTestingWithEthereumGasModel) {
    // Consume the gas to access the target address.
    TRY_CONSUME_GAS(
        host_interface.GetEthereumStorageGasManagerForTransaction().ConsumeAccountAccessGas(
            *resource_manager, WordToAddress(address)));
  }

  // Try to allocate the call data and return data, consuming any gas required to expand the memory.
  const auto [call_data, return_data] = TRY(TryGetMemorySpans<2>(
      {std::make_pair(args_offset, args_size), std::make_pair(return_offset, return_size)}));

  // Calculate the gas limit for the called call frame. This is the requested limit bounded by 63/64
  // of the gas remaining.
  std::uint64_t gas_limit = std::min(requested_gas_limit, resource_manager->GetAllButOne64th());

  // And spend this full gas limit. Any unused gas gets refunded in `RunCallFrame`. This must
  // succeed as it is capped by our current gas.
  EXPECT(resource_manager->ConsumeGas(gas_limit));

  // Build the request for this call.
  EvmCallFrameRequest call_frame_request = EvmCallFrameRequest::StaticCallRequest(
      request->GetOrigin(), executing_account_address, WordToAddress(address), call_data);

  // And execute the call.
  return RunCallFrame(call_frame_request, gas_limit, return_data, output_success);
}

EvmResult<void>
EvmExecutionEnvironment::RunDELEGATECALL(uint256 gas_big, uint256 address, uint256 args_offset_big,
                                         uint256 args_size_big, uint256 return_offset_big,
                                         uint256 return_size_big, uint256& output_success) {
  // Downcast the inputs.
  std::uint64_t args_offset = args_offset_big.ClampTo48Bit();
  std::uint64_t args_size = args_size_big.ClampTo48Bit();
  std::uint64_t return_offset = return_offset_big.ClampTo48Bit();
  std::uint64_t return_size = return_size_big.ClampTo48Bit();
  std::uint64_t requested_gas_limit = gas_big.ClampTo48Bit();

  if constexpr (kTestingWithEthereumGasModel) {
    // Consume the gas to access the target address.
    TRY_CONSUME_GAS(
        host_interface.GetEthereumStorageGasManagerForTransaction().ConsumeAccountAccessGas(
            *resource_manager, WordToAddress(address)));
  }

  // Try to allocate the call data and return data, consuming any gas required to expand the memory.
  const auto [call_data, return_data] = TRY(TryGetMemorySpans<2>(
      {std::make_pair(args_offset, args_size), std::make_pair(return_offset, return_size)}));

  // Calculate the gas limit for the called call frame. This is the requested limit bounded by 63/64
  // of the gas remaining.
  std::uint64_t gas_limit = std::min(requested_gas_limit, resource_manager->GetAllButOne64th());

  // And spend this full gas limit. Any unused gas gets refunded in `RunCallFrame`. This must
  // succeed as it is capped by our current gas.
  EXPECT(resource_manager->ConsumeGas(gas_limit));

  // Build the request for this call.
  EvmCallFrameRequest call_frame_request = EvmCallFrameRequest::DelegateCallRequest(
      request->GetOrigin(), request->GetCaller(), executing_account_address, WordToAddress(address),
      call_data, request->GetValue(), request->GetReadOnlyState());

  // And execute the call.
  return RunCallFrame(call_frame_request, gas_limit, return_data, output_success);
}

EvmResult<void> EvmExecutionEnvironment::RunCALLCODE(
    uint256 gas_big, uint256 address, uint256 value, uint256 args_offset_big, uint256 args_size_big,
    uint256 return_offset_big, uint256 return_size_big, uint256& output_success) {
  // Downcast the inputs.
  std::uint64_t args_offset = args_offset_big.ClampTo48Bit();
  std::uint64_t args_size = args_size_big.ClampTo48Bit();
  std::uint64_t return_offset = return_offset_big.ClampTo48Bit();
  std::uint64_t return_size = return_size_big.ClampTo48Bit();
  std::uint64_t requested_gas_limit = gas_big.ClampTo48Bit();

  if constexpr (kTestingWithEthereumGasModel) {
    // Consume the gas to access the target address.
    TRY_CONSUME_GAS(
        host_interface.GetEthereumStorageGasManagerForTransaction().ConsumeAccountAccessGas(
            *resource_manager, WordToAddress(address)));
  }

  // Further gas is consumed if the value is non-zero.
  const VersionedProtocolParameters& versioned_parameters =
      world_state->GetChainState().CurrentVersionedParameters();
  if (UNLIKELY(versioned_parameters.call_code_value_transfer_charge && value > 0)) {
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(9000));
  }

  // Try to allocate the call data and return data, consuming any gas required to expand the memory.
  const auto [call_data, return_data] = TRY(TryGetMemorySpans<2>(
      {std::make_pair(args_offset, args_size), std::make_pair(return_offset, return_size)}));

  // Calculate the gas limit for the called call frame. This is the requested limit bounded by 63/64
  // of the gas remaining.
  std::uint64_t gas_limit = std::min(requested_gas_limit, resource_manager->GetAllButOne64th());

  // And spend this full gas limit. Any unused gas gets refunded in `RunCallFrame`. This must
  // succeed as it is capped by our current gas.
  EXPECT(resource_manager->ConsumeGas(gas_limit));

  // Add a call gas stipend if the value is non-zero.
  if (UNLIKELY(versioned_parameters.call_frame_value_gas_stipend && value > 0)) {
    gas_limit += 2300;
  }

  // Build the request for this call.
  EvmCallFrameRequest call_frame_request = EvmCallFrameRequest::CallCodeRequest(
      request->GetOrigin(), executing_account_address, WordToAddress(address), call_data, value,
      request->GetReadOnlyState());

  // And execute the call.
  return RunCallFrame(call_frame_request, gas_limit, return_data, output_success);
}

EvmResult<void> EvmExecutionEnvironment::RunCallFrame(const EvmCallFrameRequest& call_frame_request,
                                                      std::uint64_t gas_limit,
                                                      ByteSpan return_memory_data,
                                                      uint256& output) {
  RELEASE_ASSERT(call_frame_request.GetType() != EvmCallFrameRequest::Type::CREATE_CONTRACT &&
                 "RunCallFrame should not be used for creating contracts.");

  // Clear our return data buffer.
  ClearReturnDataBuffer();

  // Create a resource manager for the callee call frame.
  ExecutionResourceManager callee_resource_manager{
      gas_limit, world_state->GetChainState().CurrentVersionedParameters()};

  // And execute the call.
  EvmCallFrameResult result =
      host_interface.HostInterfaceCall(call_frame_request, callee_resource_manager);

  // Copy the returned data into the return data buffer, only if the result was success or an
  // execution revertion.
  if (result.status == EvmExecutionStatus::SUCCESS ||
      result.status == EvmExecutionStatus::EXECUTION_REVERTED) {
    if (return_memory_data.size() <= result.data.size()) {
      PotentiallyZeroMemcpy(return_memory_data.data(), result.data.data(),
                            return_memory_data.size());
    } else {
      // Copy as much data as possible.
      PotentiallyZeroMemcpy(return_memory_data.data(), result.data.data(), result.data.size());
    }
  }

  // And update the return data buffer.
  UpdateReturnDataBuffer(result.data);

  std::uint64_t gas_to_refund = callee_resource_manager.GetGasRemaining();
  if (world_state->GetChainState().CurrentVersionedParameters().call_frame_value_gas_stipend) {
    // Before we stopped giving out a gas stipend in call frames with non-zero value transfer, we
    // had a brief moment of time were we incorrectly added a stipend without more than that amount
    // of gas (the 9000) being charged. This meant a callee call frame could end up with more gas
    // remaining at the end of the call frame than the _caller_ had started with. When we then went
    // to refund this below, it failed the precondition in `RefundGas`.
    //
    // We briefly fixed this by capping the amount to refund to the maximum the caller started with,
    // before running a hard fork which disabled the stipend completely. This code path encodes that
    // time period.
    if (resource_manager->GetGasRemaining() + gas_to_refund >
        resource_manager->GetOriginalGasLimit()) {
      gas_to_refund = resource_manager->GetOriginalGasLimit() - resource_manager->GetGasRemaining();
    }
  }

  // Refund any unused gas back into this call frame's resource manager.
  resource_manager->RefundGas(gas_to_refund);

  // Set the output code.
  output = result.status == EvmExecutionStatus::SUCCESS ? 1 : 0;

  return ResultOk();
}

EvmResult<void> EvmExecutionEnvironment::RunCREATE(uint256 value, uint256 offset, uint256 size,
                                                   uint256& output) {
  return RunCREATEInternal(value, offset, size, output);
}

EvmResult<void> EvmExecutionEnvironment::RunCREATE2(uint256 value, uint256 offset, uint256 size,
                                                    uint256 salt, uint256& output) {
  return RunCREATEInternal(value, offset, size, output, salt);
}

EvmResult<void> EvmExecutionEnvironment::RunCREATEInternal(uint256 value, uint256 offset_big,
                                                           uint256 size_big, uint256& output,
                                                           Optional<uint256> salt) {
  if (IsStateReadOnly()) {
    return EvmExecutionStatus::WRITE_PROTECTION;
  }

  // Downcast the inputs.
  std::uint64_t offset = offset_big.ClampTo48Bit();
  std::uint64_t size = size_big.ClampTo48Bit();

  // The contract address salt is only passed with CREATE2.
  bool is_create_2 = salt.has_value();

  // Charge for the init-code gas cost.
  std::uint64_t init_code_word_size = (size + 31) / 32;
  TRY_CONSUME_GAS(resource_manager->ConsumeGas(init_code_word_size * 2));

  if (is_create_2) {
    // CREATE2 has additional hash costs.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(init_code_word_size * 6));
  }

  if (UNLIKELY(size > chain_parameters.protocol_parameters.maximum_contract_initcode_size)) {
    // The init-code is too large. Although this is also checked in the TransactionExecutor,
    // Ethereum reverts the calling call frame when this is the case, so we need to check here too.
    return EvmExecutionStatus::MAX_INIT_CODE_SIZE_EXCEEDED;
  }

  // Try obtaining the required memory span. This may consume gas if it expands memory.
  ByteSpan init_code = TRY(TryGetMemorySpan(offset, size));

  // Calculate the gas limit for the callee call frame. This is 62/64th of the current remaining
  // gas.
  std::uint64_t gas_limit = resource_manager->GetAllButOne64th();

  // Create a resource manager for the callee call frame.
  ExecutionResourceManager callee_resource_manager{
      gas_limit, world_state->GetChainState().CurrentVersionedParameters()};

  // Build the request for this call.
  EvmCallFrameRequest call_frame_request = EvmCallFrameRequest::CreateContractRequest(
      request->GetOrigin(), executing_account_address, init_code, value, salt);

  // Clear our return data buffer.
  ClearReturnDataBuffer();

  // Execute the call.
  EvmCallFrameResult result =
      host_interface.HostInterfaceCall(call_frame_request, callee_resource_manager);

  // Set the output.
  if (LIKELY(result.status == EvmExecutionStatus::SUCCESS)) {
    RELEASE_ASSERT(result.created_contract_address.has_value() &&
                   "A successful contract creation should have a created_contract_address");
    // Return the address.
    output = AddressToWord(*result.created_contract_address);
  } else {
    // Contract deployment failed, return 0.
    output = 0;
  }

  // Consume all used gas in this call frame. This must succeed as the gas limit of the callee was
  // under our current gas.
  EXPECT(resource_manager->ConsumeGas(callee_resource_manager.GetTotalGasConsumed()));

  // And update the return data buffer. When creating a contract, Ethereum only sets the return data
  // when execution reverted, otherwise it is left cleared.
  if (result.status == EvmExecutionStatus::EXECUTION_REVERTED) {
    UpdateReturnDataBuffer(result.data);
  } else {
    RELEASE_ASSERT(return_data_buffer.empty());
  }

  return ResultOk();
}

EvmCallFrameResult EvmExecutionEnvironment::RunSELFDESTRUCT(uint256 address_int) {
  // The SELFDESTRUCT routine after EIP-6780 (which we implement) is defined in Geth via the
  // `enable6780` function, where you can find the gas calculations and the op implementation.
  if (IsStateReadOnly()) {
    return EvmExecutionStatus::WRITE_PROTECTION;
  }

  // Get the address of the beneficiary.
  Address beneficiary_address = WordToAddress(address_int);

  if constexpr (kTestingWithEthereumGasModel) {
    // EIP-2929 added a cold storage fee if the beneficiary address is cold, but no fee at all if
    // the address is warm.
    EthereumStorageGasManager& gas_manager =
        host_interface.GetEthereumStorageGasManagerForTransaction();
    if (!gas_manager.AddressIsWarm(beneficiary_address)) {
      TRY_WITH_RETURNED_ERROR(resource_manager->ConsumeGas(2600), EvmExecutionStatus::OUT_OF_GAS);
      gas_manager.MarkAddressAsWarm(beneficiary_address);
    }
  }

  // Lookup the beneficiary account, and the executing contract account. The executing contract
  // account must exist.
  ExecutionAccountHandleView contract_account =
      *EXPECT(world_state->account_state.GetHandleView(executing_account_address));
  Optional<ExecutionAccountHandleView> beneficiary_account =
      EXPECT(world_state->account_state.GetHandleView(beneficiary_address));

  // Self-destructing sends all of the value from the contract's account to the beneficiary account.
  // This happens for contracts regardless of if they were created during this transaction.
  if (contract_account->GetBalance() > 0) {
    // Ethereum charges 25000 if this will cause a new account to be created, which will happen if
    // we are sending any value to an account which does not exist (or is empty).
    if (!beneficiary_account || (*beneficiary_account)->IsEmpty()) {
      TRY_WITH_RETURNED_ERROR(resource_manager->ConsumeGas(25000), EvmExecutionStatus::OUT_OF_GAS);
    }

    // Create the account if it does not exist yet.
    if (!beneficiary_account) {
      beneficiary_account = TRY_WITH_RETURNED_ERROR(
          world_state->CreateAccount(beneficiary_address, *resource_manager),
          EvmExecutionStatus::OUT_OF_GAS);
    }

    // Then transfer the money to the beneficiary account. If the beneficiary account is the
    // contract account, this will make no change.
    BalanceManager::Transfer(*contract_account, **beneficiary_account,
                             contract_account->GetBalance());
  }

  // The contract was created during this transaction if it is not yet committed.
  bool contract_created_this_transaction =
      !world_state->GetContractHandle(contract_account).IsCommitted();

  // And empty the contract account if it was created during this transaction.
  if (contract_created_this_transaction) {
    // Burn the entire remaining balance. This matches Geth in statedb.go:SelfDestruct. This
    // effectively burns the money if the beneficiary account is equal to the contract account.
    BalanceManager::Burn<kTestingWithEthereumGasModel>(*world_state, *contract_account,
                                                       contract_account->GetBalance());

    // When SELFDESTRUCT is called, the contract isn't actually destroyed until the end of the
    // transaction, and it can be called into until the end of the transaction. Queue up the
    // destruction of this contract address.
    host_interface.QueueContractDestructAtEndOfTransaction(contract_account.GetKey());
  }

  // Then stop with a successful execution.
  return EvmExecutionStatus::SUCCESS;
}

void EvmExecutionEnvironment::LazilyEvaluateHash(StackEntry& stack_entry) {
  DEBUG_ASSERT(stack_entry.stack_entry_type == StackEntryType::LAZY_HASH);

  // Load the lazy hash payload index.
  std::size_t lazy_hash_payload_index = stack_entry.unsafe_value.To64BitUnsafe();
  DEBUG_ASSERT(lazy_hash_payload_index < lazy_hash_payloads.size());
  LazyHashPayload& lazy_hash_payload = lazy_hash_payloads[lazy_hash_payload_index];

  // And evaluate the hash if it has not been evaluated yet.
  if (!lazy_hash_payload.evaluated_hash) {
    DEBUG_ASSERT(lazy_hash_payload.allocator_offset + lazy_hash_payload.num_bytes <=
                 lazy_hash_bump_allocator.size());
    ByteSpanConst hash_payload{lazy_hash_bump_allocator.data() + lazy_hash_payload.allocator_offset,
                               lazy_hash_payload.num_bytes};

    // When contracts do need to evaluate a lazy hash, they often have duplication of the hashes
    // that need to be re-evaluated. We optimise for this case by checking against the most recent N
    // evaluated hashes, and only for 64 byte hash payloads (the common size for Solidity mappings).
    if (hash_payload.size() == 64) {
      constexpr std::size_t kMaxRecentHashesToCheck = 2;
      for (std::size_t i = 0;
           i < evaluated_64_byte_lazy_hash_indices.size() && i < kMaxRecentHashesToCheck; i++) {
        std::size_t other_payload_index =
            evaluated_64_byte_lazy_hash_indices[evaluated_64_byte_lazy_hash_indices.size() - 1 - i];
        const LazyHashPayload& other_payload = lazy_hash_payloads[other_payload_index];
        DEBUG_ASSERT(other_payload.num_bytes == 64);
        DEBUG_ASSERT(other_payload.evaluated_hash);
        ByteSpanConst our_hashed_data{
            lazy_hash_bump_allocator.data() + lazy_hash_payload.allocator_offset, 64};
        ByteSpanConst other_hashed_data{
            lazy_hash_bump_allocator.data() + other_payload.allocator_offset, 64};
        if (SpanDeepEquals(our_hashed_data, other_hashed_data)) {
          // We are hashing the same data as this evaluated hash. Just use the same hash.
          lazy_hash_payload.evaluated_hash = other_payload.evaluated_hash;
        }
      }

      // And mark that this hash payload has been evaluated.
      evaluated_64_byte_lazy_hash_indices.emplace_back(lazy_hash_payload_index);
    }

    if (!lazy_hash_payload.evaluated_hash) {
      // We could not copy the hash. Evaluate it.
      lazy_hash_payload.evaluated_hash = Keccak256::HashData(hash_payload);
    }
  }

  // And convert the stack entry to the evaluated hash.
  stack_entry.unsafe_value = Uint256FromHash(*lazy_hash_payload.evaluated_hash);
  stack_entry.stack_entry_type = StackEntryType::VALUE;
}

ByteSpanConst EvmExecutionEnvironment::GetLazyHashPayload(const StackEntry& stack_entry) const {
  DEBUG_ASSERT(stack_entry.stack_entry_type == StackEntryType::LAZY_HASH);

  // Load the lazy hash payload index.
  std::size_t lazy_hash_payload_index = stack_entry.unsafe_value.To64BitUnsafe();
  DEBUG_ASSERT(lazy_hash_payload_index < lazy_hash_payloads.size());
  const LazyHashPayload& lazy_hash_payload = lazy_hash_payloads[lazy_hash_payload_index];

  // And load the hashed payload.
  DEBUG_ASSERT(lazy_hash_payload.allocator_offset + lazy_hash_payload.num_bytes <=
               lazy_hash_bump_allocator.size());
  ByteSpanConst hash_payload{lazy_hash_bump_allocator.data() + lazy_hash_payload.allocator_offset,
                             lazy_hash_payload.num_bytes};
  return hash_payload;
}

void EvmExecutionEnvironment::EnsureConsistentLazyHashResult(StackEntry& stack_entry) const {
  if (stack_entry.stack_entry_type != StackEntryType::LAZY_HASH) {
    // This is not a lazy hash, nothing to do.
    return;
  }

  // Load the lazy hash payload index.
  std::size_t lazy_hash_payload_index = stack_entry.unsafe_value.To64BitUnsafe();
  DEBUG_ASSERT(lazy_hash_payload_index < lazy_hash_payloads.size());
  const LazyHashPayload& lazy_hash_payload = lazy_hash_payloads[lazy_hash_payload_index];

  // Check if the hash has been evaluated.
  if (!lazy_hash_payload.evaluated_hash) {
    // This hash has not been evaluated, keep this as a lazy hash.
    return;
  }

  // This lazy hash has been evaluated before. Update the stack entry to the evaluated hash.
  stack_entry.unsafe_value = Uint256FromHash(*lazy_hash_payload.evaluated_hash);
  stack_entry.stack_entry_type = StackEntryType::VALUE;
}

uint256 EvmExecutionEnvironment::StaticallyResolveStackEntry(const StackEntry& stack_entry) const {
  if (stack_entry.stack_entry_type == StackEntryType::LAZY_HASH) {
    return Uint256FromHash(Keccak256::HashData(GetLazyHashPayload(stack_entry)));
  } else {
    return stack_entry.unsafe_value;
  }
}

EvmResult<void> EvmExecutionEnvironment::TryRunSLOAD(StackEntry& key, uint256& value) {
  ExecutionResourceManager* storage_resource_manager = nullptr;
  if constexpr (kTestingWithEthereumGasModel) {
    // We are using the Ethereum gas model (for testing purposes). In this case use the
    // EthereumStorageGasManager to process the gas for the SLOAD, and don't use the resource
    // manager when looking up the value in Ice.
    EthereumStorageGasManager& ethereum_storage_gas_manager =
        host_interface.GetEthereumStorageGasManagerForTransaction();

    // Get the key as an integer.
    uint256 key_integer;
    if (key.stack_entry_type == StackEntryType::LAZY_HASH) {
      key_integer = Uint256FromHash(Keccak256::HashData(GetLazyHashPayload(key)));
    } else {
      key_integer = key.unsafe_value;
    }

    // Consume the gas for the SLOAD.
    TRY_CONSUME_GAS(ethereum_storage_gas_manager.ConsumeSLOADGas(
        *resource_manager, executing_account_address, key_integer));

    // Use a separate infinite gas resource manager below to make Ice not consume gas in this call
    // frame.
    static thread_local VersionedProtocolParameters versioned_parameters;
    static thread_local ExecutionResourceManager kInfiniteResourceManager{kMaxPossibleGas,
                                                                          versioned_parameters};
    storage_resource_manager = &kInfiniteResourceManager;
  } else {
    // Otherwise use our resource manager for the Ice reads.
    storage_resource_manager = resource_manager;

    // And consume a base cost for the read.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(100));
  }

  // Ensure we are using the evaluated result if it has ever been evaluated.
  EnsureConsistentLazyHashResult(key);

  // Try getting this key.
  if (key.stack_entry_type == StackEntryType::LAZY_HASH) {
    // This SLOAD is loading a key using the result of a hash. Extract the payload.
    ByteSpanConst hash_payload = GetLazyHashPayload(key);

    // And load this key from the contract storage.
    value = TRY_CONSUME_GAS(ContractStorage::ReadHashedKey(
        world_state->GetChainState().CurrentVersionedParameters(), hash_payload,
        executing_account_id, *world_state, *storage_resource_manager));
  } else {
    // This SLOAD is loading a key from an integer.
    const uint256& integer_key = key.unsafe_value;

    // And load this key from the contract storage.
    value = TRY_CONSUME_GAS(ContractStorage::ReadIntegerKey(
        world_state->GetChainState().CurrentVersionedParameters(), integer_key,
        executing_account_id, *world_state, *storage_resource_manager));
  }

  if (UNLIKELY(tracer)) {
    if (world_state->IsSimulating() && key.stack_entry_type == StackEntryType::LAZY_HASH) {
      // We are simulating a read to a LAZY_HASH value. If this is a simulation based on a
      // recording, the original execution (which called `ReadHashedKey`) will have looked up the
      // type B contract key for this entry, but not the type B index contract key. This means that
      // the type B index entry will not have been added to the recording.
      //
      // This is not a problem for the re-execution, as the re-execution will also not lookup the
      // type B index key, but it _is_ a problem if the tracer wishes to call `LookupIntegerKey`
      // with the storage slot key, as that requires access to the type B index key. We therefore
      // explicitly add this index entry to the simulator in this case.
      ContractStorage::AllowHashedKeyToBeLookedUpFromRecording(GetLazyHashPayload(key),
                                                               executing_account_id, *world_state);
    }

    // Then notify the tracer that this storage slot was accessed.
    tracer->StorageSlotAccessed(executing_account_address, StaticallyResolveStackEntry(key), value);
  }

  return ResultOk();
}

EvmResult<void> EvmExecutionEnvironment::TryRunSSTORE(StackEntry& key, uint256 value) {
  if (IsStateReadOnly()) {
    return EvmExecutionStatus::WRITE_PROTECTION;
  }

  ExecutionResourceManager* storage_resource_manager = nullptr;
  if constexpr (kTestingWithEthereumGasModel) {
    // We are using the Ethereum gas model (for testing purposes). In this case use the
    // EthereumStorageGasManager to process the gas for the SSTORE, and don't use the resource
    // manager when looking up the value in Ice.
    EthereumStorageGasManager& ethereum_storage_gas_manager =
        host_interface.GetEthereumStorageGasManagerForTransaction();

    // Get the key as an integer.
    uint256 key_integer;
    if (key.stack_entry_type == StackEntryType::LAZY_HASH) {
      key_integer = Uint256FromHash(Keccak256::HashData(GetLazyHashPayload(key)));
    } else {
      key_integer = key.unsafe_value;
    }

    // Consume the gas for the SSTORE.
    TRY_CONSUME_GAS(ethereum_storage_gas_manager.ConsumeSSTOREGas(
        *resource_manager, *world_state, executing_account_id, executing_account_address,
        key_integer, value));

    // Use a separate infinite gas resource manager below to make Ice not consume gas in this call
    // frame.
    static thread_local VersionedProtocolParameters versioned_parameters;
    static thread_local ExecutionResourceManager kInfiniteResourceManager{kMaxPossibleGas,
                                                                          versioned_parameters};
    storage_resource_manager = &kInfiniteResourceManager;
  } else {
    // Otherwise use our resource manager for the Ice reads.
    storage_resource_manager = resource_manager;

    // And consume a base cost for the read.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(100));
  }

  // Ensure we are using the evaluated result if it has ever been evaluated.
  EnsureConsistentLazyHashResult(key);

  // Try getting or creating this key.
  uint256 value_before_write;
  if (key.stack_entry_type == StackEntryType::LAZY_HASH) {
    // This SSTORE is storing a key using the result of a hash. Extract the payload.
    ByteSpanConst hash_payload = GetLazyHashPayload(key);

    // And set this key using the contract storage.
    value_before_write = TRY_CONSUME_GAS(ContractStorage::WriteHashedKey(
        world_state->GetChainState().CurrentVersionedParameters(), hash_payload,
        executing_account_id, *world_state, value, *storage_resource_manager));
  } else {
    // This SSTORE is storing a key from an integer.
    const uint256& integer_key = key.unsafe_value;

    // And set this key using the contract storage.
    value_before_write = TRY_CONSUME_GAS(ContractStorage::WriteIntegerKey(
        world_state->GetChainState().CurrentVersionedParameters(), integer_key,
        executing_account_id, *world_state, value, *storage_resource_manager));
  }

  if (UNLIKELY(tracer)) {
    if (world_state->IsSimulating() && key.stack_entry_type == StackEntryType::LAZY_HASH) {
      // See the comment in `TryRunSLOAD` for why we need to call this.
      ContractStorage::AllowHashedKeyToBeLookedUpFromRecording(GetLazyHashPayload(key),
                                                               executing_account_id, *world_state);
    }

    // Then notify the tracer that this storage slot was accessed.
    tracer->StorageSlotAccessed(executing_account_address, StaticallyResolveStackEntry(key),
                                value_before_write);
  }

  return ResultOk();
}

void EvmExecutionEnvironment::ClearMemory() {
  memory.clear();
}

ByteSpanConst EvmExecutionEnvironment::GetMemory() {
  return memory;
}

}  // namespace somnia