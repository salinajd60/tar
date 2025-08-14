#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/keccak.h"
#include "somnia/lib/result.h"
#include "somnia/state/contract_storage.h"
#include "somnia/state/execution_state.h"

namespace somnia {

template <typename ResourceManager>
FLATTEN FORCE_INLINE Result<uint256>
ContractStorage::ReadHashedKey(const VersionedProtocolParameters& versioned_parameters,
                               ByteSpanConst hashed_payload, AccountId contract_account_id,
                               WorldStateModifier& world_state, ResourceManager& resource_manager) {
  // First lookup this key.
  Optional<const uint256&> value = TRY(GetHashedKeyReference<false>(
      hashed_payload, contract_account_id, world_state, resource_manager));

  if (LIKELY(value)) {
    // The key exists. Return the value.
    return *value;
  }

  if (versioned_parameters.dont_create_empty_storage) {
    // The key does not exist, which is semantically equivalent to zero. Don't create the storage
    // slot, and return zero.
    return 0;
  }

  // Although the key does not exist, on old hard forks we still created it.
  TRY(CreateHashedKey(hashed_payload, contract_account_id, world_state, resource_manager));

  // Then return zero for the newly created slot.
  return 0;
}

template <typename ResourceManager>
FLATTEN FORCE_INLINE Result<uint256>
ContractStorage::ReadIntegerKey(const VersionedProtocolParameters& versioned_parameters,
                                const uint256& key, AccountId contract_account_id,
                                WorldStateModifier& world_state,
                                ResourceManager& resource_manager) {
  // First lookup this key.
  Optional<const uint256&> value =
      TRY(GetIntegerKeyReference<false>(key, contract_account_id, world_state, resource_manager));

  if (LIKELY(value)) {
    // The key exists. Return the value.
    return *value;
  }

  if (!versioned_parameters.dont_create_empty_storage) {
    // On previous hard forks, we created the storage slots despite it not being written to a
    // non-zero value (as this is a read). We replicate this behaviour on old hard forks.
    TRY(CreateIntegerKey<false>(versioned_parameters, key, contract_account_id, world_state,
                                resource_manager));
  }

  // Return zero as the slot is non-existent.
  return 0;
}

template <typename ResourceManager>
FLATTEN FORCE_INLINE Result<uint256>
ContractStorage::WriteHashedKey(const VersionedProtocolParameters& versioned_parameters,
                                ByteSpanConst hashed_payload, AccountId contract_account_id,
                                WorldStateModifier& world_state, uint256 new_value,
                                ResourceManager& resource_manager) {
  // First lookup this key.
  Optional<uint256&> value = TRY(GetHashedKeyReference<true>(hashed_payload, contract_account_id,
                                                             world_state, resource_manager));

  if (LIKELY(value)) {
    // The key exists. Set the value.
    uint256 old_value = *value;
    *value = new_value;
    return old_value;
  }

  if (new_value == 0 && versioned_parameters.dont_create_empty_storage) {
    // The key does not exist, which is semantically equivalent to zero, and we are also setting
    // zero, so in this case we do not need to create the storage slot at all.
    return 0;
  }

  // The key does not exist, create it.
  uint256& created_value =
      TRY(CreateHashedKey(hashed_payload, contract_account_id, world_state, resource_manager));
  created_value = new_value;
  return 0;
}

template <typename ResourceManager>
FLATTEN FORCE_INLINE Result<uint256>
ContractStorage::WriteIntegerKey(const VersionedProtocolParameters& versioned_parameters,
                                 const uint256& key, AccountId contract_account_id,
                                 WorldStateModifier& world_state, uint256 new_value,
                                 ResourceManager& resource_manager) {
  // First lookup this key.
  Optional<uint256&> value =
      TRY(GetIntegerKeyReference<true>(key, contract_account_id, world_state, resource_manager));

  if (LIKELY(value)) {
    // The key exists. Set the value.
    uint256 old_value = *value;
    *value = new_value;
    return old_value;
  }

  if (new_value == 0 && versioned_parameters.dont_create_empty_storage) {
    // The key does not exist, which is semantically equivalent to zero, and we are also setting
    // zero, so in this case we do not need to create the storage slot at all.
    return 0;
  }

  // The key does not exist, create it.
  uint256& created_value = TRY(CreateIntegerKey<true>(
      versioned_parameters, key, contract_account_id, world_state, resource_manager));
  created_value = new_value;
  return 0;
}

inline void ContractStorage::AllowHashedKeyToBeLookedUpFromRecording(
    ByteSpanConst hashed_payload, AccountId contract_account_id, WorldStateModifier& world_state) {
  // This can only be called on simulating world states.
  RELEASE_ASSERT(world_state.IsSimulating());

  // Find the type B storage key for this hashed payload.
  ContractKey type_b_key = HashedPayloadMatchesCheapHash(hashed_payload)
      ? ContractKey::TypeBWithMatchingPayloadKey(contract_account_id, hashed_payload)
      : ContractKey::TypeBWithNonMatchingPayloadKey(contract_account_id, hashed_payload);

  // Then look to see if this is a key which exists in the simulator, which means the slot is a type
  // B slot.
  bool is_type_b_slot =
      world_state.contract_storage_state.GetWithoutModifyingDatabase(type_b_key).has_value();

  if (is_type_b_slot) {
    // This is a type B slot, so add the type B index entry manually, if it doesn't exist already.
    ContractKey type_b_index_key =
        ContractKey::TypeBIndexKey(contract_account_id, Keccak256::HashData(hashed_payload));
    if (!world_state.contract_storage_state.GetWithoutModifyingDatabase(type_b_index_key)) {
      ContractValue type_b_index_value;
      static_assert(sizeof(type_b_index_value) == sizeof(type_b_key));
      memcpy(&type_b_index_value, &type_b_key, sizeof(type_b_key));
      world_state.contract_storage_state.SetSimulatedValue(type_b_index_key, type_b_index_value);
    }
  }
}

template <typename DatabaseType>
FLATTEN FORCE_INLINE Optional<uint256>
ContractStorage::LookupIntegerKey(const uint256& value, AccountId contract_account_id,
                                  DatabaseType&& world_state) {
  if (value < kSmallIntegerLimit) {
    // This is a small integer key, meaning it is type A and we can guarantee it is not type B or
    // C. We just look in map A directly.
    ContractKey type_a_key = ContractKey::TypeAKey(contract_account_id, value.To64BitUnsafe());
    Optional<ContractValue> type_a_result =
        world_state.contract_storage_state.GetWithoutModifyingDatabase(type_a_key);

    if (LIKELY(type_a_result)) {
      // The value exists.
      return type_a_result->value;
    } else {
      // The key does not exist.
      return std::nullopt;
    }
  }

  // This is a large integer key. We need to differentiate between type B and type C slots.
  // First see if it is type C by looking up TYPE_C_MAP.
  {
    ContractKey type_c_key = ContractKey::TypeCKey(contract_account_id, value);
    Optional<ContractValue> type_c_result =
        world_state.contract_storage_state.GetWithoutModifyingDatabase(type_c_key);

    if (LIKELY(type_c_result)) {
      // This key exists in map C, so it is a type C slot, so this is the result.
      return type_c_result->value;
    }
  }

  // This key is not in the type C map, but it could be a type B slot, meaning it was created
  // with a hashed key (the SHA3 hash of which is this value). See if this is the case by
  // looking it up in the TYPE_B_INDEX.
  {
    ContractKey type_b_index_key =
        ContractKey::TypeBIndexKey(contract_account_id, HashFromInt(value));
    Optional<ContractValue> type_b_index_result =
        world_state.contract_storage_state.GetWithoutModifyingDatabase(type_b_index_key);

    if (type_b_index_result) {
      // This value is in the TYPE_B_INDEX map, meaning it is a type B slot, and
      // `type_b_index_result` is the key into TYPE_B_MAP for this value.
      ContractKey type_b_key;
      ContractValue type_b_index_value = *type_b_index_result;
      static_assert(sizeof(type_b_key) == sizeof(type_b_index_value));
      memcpy(&type_b_key, &type_b_index_value, sizeof(type_b_key));

      Optional<ContractValue> type_b_result =
          world_state.contract_storage_state.GetWithoutModifyingDatabase(type_b_key);

      // After an atomic transaction, this value must exist, but if we are looking up a value after
      // another creation has ran out of gas, but before that call frame has been reverted, this
      // value can potentially not exist. In this case we return with a nullopt, as the original
      // creation failed (and its partial creation will be reverted).
      if (UNLIKELY(!type_b_result)) {
        return std::nullopt;
      }

      return type_b_result->value;
    }
  }

  // The value does not exist.
  return std::nullopt;
}

template <bool kMutableAccess, typename ResourceManager>
FLATTEN FORCE_INLINE Result<Optional<std::conditional_t<kMutableAccess, uint256&, const uint256&>>>
ContractStorage::GetHashedKeyReference(ByteSpanConst hashed_payload, AccountId contract_account_id,
                                       WorldStateModifier& world_state,
                                       ResourceManager& resource_manager) {
  // We ask ice for a mutable or const reference depending on the mutability of the access. This
  // controls if the access log treats it as a read or a write.
  using ResultType = std::conditional_t<kMutableAccess, ContractValue&, const ContractValue&>;

  // We are looking up the storage slot for data which has not been hashed. In this case, it is
  // very likely, if the key exists at all, to be a type B slot. Further, it is more common to
  // be a "matching" type B slot (which is a mapping keyed by an address or a number under 2^184
  // bits).
  //
  // We therefore optimistically assume that if the hashed_payload is 64 bytes (a requirement to
  // be "matching"), that it is in fact a matching key, and start executing the ice memory read
  // _before_ we actually work out if it is matching, or calculate the storage slot itself. This
  // completely hides the "is matching" check latency behind the memory load.
  //
  // If we are wrong, the CPU will run ahead and execute the non-matched ice read anyway, as it
  // is not dependent on the first read, so we are not actually paying the full cold RAM cost,
  // even when we were wrong. CPUs are cool.
  bool matches_cheap_hash = false;
  if (LIKELY(hashed_payload.size() == 64)) {
    // This could be a matching key, so create a contract key assuming it is matching, and start
    // the ice read.
    ContractKey type_b_matching_key =
        ContractKey::TypeBWithMatchingPayloadKey(contract_account_id, hashed_payload);
    Optional<ResultType> type_b_matching_result =
        TRY(LookupInWorldState<kMutableAccess>(type_b_matching_key, world_state, resource_manager));

    // Then while we are stalled on that cold RAM read, actually determine if the hashed payload
    // matches.
    matches_cheap_hash = HashedPayloadMatchesCheapHash(hashed_payload);

    // Then use the ice read, if we were correct.
    if (LIKELY(matches_cheap_hash && type_b_matching_result)) {
      // We were correct and the read succeeded. Return the result.
      return type_b_matching_result->value;
    }
  }

  if (!matches_cheap_hash) {
    // This is not a matching hash payload. Lookup the key as a type B non matching slot.
    DEBUG_ASSERT(!HashedPayloadMatchesCheapHash(hashed_payload));
    ContractKey type_b_non_matching_key =
        ContractKey::TypeBWithNonMatchingPayloadKey(contract_account_id, hashed_payload);
    Optional<ResultType> type_b_non_matching_result = TRY(
        LookupInWorldState<kMutableAccess>(type_b_non_matching_key, world_state, resource_manager));

    if (type_b_non_matching_result) {
      // This read was successful, so this was a type B slot.
      return type_b_non_matching_result->value;
    }
  }

  // This key is not an existing type B slot, but it could be a type C slot. First, compute
  // SHA3(hashed_payload)
  Hash sha3_hashed = Keccak256::HashData(hashed_payload);

  // And check if the hash is in map C.
  {
    ContractKey type_c_key =
        ContractKey::TypeCKey(contract_account_id, Uint256FromHash(sha3_hashed));

    Result<Optional<ResultType>> type_c_lookup_result =
        LookupInWorldState<kMutableAccess>(type_c_key, world_state, resource_manager);

    // Then we check if the ice query was successful.
    if (UNLIKELY(!type_c_lookup_result)) {
      // We've run out of gas, so this lookup is unsuccessful.
      //
      // At this point, we know for certain that this key is not an existing type B slot, therefore
      // we can guarantee that there isn't a type B index associated with this hash. Mark this as
      // such in the Ice access log, in order to keep this invariance in a pre-state.
      //
      // We intentionally add this information to the access log only after the type C lookup fails
      // as an optimisation, as this index will never be looked up if a type C lookup to an existing
      // value is successful.
      ContractKey type_b_index_key = ContractKey::TypeBIndexKey(contract_account_id, sha3_hashed);
      world_state.contract_storage_state.MarkKeyAsAccessed(type_b_index_key);

      // And return an error, as we've run out of gas.
      return ResultError{type_c_lookup_result.error()};

    } else if (UNLIKELY(!(*type_c_lookup_result))) {
      // The ice lookup was successful, however the type C slot does not exist meaning we will have
      // to create a new type B slot below. We must maintain the same invariant explained above,
      // marking the type B index as non-existant at this point.
      ContractKey type_b_index_key = ContractKey::TypeBIndexKey(contract_account_id, sha3_hashed);
      world_state.contract_storage_state.MarkKeyAsAccessed(type_b_index_key);

    } else {
      // The ice lookup is successful and a value exists for the key. Therefore this key is a type C
      // slot. We are guaranteed to not require any information about the type B index to replay
      // this execution path.
      //
      // Return the type C value.
      return (*type_c_lookup_result)->value;
    }
  }

  // This key is neither type B or C, meaning it is a new slot.
  return std::nullopt;
}

template <bool kMutableAccess, typename ResourceManager>
FLATTEN FORCE_INLINE Result<Optional<std::conditional_t<kMutableAccess, uint256&, const uint256&>>>
ContractStorage::GetIntegerKeyReference(const uint256& key, AccountId contract_account_id,
                                        WorldStateModifier& world_state,
                                        ResourceManager& resource_manager) {
  // We ask ice for a mutable or const reference depending on the mutability of the access. This
  // controls if the access log treats it as a read or a write.
  using ResultType = std::conditional_t<kMutableAccess, ContractValue&, const ContractValue&>;

  if (key < kSmallIntegerLimit) {
    // This is a small integer key, meaning it is type A and we can guarantee it is not type B or
    // C. We just get in map A directly.
    ContractKey type_a_key = ContractKey::TypeAKey(contract_account_id, key.To64BitUnsafe());
    Optional<ResultType> type_a_result =
        TRY(LookupInWorldState<kMutableAccess>(type_a_key, world_state, resource_manager));
    if (LIKELY(type_a_result)) {
      return type_a_result->value;
    } else {
      return std::nullopt;
    }
  }

  // This is a large integer key. We need to differentiate between type B and type C slots.
  // First see if it is type C by looking up TYPE_C_MAP.
  {
    ContractKey type_c_key = ContractKey::TypeCKey(contract_account_id, key);
    Optional<ResultType> type_c_result =
        TRY(LookupInWorldState<kMutableAccess>(type_c_key, world_state, resource_manager));

    if (LIKELY(type_c_result)) {
      // This key exists in map C, so it is a type C slot, so this is the result.
      return type_c_result->value;
    }
  }

  // This key is not in the type C map, but it could be a type B slot, meaning it was created
  // with a hashed key (the SHA3 hash of which is this value). See if this is the case by
  // looking it up in the TYPE_B_INDEX.
  {
    ContractKey type_b_index_key =
        ContractKey::TypeBIndexKey(contract_account_id, HashFromInt(key));
    Optional<ResultType> type_b_index_result =
        TRY(LookupInWorldState<kMutableAccess>(type_b_index_key, world_state, resource_manager));

    if (type_b_index_result) {
      // This value is in the TYPE_B_INDEX map, meaning it is a type B slot, and
      // `type_b_index_result` is the key into TYPE_B_MAP for this value.
      ContractKey type_b_key;
      ContractValue type_b_index_value = *type_b_index_result;
      static_assert(sizeof(type_b_key) == sizeof(type_b_index_value));
      memcpy(&type_b_key, &type_b_index_value, sizeof(type_b_key));

      Optional<ResultType> type_b_result =
          TRY(LookupInWorldState<kMutableAccess>(type_b_key, world_state, resource_manager));

      // This value must exist.
      RELEASE_ASSERT(type_b_result);
      return type_b_result->value;
    }
  }

  // This key is also not in the type B index, meaning this is a new slot.
  return std::nullopt;
}

template <typename ResourceManager>
FLATTEN FORCE_INLINE Result<uint256&>
ContractStorage::CreateHashedKey(ByteSpanConst hashed_payload, AccountId contract_account_id,
                                 WorldStateModifier& world_state,
                                 ResourceManager& resource_manager) {
  // Try creating this key as a new type B slot, and add an entry in the index.
  ContractKey type_b_key_to_create;
  if (LIKELY(HashedPayloadMatchesCheapHash(hashed_payload))) {
    type_b_key_to_create =
        ContractKey::TypeBWithMatchingPayloadKey(contract_account_id, hashed_payload);
  } else {
    type_b_key_to_create =
        ContractKey::TypeBWithNonMatchingPayloadKey(contract_account_id, hashed_payload);
  }

  // Charge the gas for a new storage slot.
  TRY(resource_manager.ConsumeStorageSlotCreation(1));

  // Create the entry in the type B index map.
  {
    Hash sha3_hashed = Keccak256::HashData(hashed_payload);
    ContractKey type_b_index_key = ContractKey::TypeBIndexKey(contract_account_id, sha3_hashed);
    auto type_b_index_create_result =
        TRY(world_state.contract_storage_state.CreateValue(type_b_index_key, resource_manager));

    // Copy the type B storage key into the type B index.
    ContractValue& index_value = *type_b_index_create_result;
    static_assert(sizeof(index_value) == sizeof(type_b_key_to_create));
    memcpy(&index_value, &type_b_key_to_create, sizeof(index_value));
  }

  // Create the entry in the type B map itself.
  auto type_b_create_result =
      TRY(world_state.contract_storage_state.CreateValue(type_b_key_to_create, resource_manager));
  return type_b_create_result->value;
}

template <bool kMutableAccess, typename ResourceManager>
FLATTEN FORCE_INLINE Result<uint256&>
ContractStorage::CreateIntegerKey(const VersionedProtocolParameters& versioned_parameters,
                                  const uint256& key, AccountId contract_account_id,
                                  WorldStateModifier& world_state,
                                  ResourceManager& resource_manager) {
  // Find the key which we are creating based on the integer size.
  ContractKey contract_key;
  if (key < kSmallIntegerLimit) {
    contract_key = ContractKey::TypeAKey(contract_account_id, key.To64BitUnsafe());
  } else {
    contract_key = ContractKey::TypeCKey(contract_account_id, key);
  }

  // Before we stopped charging for empty storage, we looked up the integer key before we created
  // it for only large integer keys (even though in this case we knew it didn't exist). We must
  // replicate this behaviour on those old hard forks to keep the same ice operations.
  if (!versioned_parameters.dont_create_empty_storage && key >= kSmallIntegerLimit) {
    auto lookup_result =
        TRY(LookupInWorldState<kMutableAccess>(contract_key, world_state, resource_manager));
    RELEASE_ASSERT(!lookup_result);
  }

  // Then try and charge the gas for a new storage slot.
  TRY(resource_manager.ConsumeStorageSlotCreation(1));

  // Then create the value.
  auto create_result =
      TRY(world_state.contract_storage_state.CreateValue(contract_key, resource_manager));
  return create_result->value;
}

template <bool kMutableAccess, typename ResourceManager>
FLATTEN
    FORCE_INLINE Result<Optional<std::conditional_t<kMutableAccess, ContractStorage::ContractValue&,
                                                    const ContractStorage::ContractValue&>>>
    ContractStorage::LookupInWorldState(const ContractKey& key, WorldStateModifier& world_state,
                                        ResourceManager& resource_manager) {
  if constexpr (kMutableAccess) {
    return world_state.contract_storage_state.GetReference(key, resource_manager);
  } else {
    return world_state.contract_storage_state.GetConstReference(key, resource_manager);
  }
}

}  // namespace somnia