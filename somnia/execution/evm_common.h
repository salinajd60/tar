#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/checkpointed_map.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/state/execution_resource_manager.h"
#include "somnia/state/execution_state.h"

namespace somnia {

// This is the request data for the different types of EVM call frame, and defines what needs to be
// called.
struct EvmCallFrameRequest {
  enum class Type { BLS_LINK, CALL, DELEGATE_CALL, CALL_CODE, STATIC_CALL, CREATE_CONTRACT };

  static EvmCallFrameRequest CallRequest(const Address& origin, const Address& caller,
                                         const Address& target, ByteSpanConst call_data,
                                         uint256 value, bool read_only_state) {
    EvmCallFrameRequest request;
    request.type = Type::CALL;
    request.origin = origin;
    request.caller = caller;
    request.target = target;
    request.call_data = call_data;
    request.value = value;
    request.read_only_state = read_only_state;
    return request;
  }

  static EvmCallFrameRequest DelegateCallRequest(const Address& origin, const Address& caller,
                                                 const Address& target, const Address& code_address,
                                                 ByteSpanConst call_data, uint256 value,
                                                 bool read_only_state) {
    EvmCallFrameRequest request;
    request.type = Type::DELEGATE_CALL;
    request.origin = origin;
    request.caller = caller;
    request.target = target;
    request.call_data = call_data;
    request.value = value;
    request.delegate_call_code_address = code_address;
    request.read_only_state = read_only_state;
    return request;
  }

  static EvmCallFrameRequest CallCodeRequest(const Address& origin, const Address& target,
                                             const Address& code_address, ByteSpanConst call_data,
                                             uint256 value, bool read_only_state) {
    EvmCallFrameRequest request;
    request.type = Type::CALL_CODE;
    request.origin = origin;
    // CALLCODE sets the request sender to be the same as the target,
    // which is the contract calling `CALLCODE`
    request.caller = target;
    request.target = target;
    request.call_data = call_data;
    request.value = value;
    request.delegate_call_code_address = code_address;
    request.read_only_state = read_only_state;
    return request;
  }

  static EvmCallFrameRequest StaticCallRequest(const Address& origin, const Address& caller,
                                               const Address& target, ByteSpanConst call_data) {
    EvmCallFrameRequest request;
    request.type = Type::STATIC_CALL;
    request.origin = origin;
    request.caller = caller;
    request.target = target;
    request.call_data = call_data;
    request.value = 0;
    request.read_only_state = true;
    return request;
  }

  static EvmCallFrameRequest CreateContractRequest(const Address& origin, const Address& caller,
                                                   ByteSpanConst init_code, uint256 value,
                                                   Optional<uint256> salt = std::nullopt) {
    EvmCallFrameRequest request;
    request.type = Type::CREATE_CONTRACT;
    request.origin = origin;
    request.caller = caller;
    request.call_data = init_code;
    request.value = value;
    request.contract_address_salt = salt;
    return request;
  }

  static EvmCallFrameRequest BLSLinkRequest(const Address& caller, ByteSpanConst data) {
    EvmCallFrameRequest request;
    request.type = Type::BLS_LINK;
    request.origin = caller;
    request.caller = caller;
    request.call_data = data;
    request.value = 0;
    return request;
  }

  Type GetType() const {
    return type;
  }

  const Address& GetAccountUsedForCode() const {
    if (type == Type::DELEGATE_CALL || type == Type::CALL_CODE) {
      RELEASE_ASSERT(delegate_call_code_address.has_value());
      return *delegate_call_code_address;
    }

    return GetTarget();
  }

  bool IsContractCreate() const {
    return type == Type::CREATE_CONTRACT;
  }

  bool IsBLSLink() const {
    return type == Type::BLS_LINK;
  }

  const Optional<uint256>& GetContractAddressSalt() const {
    RELEASE_ASSERT(IsContractCreate());
    return contract_address_salt;
  }

  const Address& GetOrigin() const {
    return origin;
  }

  const Address& GetCaller() const {
    return caller;
  }

  const Address& GetTarget() const {
    DEBUG_ASSERT(type != Type::CREATE_CONTRACT && "Target not set in CREATE_CONTRACT requests");
    DEBUG_ASSERT(type != Type::BLS_LINK && "Target not set in BLS_LINK requests");
    return *target;
  }

  const ByteSpanConst& GetCallData() const {
    return call_data;
  }

  const uint256& GetValue() const {
    return value;
  }

  const bool& GetReadOnlyState() const {
    return read_only_state;
  }

  void ClearCallData() {
    call_data = {};
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "EvmCallFrameRequest(type {} origin {} caller {} target {} call_data {} "
        "delegate_call_code_address {} contract_address_salt {} value {} read_only_state {})",
        type, origin, caller, target, call_data, delegate_call_code_address, contract_address_salt,
        value, read_only_state);
  }

private:
  Type type = Type::CALL;

  // The sender of the transaction.
  Address origin;

  // The sender of the request.
  Address caller;

  // The account on which the called contract is executed. Does not apply for
  // contract creation requests.
  Optional<Address> target;

  // The contract call data for call requests, or contract init code for
  // contract creation requests.
  ByteSpanConst call_data;

  // The address of the contract code to execute. Required  for
  // DELEGATECALL and CALLCODE requests.
  Optional<Address> delegate_call_code_address;

  // The salt to generate a deterministic contract address. Required
  // for CREATE2 requests.
  Optional<uint256> contract_address_salt;

  // Value in wei to send to the target account.
  uint256 value = 0;

  bool read_only_state = false;
};

struct EvmTransactionLog {
  Address address;
  SmallVector<std::uint8_t, 32> data;
  SmallVector<Hash, 4> topics;

  static EvmTransactionLog FromSpans(Address in_address, ByteSpanConst in_data,
                                     const Span<const Hash> in_topics) {
    EvmTransactionLog transaction_log;
    transaction_log.address = in_address;
    transaction_log.data.assign(in_data.begin(), in_data.end());
    transaction_log.topics.assign(in_topics.begin(), in_topics.end());
    return transaction_log;
  }
};

// TransactionStorage is scoped to a contract account, the same as storage.
struct TransientStorage {
  // We store the values in a global map for the transaction, keyed by account ID and then uint256
  // key.
  using Key = std::pair<AccountId, uint256>;

  using CheckpointId = CheckpointedMapCheckpoint;

  // Gets the value associated with the provided key for the given account ID. Returns 0 if the key
  // is not found.
  uint256 Get(AccountId account_id, uint256 key) {
    return map.Get({account_id, key}).value_or(0);
  }

  void Set(AccountId account_id, uint256 key, uint256 value) {
    map.Set({account_id, key}, value);
  }

  // Note that the returned checkpoint ID can only be used on the instance it was created from - and
  // if you revert to a checkpoint before made before an other checkpoint, then that second
  // checkpoint ID is no longer valid.
  CheckpointId GetCheckpoint() {
    return map.CreateCheckpoint();
  }

  void RevertToCheckpoint(CheckpointId checkpoint) {
    map.RevertToCheckpoint(checkpoint);
  }

  void Reset() {
    map.Reset();
  }

private:
  CheckpointedMap<Key, uint256> map;
};

}  // namespace somnia