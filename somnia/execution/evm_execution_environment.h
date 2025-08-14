#pragma once

#include "ethereum_storage_gas_manager.h"
#include "evm_common.h"
#include "somnia/cabinet/contract_stager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/optional.h"
#include "somnia/state/balance_manager.h"
#include "somnia/state/execution_chain_state.h"
#include "somnia/state/execution_resource_manager.h"
#include "somnia/state/execution_state.h"

#include <optional>

namespace somnia {

// These are analagous to the go-ethereum errors in core/vm/errors.go.
enum class EvmExecutionStatus {
  SUCCESS = 0,
  OUT_OF_GAS = 1,
  MAX_CALL_DEPTH_EXCEEDED = 2,
  INSUFFICIENT_BALANCE = 3,
  CONTRACT_ADDRESS_COLLISION = 4,
  EXECUTION_REVERTED = 5,
  MAX_CODE_SIZE_EXCEEDED = 6,
  WRITE_PROTECTION = 7,
  MAX_INIT_CODE_SIZE_EXCEEDED = 8,
  INVALID_JUMP = 9,
  RETURN_DATA_OUT_OF_BOUNDS = 10,
  GAS_OVERFLOW = 11,
  INVALID_CODE = 12,
  NONCE_OVERFLOW = 13,
  STACK_OUT_OF_BOUNDS = 14,
  INVALID_OPCODE = 15,
  PRECOMPILE_REVERTED = 16,
};

template <typename T>
using EvmResult = Result<T, EvmExecutionStatus>;

#define TRY_CONSUME_GAS(expr) TRY_WITH_ERROR(expr, EvmExecutionStatus::OUT_OF_GAS)

// This is the response data for all EVM call frame types.
// Any changes to the properties of this struct must be mirrored by the Prism assembler, implemented
// in `AssemblerEngine::AssembleEVMCallFrameResult`.
struct EvmCallFrameResult {
  // The status of the call frame.
  EvmExecutionStatus status = EvmExecutionStatus::SUCCESS;

  // This is the returned data, in the case of SUCCESS, or EXECUTION_REVERTED.
  ByteSpanConst data;

  // For create call frames, this is the contract address which was created.
  Optional<Address> created_contract_address;

  EvmCallFrameResult(EvmExecutionStatus status) : status{status} {}

  static EvmCallFrameResult SuccessWithData(ByteSpanConst data) {
    EvmCallFrameResult result;
    result.status = EvmExecutionStatus::SUCCESS;
    result.data = data;
    return result;
  }

  static EvmCallFrameResult ExecutionRevertedWithData(ByteSpanConst data) {
    EvmCallFrameResult result;
    result.status = EvmExecutionStatus::EXECUTION_REVERTED;
    result.data = data;
    return result;
  }

  static EvmCallFrameResult ErrorWithCreatedContractAddress(EvmExecutionStatus status,
                                                            Address created_contract_address) {
    EvmCallFrameResult result;
    result.status = status;
    result.created_contract_address = created_contract_address;
    return result;
  }

  bool operator==(const EvmCallFrameResult& other) const {
    return status == other.status && SpanDeepEquals(data, other.data) &&
        created_contract_address == other.created_contract_address;
  }

private:
  EvmCallFrameResult() = default;
};

// This is the host interface to the outside system.
struct EvmHostInterface {
  virtual ~EvmHostInterface() = default;

  virtual EvmCallFrameResult HostInterfaceCall(const EvmCallFrameRequest& request,
                                               ExecutionResourceManager& resource_manager) = 0;

  // Adds a line to the transaction log. If any logs are added from a context that is later reverted
  // then these logs should be removed by the implementor of this interface.
  virtual void AppendTransactionLog(struct EvmExecutionEnvironment& execution_environment,
                                    ByteSpanConst log_data, const Span<const Hash> topics) = 0;

  // When SELFDESTRUCT is called, the contract isn't actually destroyed until the end of the
  // transaction, and it can be called into until the end of the transaction. This queues the
  // contract to be destroyed.
  virtual void QueueContractDestructAtEndOfTransaction(const Address& contract_address) = 0;

  // When testing with the Ethereum gas model, this tracks the current "warm" and "cold" state which
  // is used during gas calculations. This is shared throughout an entire transaction. We use a
  // getter in the host interface to avoid plumbing the gas manager in and out of the execution
  // environment conditional on SOMNIA_TESTING_WITH_ETHEREUM_GAS_MODEL.
  //
  // This defaults to an implementation that just crashes so that test cases not using Ethereum gas
  // mode don't have to store a gas manager.
  virtual EthereumStorageGasManager& GetEthereumStorageGasManagerForTransaction() {
    static EthereumStorageGasManager kUnusedGasManager;
    RELEASE_ASSERT(false);
    return kUnusedGasManager;
  }
};

// This is the runtime environment of an EVM call frame, whether interpreted or compiled.
struct EvmExecutionEnvironment {
  // Each entry in the EVM stack can be one of these types.
  enum class StackEntryType { VALUE = 0, LAZY_HASH = 1 };
  struct StackEntry {
    uint256 unsafe_value;
    StackEntryType stack_entry_type;

    static StackEntry FromValue(uint256 value) {
      StackEntry stack_entry;
      stack_entry.stack_entry_type = StackEntryType::VALUE;
      stack_entry.unsafe_value = value;
      return stack_entry;
    }

    bool operator==(const StackEntry& other) const = default;
    bool operator!=(const StackEntry& other) const = default;

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "StackEntry({}:{})", stack_entry_type, unsafe_value);
    }
  };

  EvmExecutionEnvironment(const ChainParameters& chain_parameters, EvmHostInterface& host_interface)
  : chain_parameters{chain_parameters}, host_interface{host_interface} {}

  const EvmCallFrameRequest& GetRequest() const {
    return *request;
  }

  // Gets the account that this contract is being executed under. This is the account that is used
  // for contract storage (SSTORE/SLOAD), as well as for opcodes such as ADDRESS and SELFBALANCE.
  //
  // In most cases, this is simply the address of the contract being executed, but sometimes it may
  // be different (e.g. when executing the init code for contract creation, or in
  // CALLCODE/DELEGATECALLs).
  const Address& GetExecutingAccountAddress() const {
    return executing_account_address;
  }

  ExecutionResourceManager& GetExecutionResourceManager() {
    return *resource_manager;
  }

  // This request must outlive the next call to SetupExecution.
  void SetupExecution(struct WorldStateModifier& world_state, TransientStorage& transient_storage,
                      const Address& executing_account_address, AccountId executing_account_id,
                      const EvmCallFrameRequest& in_request,
                      ExecutionResourceManager& in_resource_manager,
                      ExecutionStagedContractHandle& code,
                      Optional<struct ExecutionTracer&> tracer);

  // Methods which include a large amount of assembly are not inlined, to avoid the size of the
  // compiled programs blowing up.
  EvmResult<void> TryRunSSTORE(StackEntry& key, uint256 value);
  EvmResult<void> TryRunSLOAD(StackEntry& key, uint256& value);
  void ClearMemory();
  ByteSpanConst GetMemory();
  EvmResult<void> RunCALL(uint256 gas, uint256 address, uint256 value, uint256 args_offset,
                          uint256 args_size, uint256 return_offset, uint256 return_size,
                          uint256& output_success);
  EvmResult<void> RunSTATICCALL(uint256 gas, uint256 address, uint256 args_offset,
                                uint256 args_size, uint256 return_offset, uint256 return_size,
                                uint256& output_success);
  EvmResult<void> RunCREATE(uint256 value, uint256 offset, uint256 size, uint256& output);
  EvmResult<void> RunCALLCODE(uint256 gas, uint256 address, uint256 value, uint256 args_offset,
                              uint256 args_size, uint256 ret_offset, uint256 ret_size,
                              uint256& output);
  EvmResult<void> RunDELEGATECALL(uint256 gas, uint256 address, uint256 args_offset,
                                  uint256 args_size, uint256 ret_offset, uint256 ret_size,
                                  uint256& output);
  EvmResult<void> RunCREATE2(uint256 value, uint256 offset, uint256 size, uint256 salt,
                             uint256& output);
  EvmCallFrameResult RunSELFDESTRUCT(uint256 address);

  FORCE_INLINE EvmResult<void> RunKECCAK256(uint256 offset_big, uint256 size_big,
                                            StackEntry& output) {
    // We don't hash KECCAK256 ops immediately, instead choosing to lazily hash them only when
    // they are used in an operation.
    //
    // This is because they are often only used for storage operations, in which case we can
    // special case this situation and avoid calculating the hash altogether.

    // Downcast the inputs.
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // And charge the gas. The static gas has already been applied by the interpreter or Prism.
    const VersionedProtocolParameters& versioned_parameters =
        world_state->GetChainState().CurrentVersionedParameters();
    std::uint64_t minimum_word_size = MinimumWordSize(size);
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(
        versioned_parameters.additional_keccak_base_execution_gas +
        (versioned_parameters.keccak_word_execution_gas * minimum_word_size)));

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpanConst data_to_hash = TRY(TryGetMemorySpan(offset, size));

    // And create the lazy hashed payload entry.
    LazyHashPayload lazy_hash_payload;
    lazy_hash_payload.allocator_offset = lazy_hash_bump_allocator.size();
    lazy_hash_payload.num_bytes = size;
    std::size_t lazy_hash_index = lazy_hash_payloads.size();
    lazy_hash_payloads.emplace_back(lazy_hash_payload);

    // And copy the hashed memory into the bump allocator.
    lazy_hash_bump_allocator.resize(lazy_hash_bump_allocator.size() + size);
    PotentiallyZeroMemcpy(lazy_hash_bump_allocator.data() + lazy_hash_payload.allocator_offset,
                          data_to_hash.data(), size);

    // And store the result as a lazy hash stack entry.
    output.stack_entry_type = StackEntryType::LAZY_HASH;
    output.unsafe_value = lazy_hash_index;
    return ResultOk{};
  }

  EvmResult<void> RunEXP(uint256 a, uint256 exponent, uint256& output) {
    // Count the number of contiguous null bytes to calculate
    // how many bytes are actually used for the exponent
    uint num_nulls = 0;
    const auto& exponent_bytes = GetUint256Bytes(exponent);
    for (std::size_t i = 0; i < 32; i++) {
      if (exponent_bytes[31 - i] == 0) {
        num_nulls++;
      } else {
        break;
      }
    }

    TRY_CONSUME_GAS(resource_manager->ConsumeGas((32 - num_nulls) * 50));
    output = Uint256Exp(a, exponent);
    return ResultOk{};
  }

  FORCE_INLINE EvmResult<void> RunADDMOD(uint256 a, uint256 b, uint256 n, uint256& output) {
    // Charge the additional gas for the 512 bit arithmetic.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(world_state->GetChainState()
                                                     .CurrentVersionedParameters()
                                                     .additional_512_bit_modular_execution_gas));

    if (n == 0) {
      output = 0;
    } else {
      output = Uint256AddMod(a, b, n);
    }
    return ResultOk();
  }

  FORCE_INLINE EvmResult<void> RunMULMOD(uint256 a, uint256 b, uint256 n, uint256& output) {
    // Charge the additional gas for the 512 bit arithmetic.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(world_state->GetChainState()
                                                     .CurrentVersionedParameters()
                                                     .additional_512_bit_modular_execution_gas));

    if (n == 0) {
      output = 0;
    } else {
      output = Uint256MulMod(a, b, n);
    }
    return ResultOk();
  }

  FORCE_INLINE void RunBYTE(uint256 i_big, uint256 x, uint256& output) {
    // Downcast i.
    auto i_result = i_big.To48Bit();

    // Return 0 if offset is out of range
    if (!i_result || i_result.value() > 31) {
      output = 0;
    } else {
      output = GetUint256Bytes(x)[31 - i_result.value()];
    }
  }

  void RunCALLVALUE(uint256& value) {
    value = request->GetValue();
  }

  void RunCALLER(uint256& value) {
    value = AddressToWord(request->GetCaller());
  }

  void RunCALLDATASIZE(uint256& output) {
    output = request->GetCallData().size();
  }

  EvmResult<void> RunCALLDATALOAD(uint256 i_big, uint256& output) {
    // Downcast the input.
    std::uint64_t i = i_big.ClampTo48Bit();

    // Load as many bytes as we can up to 32.
    output = 0;
    std::size_t num_bytes_to_copy = 32;
    if (i >= request->GetCallData().size()) {
      num_bytes_to_copy = 0;
      i = 0;
    } else if (i + 32 > request->GetCallData().size()) {
      DEBUG_ASSERT(request->GetCallData().size() >= i);
      num_bytes_to_copy = request->GetCallData().size() - i;
    }
    PotentiallyZeroMemcpy(&output, request->GetCallData().data() + i, num_bytes_to_copy);

    // Swap the endian.
    output = SwapEndian<uint256>(output);
    return ResultOk();
  }

  EvmResult<void> RunCALLDATACOPY(uint256 dest_offset_big, uint256 offset_big, uint256 size_big) {
    // Downcast the inputs.
    std::uint64_t dest_offset = dest_offset_big.ClampTo48Bit();
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Charge the gas.
    std::uint64_t minimum_word_size = MinimumWordSize(size);
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(3 * minimum_word_size));

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan dest_span = TRY(TryGetMemorySpan(dest_offset, size));

    // Find how many bytes we can copy from the call data.
    std::size_t bytes_to_copy = static_cast<std::size_t>(size);
    if (offset >= request->GetCallData().size()) {
      bytes_to_copy = 0;
      offset = 0;
    } else if (offset + size > request->GetCallData().size()) {
      DEBUG_ASSERT(request->GetCallData().size() >= offset);
      bytes_to_copy = request->GetCallData().size() - offset;
    }

    // Copy the bytes from the calldata.
    PotentiallyZeroMemcpy(dest_span.data(), request->GetCallData().data() + offset, bytes_to_copy);

    // Fill the remaining bytes with zeros.
    DEBUG_ASSERT(size >= bytes_to_copy);
    PotentiallyZeroMemset(dest_span.data() + bytes_to_copy, 0, size - bytes_to_copy);

    return ResultOk{};
  }

  void RunCODESIZE(uint256& output) {
    output = (*code_being_executed)->size();
  }

  EvmResult<void> RunCODECOPY(uint256 dest_offset_big, uint256 code_offset_big, uint256 size_big) {
    // Downcast the inputs.
    std::uint64_t dest_offset = dest_offset_big.ClampTo48Bit();
    std::uint64_t code_offset = code_offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Charge the gas.
    std::uint64_t minimum_word_size = MinimumWordSize(size);
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(3 * minimum_word_size));

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan dest_span = TRY(TryGetMemorySpan(dest_offset, size));

    // Find how many bytes we can copy from the code.
    std::size_t bytes_to_copy = static_cast<std::size_t>(size);
    if (code_offset >= (*code_being_executed)->size()) {
      bytes_to_copy = 0;
    } else if (code_offset + size > (*code_being_executed)->size()) {
      DEBUG_ASSERT((*code_being_executed)->size() >= code_offset);
      bytes_to_copy = (*code_being_executed)->size() - code_offset;
    }

    // Copy the bytes from the code.
    PotentiallyZeroMemcpy(dest_span.data(), (*code_being_executed)->data() + code_offset,
                          bytes_to_copy);

    // Fill the remaining bytes with zeros.
    DEBUG_ASSERT(size >= bytes_to_copy);
    PotentiallyZeroMemset(dest_span.data() + bytes_to_copy, 0, size - bytes_to_copy);

    return ResultOk{};
  }

  EvmResult<void> RunRETURNDATACOPY(uint256 dest_offset_big, uint256 offset_big, uint256 size_big) {
    // Downcast the inputs.
    std::uint64_t dest_offset = dest_offset_big.ClampTo48Bit();
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Charge dynamic gas.
    std::uint64_t minimum_word_size = MinimumWordSize(size);
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(3 * minimum_word_size));

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan dest_span = TRY(TryGetMemorySpan(dest_offset, size));

    if (LIKELY(offset + size <= return_data_buffer.size())) {
      // This request fully fits within our return data buffer.
      PotentiallyZeroMemcpy(dest_span.data(), return_data_buffer.data() + offset, size);
    } else {
      // This request is out of bounds of the return data buffer. In this case Ethereum exits with
      // an error.
      return EvmExecutionStatus::RETURN_DATA_OUT_OF_BOUNDS;
    }

    return ResultOk{};
  }

  void RunADDRESS(uint256& output) {
    output = AddressToUint256(executing_account_address);
  }

  EvmResult<void> RunBALANCE(uint256 address_int, uint256& output) {
    // Lookup the account.
    Address address = WordToAddress(address_int);
    Optional<ExecutionAccountHandleView> account = TRY(LookupAccountHandle(address));

    if (account) {
      output = (*account)->GetBalance();
    } else {
      output = 0;
    }

    return ResultOk{};
  }

  void RunORIGIN(uint256& output) {
    RELEASE_ASSERT(request != nullptr);
    output = AddressToWord(request->GetOrigin());
  }

  void RunGASPRICE(uint256& output) {
    // We don't currently separate the base fee and priority fee for gas.
    // Return the fixed gas fee set by the protocol parameter.
    output = world_state->GetChainState().GetGasPriceOracle().ExecutionGasPrice();
  }

  EvmResult<void> RunEXTCODESIZE(uint256 address_int, uint256& output) {
    // Lookup the account.
    Address address = WordToAddress(address_int);
    Optional<ExecutionAccountHandleView> account = TRY(LookupAccountHandle(address));

    if (!account) {
      // The account does not exist.
      output = 0;
      return ResultOk{};
    }

    if (!(*account)->IsContract()) {
      // If the account isn't a contract, we return code size as 0.
      output = 0;
      return ResultOk{};
    }

    // TODO: this should behave differently with EOFv1 contracts.
    auto contract_handle = world_state->GetContractHandle(*account);
    output = contract_handle->size();
    return ResultOk{};
  }

  EvmResult<void> RunEXTCODECOPY(uint256 address_int, uint256 dest_offset_big, uint256 offset_big,
                                 uint256 size_big) {
    // Downcast the inputs.
    std::uint64_t dest_offset = dest_offset_big.ClampTo48Bit();
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Charge the gas for the copy.
    std::uint64_t minimum_word_size = MinimumWordSize(size);
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(3 * minimum_word_size));

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan dest_span = TRY(TryGetMemorySpan(dest_offset, size));

    // Lookup the account, which consumes gas for the account lookup.
    Address address = WordToAddress(address_int);
    Optional<ExecutionAccountHandleView> account = TRY(LookupAccountHandle(address));

    if (!account) {
      // Contract address does not exist. Copy zeroes to the destination.
      PotentiallyZeroMemset(dest_span.data(), 0, size);
      return ResultOk{};
    }

    if (!(*account)->IsContract()) {
      // If the account isn't a contract then any copies are out of bounds, so we just copy zeroes.
      PotentiallyZeroMemset(dest_span.data(), 0, size);
      return ResultOk{};
    }
    auto contract_handle = world_state->GetContractHandle(*account);

    if (offset >= contract_handle->size()) {
      // The range is completely out of bounds of the contract, so we set all zeroes.
      PotentiallyZeroMemset(dest_span.data(), 0, size);
    } else if (offset + size >= contract_handle->size()) {
      // The range is partially out of bounds of the contract, so we partially copy from contract,
      // partially set to zeroes.
      auto size_in_contract = contract_handle->size() - offset;

      PotentiallyZeroMemcpy(dest_span.data(), contract_handle->data() + offset, size_in_contract);
      PotentiallyZeroMemset(dest_span.data() + size_in_contract, 0, size - size_in_contract);
    } else {
      // The range is entirely inside the contract, so we just copy from contract code.
      PotentiallyZeroMemcpy(dest_span.data(), contract_handle->data() + offset, size);
    }

    return ResultOk{};
  }

  FORCE_INLINE void RunRETURNDATASIZE(uint256& output) {
    output = return_data_buffer.size();
  }

  EvmResult<void> RunEXTCODEHASH(uint256 address_int, uint256& output) {
    // Lookup the account, which consumes gas for the account lookup.
    Address address = WordToAddress(address_int);
    Optional<ExecutionAccountHandleView> account = TRY(LookupAccountHandle(address));
    if (!account || (*account)->IsEmpty()) {
      // Account doesn't exist or is empty.
      output = 0;
      return ResultOk{};
    }

    if (!(*account)->IsContract()) {
      // If not a contract (i.e. the account has no code), then we return the empty hash.
      Hash empty_hash = Keccak256::EmptyHash();
      output = HashToWord(empty_hash);
      return ResultOk{};
    }

    // Get the contract code.
    auto contract_data = world_state->GetContractHandle(*account);

    if constexpr (!kTestingWithEthereumGasModel) {
      // Ethereum stores the contract code hash in the account state, so it does need to run any
      // hashing calculations in this op code. Somnia, however, does not store the code hash, so we
      // have to actually run the SHA3 hashing in this implementation. We charge the same gas as
      // KECCAK256 to do this.
      std::uint64_t minimum_word_size = (contract_data->size() + 31) / 32;
      const VersionedProtocolParameters& versioned_parameters =
          world_state->GetChainState().CurrentVersionedParameters();
      std::uint64_t hashing_gas = 30 + versioned_parameters.additional_keccak_base_execution_gas +
          (versioned_parameters.keccak_word_execution_gas * minimum_word_size);
      TRY_CONSUME_GAS(resource_manager->ConsumeGas(hashing_gas));
    }

    // Hash the contract code.
    Hash contract_hash = Keccak256::HashData(*contract_data);
    output = HashToWord(contract_hash);
    return ResultOk{};
  }

  EvmResult<void> RunBLOCKHASH(uint256 block_number_big, uint256& output) {
    std::uint64_t block_number = block_number_big.ClampTo48Bit();
    output = Uint256FromHash(world_state->GetChainState().BlockHash(block_number));
    return ResultOk();
  }

  void RunCOINBASE(uint256& output) {
    output = AddressToUint256(world_state->GetChainState().CoinbaseAddress());
  }

  void RunTIMESTAMP(uint256& output) {
    // Ethereum gives back the timestamp in seconds, so we floor the milliseconds.
    output = world_state->GetChainState().Timestamp() / 1000;
  }

  void RunNUMBER(uint256& output) {
    output = world_state->GetChainState().BlockNumber();
  }

  void RunPREVRANDAO(uint256& output) {
    output = world_state->GetChainState().RANDAOMix();
  }

  void RunGASLIMIT(uint256& output) {
    // We always use the fixed execution gas limit which Somnia has. Note that Ethereum will use the
    // total gas limit of all transactions in the block, but we don't track that in the
    // ConsensusBlock, so we just use the maximum possible gas limit.
    output = chain_parameters.protocol_parameters.maximum_execution_gas_per_consensus_block;
  }

  void RunCHAINID(uint256& output) {
    output = chain_parameters.protocol_parameters.chain_id;
  }

  FORCE_INLINE EvmResult<void> RunSELFBALANCE(uint256& output) {
    // This is semantially equivalent to calling BALANCE with ADDRESS as parameter but with a
    // static, significantly reduced gas cost. Note that we've followed EVM gas consumption rules
    // and not consume `resource_manager` on the ice query below.
    //
    // This is valid as the executing account will be in the Ice (and CPU) cache anyway so will cost
    // around 15ns to lookup.
    //
    // The executing account must always exist.
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(world_state->GetChainState()
                                                     .CurrentVersionedParameters()
                                                     .additional_self_balance_execution_gas));
    auto account_result =
        EXPECT(world_state->account_state.GetHandleView(executing_account_address)).value_checked();
    output = account_result->GetBalance();
    return ResultOk();
  }

  void RunBASEFEE(uint256& output) {
    if constexpr (kTestingWithEthereumGasModel) {
      output = chain_parameters.protocol_parameters.ethereum_compatibility_parameters.base_fee;
    } else {
      output = world_state->GetChainState().GetGasPriceOracle().ExecutionGasPrice();
    }
  }

  void RunBLOBHASH(uint256 index, uint256& output) {
    // We don't support Ethereum blobs, so we respond assuming the transaction has no blobs.
    output = 0;
  }

  void RunBLOBBASEFEE(uint256& output) {
    if constexpr (kTestingWithEthereumGasModel) {
      output = chain_parameters.protocol_parameters.ethereum_compatibility_parameters.blob_base_fee;
    } else {
      // Somnia does not support blobs.
      output = 0;
    }
  }

  FORCE_INLINE EvmResult<void> RunMSTORE(uint256 offset_big, uint256 value) {
    // Downcast the offset.
    std::uint64_t offset = offset_big.ClampTo48Bit();

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan dest_span = TRY(TryGetMemorySpan(offset, 32));

    // Swap the endian.
    value = SwapEndian<uint256>(value);

    // Store a 32-byte word.
    memcpy(dest_span.data(), &value, 32);

    return ResultOk();
  }

  FORCE_INLINE EvmResult<void> RunMSTORE8(uint256 offset_big, uint256 value_big) {
    // Get the byte.
    std::uint8_t value = GetUint256Bytes(value_big)[0];

    // Downcast the offset.
    std::uint64_t offset = offset_big.ClampTo48Bit();

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan dest_byte = TRY(TryGetMemorySpan(offset, 1));

    // Store single byte.
    memcpy(dest_byte.data(), &value, 1);

    return ResultOk();
  }

  FORCE_INLINE EvmResult<void> RunMLOAD(uint256 offset_big, uint256& value) {
    // Downcast the offset.
    std::uint64_t offset = offset_big.ClampTo48Bit();

    // Try to get the memory span (expanding the memory as needed). This may consume gas.
    ByteSpan memory_word = TRY(TryGetMemorySpan(offset, 32));

    // Load a 32-byte word.
    memcpy(&value, memory_word.data(), 32);

    // Swap the endian.
    value = SwapEndian<uint256>(value);

    return ResultOk();
  }

  FORCE_INLINE EvmResult<void> RunMCOPY(uint256 dest_offset_big, uint256 offset_big,
                                        uint256 size_big) {
    // Downcast the values.
    std::uint64_t dest_offset = dest_offset_big.ClampTo48Bit();
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Consume the gas for the copy.
    std::uint64_t size_words = (size + 31) / 32;
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(3 * size_words));

    // Try to get the memory spans (expanding the memory as needed). This may consume gas.
    auto [dest_span, src_span] = TRY(
        TryGetMemorySpans<2>({std::make_pair(dest_offset, size), std::make_pair(offset, size)}));

    // MMOVE should behave as if an intermediate buffer was used in the case of overlapping memory
    // and `memmove` accounts for this.
    PotentiallyZeroMemmove(dest_span.data(), src_span.data(), size);

    return ResultOk();
  }

  FORCE_INLINE void RunMSIZE(uint256& value) {
    value = memory.size();
  }

  FORCE_INLINE void RunGAS(uint256& output) {
    output = resource_manager->GetGasRemaining();
  }

  FORCE_INLINE EvmResult<void> RunTSTORE(uint256 key, uint256 value) {
    if (IsStateReadOnly()) {
      return EvmExecutionStatus::WRITE_PROTECTION;
    }

    DEBUG_ASSERT(transient_storage != nullptr);
    transient_storage->Set(executing_account_id, key, value);
    return ResultOk();
  }

  FORCE_INLINE void RunTLOAD(uint256 key, uint256& value) {
    DEBUG_ASSERT(transient_storage != nullptr);
    value = transient_storage->Get(executing_account_id, key);
  }

  FORCE_INLINE static Hash GetLogTopic(uint256 topic) {
    // Convert the little-endian topic to a big-endian hash.
    topic = SwapEndian(topic);
    Hash topic_hash;
    static_assert(sizeof(topic) == sizeof(topic_hash));
    memcpy(&topic_hash, &topic, sizeof(topic));
    return topic_hash;
  }

  FORCE_INLINE EvmResult<void> RunLOG0(uint256 offset, uint256 size) {
    return RunLOG(offset, size, Span<const Hash>());
  }

  FORCE_INLINE EvmResult<void> RunLOG1(uint256 offset, uint256 size, uint256 topic) {
    std::array<Hash, 1> topics{GetLogTopic(topic)};
    return RunLOG(offset, size, topics);
  }

  FORCE_INLINE EvmResult<void> RunLOG2(uint256 offset, uint256 size, uint256 topic_a,
                                       uint256 topic_b) {
    std::array topics{GetLogTopic(topic_a), GetLogTopic(topic_b)};
    return RunLOG(offset, size, topics);
  }

  FORCE_INLINE EvmResult<void> RunLOG3(uint256 offset, uint256 size, uint256 topic_a,
                                       uint256 topic_b, uint256 topic_c) {
    std::array topics{GetLogTopic(topic_a), GetLogTopic(topic_b), GetLogTopic(topic_c)};
    return RunLOG(offset, size, topics);
  }

  FORCE_INLINE EvmResult<void> RunLOG4(uint256 offset, uint256 size, uint256 topic_a,
                                       uint256 topic_b, uint256 topic_c, uint256 topic_d) {
    std::array topics{GetLogTopic(topic_a), GetLogTopic(topic_b), GetLogTopic(topic_c),
                      GetLogTopic(topic_d)};
    return RunLOG(offset, size, topics);
  }

  FORCE_INLINE EvmResult<void> RunLOG(uint256 offset, uint256 size, uint256 topic_a,
                                      uint256 topic_b, uint256 topic_c, uint256 topic_d) {
    std::array topics{GetLogTopic(topic_a), GetLogTopic(topic_b), GetLogTopic(topic_c),
                      GetLogTopic(topic_d)};
    return RunLOG(offset, size, topics);
  }

  FORCE_INLINE EvmResult<void> RunLOG(uint256 offset_big, uint256 size_big,
                                      Span<const Hash> topics) {
    if (IsStateReadOnly()) {
      return EvmExecutionStatus::WRITE_PROTECTION;
    }

    // Downcast the inputs.
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Try obtaining the required memory span. This may consume gas.
    ByteSpan memory_span = TRY(TryGetMemorySpan(offset, size));

    // Then charge the dynamic gas for the log.
    const VersionedProtocolParameters& versioned_parameters =
        world_state->GetChainState().CurrentVersionedParameters();
    std::uint64_t dynamic_gas_cost = versioned_parameters.transaction_log_extra_base_gas +
        topics.size() * versioned_parameters.transaction_log_extra_gas_per_topic +
        size * versioned_parameters.transaction_log_gas_per_data_byte;
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(dynamic_gas_cost));

    host_interface.AppendTransactionLog(*this, memory_span, topics);
    return ResultOk();
  }

  FORCE_INLINE EvmCallFrameResult RunRETURN(uint256 offset_big, uint256 size_big) {
    // Downcast the inputs.
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Try obtaining the required memory span. This may consume gas.
    EvmResult<ByteSpan> memory_span = TryGetMemorySpan(offset, size);

    if (LIKELY(memory_span)) {
      // Return with the data.
      return EvmCallFrameResult::SuccessWithData(*memory_span);
    } else {
      // Revert with the result error.
      return memory_span.error();
    }
  }

  SLOW_PATH EvmCallFrameResult RunREVERT(uint256 offset_big, uint256 size_big) {
    // Downcast the inputs.
    std::uint64_t offset = offset_big.ClampTo48Bit();
    std::uint64_t size = size_big.ClampTo48Bit();

    // Try obtaining the required memory span. This may consume gas.
    EvmResult<ByteSpan> memory_span = TryGetMemorySpan(offset, size);

    if (LIKELY(memory_span)) {
      // Revert with the data.
      return EvmCallFrameResult::ExecutionRevertedWithData(*memory_span);
    } else {
      // Revert with the result error.
      return memory_span.error();
    }
  }

  FORCE_INLINE uint256& ModifyEntryValue(StackEntry& stack_entry) {
    stack_entry.stack_entry_type = StackEntryType::VALUE;
    return stack_entry.unsafe_value;
  }

  FORCE_INLINE const uint256& GetStackEntryValue(StackEntry& stack_entry) {
    // We are looking to read this entry from the stack. See if it is a lazy hash, in which case we
    // need to evaluate it now.
    if (UNLIKELY(stack_entry.stack_entry_type == StackEntryType::LAZY_HASH)) {
      // Evaluate the hash, converting it to a normal value.
      LazilyEvaluateHash(stack_entry);
    }

    DEBUG_ASSERT(stack_entry.stack_entry_type == StackEntryType::VALUE);
    return stack_entry.unsafe_value;
  }

  FORCE_INLINE const uint256& GetStackEntryValueAssumingNotLazyHash(StackEntry& stack_entry) {
    DEBUG_ASSERT(stack_entry.stack_entry_type == StackEntryType::VALUE);
    return stack_entry.unsafe_value;
  }

  static uint256 HashToWord(const Hash& hash) {
    uint256 word = 0;
    // Load in the 32 bytes.
    memcpy(reinterpret_cast<char*>(&word), &hash, 32);
    // Swap the endianness.
    word = SwapEndian(word);
    return word;
  }

  static Hash WordToHash(uint256 word) {
    // Swap the endianness.
    word = SwapEndian(word);
    // Pull out the 32 bytes.
    Hash hash;
    memcpy(&hash, reinterpret_cast<const char*>(&word), 32);
    return hash;
  }

  static uint256 AddressToWord(const Address& address) {
    uint256 word = 0;
    // Load in the 20 bytes.
    memcpy(reinterpret_cast<char*>(&word) + 12, &address, sizeof(address));
    // And swap the endianness.
    word = SwapEndian(word);
    return word;
  }

  static Address WordToAddress(uint256 word) {
    // Swap the endianness.
    word = SwapEndian(word);

    // And pull out the 20 bytes.
    Address address;
    memcpy(&address, reinterpret_cast<const char*>(&word) + 12, sizeof(address));
    return address;
  }

  ByteSpanConst GetLazyHashPayload(const StackEntry& stack_entry) const;
  uint256 StaticallyResolveStackEntry(const StackEntry& stack_entry) const;

  const ExecutionChainState& GetExecutionChainState() const {
    return world_state->GetChainState();
  }

  ExecutionStagedContractHandle& GetCodeBeingExecuted() const {
    RELEASE_ASSERT(code_being_executed != nullptr);
    return *code_being_executed;
  }

private:
  // When the EVM runs a KECCAK256 op, we store the hashed payload in `lazy_hash_bump_allocator`,
  // and only actually evaluate the hash once it gets read (and we skip it entirely if it gets read
  // by a storage access).
  struct LazyHashPayload {
    std::uint64_t allocator_offset;
    std::uint64_t num_bytes;
    Optional<Hash> evaluated_hash;
  };

  const ChainParameters& chain_parameters;
  EvmHostInterface& host_interface;
  // ID for the account at `executing_account_address`.
  AccountId executing_account_id = 0;
  // Address of the account that this code is executing under. See the comment for
  // `GetExecutingAccountAddress`.
  Address executing_account_address{};
  struct WorldStateModifier* world_state = nullptr;
  const EvmCallFrameRequest* request = nullptr;
  ExecutionResourceManager* resource_manager = nullptr;
  ExecutionStagedContractHandle* code_being_executed = nullptr;
  std::vector<std::uint8_t> memory;
  std::uint64_t current_memory_cost = 0;
  CachedVector<LazyHashPayload> lazy_hash_payloads;
  CachedVector<std::uint8_t> lazy_hash_bump_allocator;
  // We also store the indices into `lazy_hash_payloads` of each 64 byte hash payload that needed to
  // be evaluated, as there is often duplication of the hashes that do end up being read directly.
  CachedVector<std::size_t> evaluated_64_byte_lazy_hash_indices;
  Optional<ExecutionTracer&> tracer;
  TransientStorage* transient_storage = nullptr;
  // This stores the return data after every call-like op.
  // https://eips.ethereum.org/EIPS/eip-211
  CachedVector<std::uint8_t> return_data_buffer;

  EvmResult<void> RunCREATEInternal(uint256 value, uint256 offset, uint256 size, uint256& output,
                                    Optional<uint256> salt = std::nullopt);
  EvmResult<void> RunCallFrame(const EvmCallFrameRequest& call_frame_request,
                               std::uint64_t gas_limit, ByteSpan return_data,
                               uint256& output_success);
  void LazilyEvaluateHash(StackEntry& stack_entry);
  void EnsureConsistentLazyHashResult(StackEntry& stack_entry) const;

  void ClearReturnDataBuffer() {
    return_data_buffer.resize(0);
  }

  void UpdateReturnDataBuffer(ByteSpanConst return_data) {
    DEBUG_ASSERT(return_data_buffer.size() == 0);
    return_data_buffer.resize(return_data.size());
    PotentiallyZeroMemcpy(return_data_buffer.data(), return_data.data(), return_data.size());
  }

  // This handle is valid for as long as the `address` memory (it takes a pointer to this key). We
  // force an lvalue reference key to avoid temporaries being used.
  template <typename K>
    requires std::is_lvalue_reference_v<K&&>
  FORCE_INLINE EvmResult<Optional<ExecutionAccountHandleView>> LookupAccountHandle(K&& address) {
    if constexpr (kTestingWithEthereumGasModel) {
      // We are using the Ethereum gas model (for testing purposes). In this case use the
      // EthereumStorageGasManager to process the gas for the account lookup, and don't use any
      // resource manager when looking up the account in Ice.
      EthereumStorageGasManager& ethereum_storage_gas_manager =
          host_interface.GetEthereumStorageGasManagerForTransaction();

      // Process the account for the lookup.
      TRY_CONSUME_GAS(
          ethereum_storage_gas_manager.ConsumeAccountAccessGas(*resource_manager, address));

      // And lookup the account with no resource manager.
      return EXPECT(world_state->account_state.GetHandleView(std::forward<K>(address)));
    } else {
      // We are using the Somnia gas model. Add a base cost for the lookup, and then use the Ice
      // gas.
      TRY_CONSUME_GAS(resource_manager->ConsumeGas(100));
      return TRY_CONSUME_GAS(
          world_state->account_state.GetHandleView(std::forward<K>(address), *resource_manager));
    }
  }

  // These functions are to calculate memory expansion costs, as
  // described at https://www.evm.codes/about#memoryexpansion
  FORCE_INLINE static std::uint64_t MinimumWordSize(std::uint64_t size) {
    // Assert that we do not overflow to zero. This is guaranteed as the op implementations clamp
    // any size inputs to 48-bits, and only addition is performed on them.
    DEBUG_ASSERT(size + 31 > size);
    return (size + 31) / 32;
  }

  // This function calculates the gas cost for memory expansion and resizes the memory if gas is
  // successfully consumed. This should be called after consuming all other static and dynamic gas
  // costs when possible.
  //
  // These methods require integers which have been downcasted with To48Bits.
  //
  // Prefer `TryGetMemorySpan` or `TryGetMemorySpans` over this where possible, because they account
  // for an edge case in gas calculation where (for opcodes that support it) the size of the memory
  // range accessed is zero, in which case no memory expansion is performed (see
  // https://www.evm.codes/about#memoryexpansion for more info).
  FORCE_INLINE EvmResult<void> TryExpandMemory(std::uint64_t target_size) {
    // In EVM, memory must be expanded in 32-byte increments.
    std::uint64_t target_size_words = MinimumWordSize(target_size);
    std::uint64_t target_size_bytes = target_size_words * 32;

    if (LIKELY(memory.size() >= target_size_bytes)) {
      return ResultOk();
    }

    if (UNLIKELY(target_size_words >= (1ull << 32))) {
      // We cannot expand memory past 2^32 words, as although this will fail the gas check, values
      // exceeding 2^32 will overflow the gas calculation below. Note that the caller
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Calculate the gas required to expand the memory. We know that this will not overflow as we
    // have checked that `target_size_words` is under 2^32 (and so squaring it will not overflow).
    std::uint64_t target_memory_cost =
        (target_size_words * target_size_words) / 512 + (3 * target_size_words);
    TRY_CONSUME_GAS(resource_manager->ConsumeGas(target_memory_cost - current_memory_cost));

    memory.resize(target_size_bytes);
    current_memory_cost = target_memory_cost;
    return ResultOk();
  }

  FORCE_INLINE EvmResult<ByteSpan> TryGetMemorySpan(std::uint64_t offset, std::uint64_t length) {
    if (UNLIKELY(length == 0)) {
      // Don't expand memory in the zero length case.
      return ByteSpan();
    }
    TRY(TryExpandMemory(offset + length));
    return ByteSpan(&memory[offset], length);
  }

  // Takes in a fixed-size array of (offset, size) pairs, and tries to allocate memory so they all
  // fit, and returns ByteSpans into this memory.
  //
  // This is preferred over TryGetMemorySpan for multiple spans, as each call to TryGetMemorySpan
  // may result in a memory expansion, which could invalidate previous spans returned by
  // TryGetMemorySpan.
  template <std::size_t N>
    requires(N >= 1)
  FORCE_INLINE EvmResult<std::array<ByteSpan, N>> TryGetMemorySpans(
      const std::array<std::pair<std::uint64_t, std::uint64_t>, N>& offset_size_pairs) {
    // Get the highest memory index across all the ranges, so we know how big memory needs to be.
    std::uint64_t highest_memory = 0;
    for (const auto [offset, size] : offset_size_pairs) {
      // We ignore any spans where the size is zero, as these don't require any memory expansion.
      if (LIKELY(size != 0)) {
        highest_memory = std::max(highest_memory, offset + size);
      }
    }

    // Expand memory once.
    TRY(TryExpandMemory(highest_memory));

    // Create all the byte spans.
    std::array<ByteSpan, N> spans;
    for (int i = 0; i < N; i++) {
      const auto [offset, size] = offset_size_pairs[i];
      spans[i] = size > 0 ? ByteSpan(memory.data() + offset, size) : ByteSpan{};
    }

    // Return the byte spans.
    return spans;
  }

  bool IsStateReadOnly() const {
    return GetRequest().GetReadOnlyState();
  }
};
}  // namespace somnia