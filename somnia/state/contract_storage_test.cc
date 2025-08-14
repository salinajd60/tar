#include "somnia/state/contract_storage.h"
#include "somnia/ice/common.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/state/execution_resource_manager.h"
#include "somnia/test/common.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

std::array<std::uint8_t, 64> GenerateSolidityKey(const Address& address) {
  // The solidity key is the 20 byte address and then the mapping index.
  std::array<std::uint8_t, 64> key = {};
  std::uint64_t solidity_mapping_index = 17;
  key[63] = solidity_mapping_index;
  static_assert(sizeof(address) == 20);
  memcpy(&key[12], address.data(), sizeof(address));
  return key;
}

ByteSpanConst GetHashPayload(const char* string) {
  return ByteSpanConst(reinterpret_cast<const std::uint8_t*>(string), strlen(string));
}

TEST(ContractStorageTest, Storage) {
  // Create the versioned parameters.
  VersionedProtocolParameters versioned_parameters;

  // Create the world state.
  WorldState world_state{{}};
  WorldStateModifier world_state_modifier{world_state};

  // Create a contract account ID that uses the full 6-bytes.
  std::size_t contract_account_id = kMaxAccountId - 10;

  // Create some small keys.
  EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, 1, contract_account_id,
                                          world_state_modifier, 1));
  EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, 2, contract_account_id,
                                          world_state_modifier, 2));
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(versioned_parameters, 1, contract_account_id,
                                                   world_state_modifier)),
            1);
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(versioned_parameters, 2, contract_account_id,
                                                   world_state_modifier)),
            2);

  // Create some large keys.
  EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, uint256(1) << 200,
                                          contract_account_id, world_state_modifier, 3));
  EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, uint256(2) << 200,
                                          contract_account_id, world_state_modifier, 4));
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(versioned_parameters, uint256(1) << 200,
                                                   contract_account_id, world_state_modifier)),
            3);
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(versioned_parameters, uint256(2) << 200,
                                                   contract_account_id, world_state_modifier)),
            4);

  // Create some hashed keys.
  EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, GetHashPayload("hello"),
                                         contract_account_id, world_state_modifier, 5));
  EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, GetHashPayload("test"),
                                         contract_account_id, world_state_modifier, 6));
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, GetHashPayload("hello"),
                                                  contract_account_id, world_state_modifier)),
            5);
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, GetHashPayload("test"),
                                                  contract_account_id, world_state_modifier)),
            6);

  // Lookup the hashed keys as integers.
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(
                versioned_parameters, Uint256FromHash(Keccak256::HashData(GetHashPayload("hello"))),
                contract_account_id, world_state_modifier)),
            5);
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(
                versioned_parameters, Uint256FromHash(Keccak256::HashData(GetHashPayload("test"))),
                contract_account_id, world_state_modifier)),
            6);

  // Create some hashed keys which match the cheap hash.
  auto solidity_key_a = GenerateSolidityKey(NonRandomAddress(0));
  auto solidity_key_b = GenerateSolidityKey(NonRandomAddress(1));
  ASSERT_TRUE(ContractStorage::HashedPayloadMatchesCheapHash(solidity_key_a));
  ASSERT_TRUE(ContractStorage::HashedPayloadMatchesCheapHash(solidity_key_b));
  EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, solidity_key_a, contract_account_id,
                                         world_state_modifier, 7));
  EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, solidity_key_b, contract_account_id,
                                         world_state_modifier, 8));
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, solidity_key_a,
                                                  contract_account_id, world_state_modifier)),
            7);
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, solidity_key_b,
                                                  contract_account_id, world_state_modifier)),
            8);

  // Lookup the hashed keys as integers.
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(
                versioned_parameters, Uint256FromHash(Keccak256::HashData(solidity_key_a)),
                contract_account_id, world_state_modifier)),
            7);
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(
                versioned_parameters, Uint256FromHash(Keccak256::HashData(solidity_key_b)),
                contract_account_id, world_state_modifier)),
            8);

  // Create some hashed keys which nearly the cheap hash (but the mapping keys are too big).
  auto solidity_key_c = GenerateSolidityKey(NonRandomAddress(0));
  auto solidity_key_d = GenerateSolidityKey(NonRandomAddress(1));
  solidity_key_c[0] = 4;
  solidity_key_d[0] = 4;
  ASSERT_FALSE(ContractStorage::HashedPayloadMatchesCheapHash(solidity_key_c));
  ASSERT_FALSE(ContractStorage::HashedPayloadMatchesCheapHash(solidity_key_d));
  EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, solidity_key_c, contract_account_id,
                                         world_state_modifier, 9));
  EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, solidity_key_d, contract_account_id,
                                         world_state_modifier, 10));
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, solidity_key_c,
                                                  contract_account_id, world_state_modifier)),
            9);
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, solidity_key_d,
                                                  contract_account_id, world_state_modifier)),
            10);

  // Lookup the hashed keys as integers.
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(
                versioned_parameters, Uint256FromHash(Keccak256::HashData(solidity_key_c)),
                contract_account_id, world_state_modifier)),
            9);
  ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(
                versioned_parameters, Uint256FromHash(Keccak256::HashData(solidity_key_d)),
                contract_account_id, world_state_modifier)),
            10);

  // Add a hashed value as a large integer for the first time.
  EXPECT(ContractStorage::WriteIntegerKey(
      versioned_parameters, Uint256FromHash(Keccak256::HashData(GetHashPayload("good"))),
      contract_account_id, world_state_modifier, 7));
  EXPECT(ContractStorage::WriteIntegerKey(
      versioned_parameters, Uint256FromHash(Keccak256::HashData(GetHashPayload("morning"))),
      contract_account_id, world_state_modifier, 8));

  // And look these up as hashed keys.
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, GetHashPayload("good"),
                                                  contract_account_id, world_state_modifier)),
            7);
  ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, GetHashPayload("morning"),
                                                  contract_account_id, world_state_modifier)),
            8);
}

TEST(ContractStorageTest, SlotCreationFailureProducesValidPrestate) {
  // Create the versioned parameters.
  VersionedProtocolParameters versioned_parameters;

  // Create the world state.
  ChainParameters chain_parameters;
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};

  // Create a contract account ID.
  std::size_t contract_account_id = 10;

  // Create a fixed hashed payload.
  ByteSpanConst hashed_payload = GetHashPayload("test_key");

  // First, try creating this key slot unsuccessfully.
  {
    // Try to look up the hashed payload via an integer key.
    auto pre_creation_result =
        ContractStorage::LookupIntegerKey(Uint256FromHash(Keccak256::HashData(hashed_payload)),
                                          contract_account_id, world_state_modifier);

    // This value must not exist yet.
    ASSERT_FALSE(pre_creation_result);

    // Create a limited resource manager that does not have enough resource to create a new slot.
    ice::TestGasResourceManager::IceOperationBudget ice_op_budget;
    ice_op_budget.storage_slot_creation_budget = 0;
    ice::TestGasResourceManager insufficient_resource_manager{ice_op_budget};

    // Try to create a hashed key.
    auto result_failure =
        ContractStorage::WriteHashedKey(versioned_parameters, hashed_payload, contract_account_id,
                                        world_state_modifier, 10, insufficient_resource_manager);

    // This should fail, as we have insufficient resources.
    ASSERT_FALSE(result_failure);
  }

  // Then create a recording from the access log so far, we must be able to replicate that the value
  // does not initially exist when this pre-state is applied.
  WorldStateRecording recording;
  world_state_modifier.CreateRecording(recording);

  // Then, create this key slot successfully.
  {
    // Create an unlimited resource manager.
    ice::TestGasResourceManager unlimited_resource_manager{};

    // Try to create the same hashed key.
    auto result_success =
        ContractStorage::WriteHashedKey(versioned_parameters, hashed_payload, contract_account_id,
                                        world_state_modifier, 10, unlimited_resource_manager);

    // This should succeed.
    ASSERT_TRUE(result_success);

    // Try to look up the hashed payload again via an integer key.
    auto post_creation_result =
        ContractStorage::LookupIntegerKey(Uint256FromHash(Keccak256::HashData(hashed_payload)),
                                          contract_account_id, world_state_modifier);

    // This value must now exist, since the creation was successful.
    ASSERT_TRUE(post_creation_result);
  }

  // Then, start simulating and apply the recording to before the failed lookup.
  world_state_modifier.Reset(true);
  world_state_modifier.InstallRecording(recording);

  // And we must be able to replicate the failed result.
  {
    // Try to look up the same hash via an integer key again.
    auto post_prestate_apply_result =
        ContractStorage::LookupIntegerKey(Uint256FromHash(Keccak256::HashData(hashed_payload)),
                                          contract_account_id, world_state_modifier);

    // This value must not exist.
    ASSERT_FALSE(post_prestate_apply_result);
  }
}

TEST(ContractStorageTest, ZeroState) {
  // Create the versioned parameters.
  VersionedProtocolParameters versioned_parameters;

  // Make sure we are not creating slots when writing zeros or reading non-existent values.
  versioned_parameters.dont_create_empty_storage = true;

  // Open a storage database.
  StorageDatabase storage_database{NewTestWorkDir("contract_storage"), {}};

  // Create the world state.
  ChainParameters chain_parameters;
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};

  // Create a contract account ID.
  std::size_t contract_account_id = 10;

  // Try and write a new small integer key with a value of zero. No gas should be consumed and no
  // state should be created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, 10, contract_account_id,
                                            world_state_modifier, 0, resource_manager));
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 0);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              0);
  }

  // Try and write a new large integer key with a value of zero. No gas should be consumed and no
  // state should be created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, uint256{1} << 200,
                                            contract_account_id, world_state_modifier, 0,
                                            resource_manager));
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 0);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              0);
  }

  // Try and write a new hashed key with a value of zero. No gas should be consumed and no state
  // should be created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, GetHashPayload("test"),
                                           contract_account_id, world_state_modifier, 0,
                                           resource_manager));
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 0);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              0);
  }

  // Try and read a non-existent small integer key. No gas should be consumed and no state should be
  // created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(versioned_parameters, 10, contract_account_id,
                                                     world_state_modifier, resource_manager)),
              0);
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 0);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              0);
  }

  // Try and read a non-existent large integer key. No gas should be consumed and no state should be
  // created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    ASSERT_EQ(EXPECT(ContractStorage::ReadIntegerKey(versioned_parameters, uint256{1} << 200,
                                                     contract_account_id, world_state_modifier,
                                                     resource_manager)),
              0);
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 0);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              0);
  }

  // Try and read a non-existent hashed key. No gas should be consumed and no state should be
  // created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    ASSERT_EQ(EXPECT(ContractStorage::ReadHashedKey(versioned_parameters, GetHashPayload("test"),
                                                    contract_account_id, world_state_modifier,
                                                    resource_manager)),
              0);
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 0);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              0);
  }

  // Try and write a new small integer key with a value of non-zero. Gas for one creation of a slot
  // and a cache insertion should be charged and one slot created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, 10, contract_account_id,
                                            world_state_modifier, 1, resource_manager));
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(),
              versioned_parameters.execution_gas_per_storage_slot_creation +
                  versioned_parameters.execution_gas_per_cache_insertion);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              1);
  }

  // Try and write a new large integer key with a value of non-zero. Gas for one creation of a slot
  // and a cache insertion should be charged and one slot created.
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    EXPECT(ContractStorage::WriteIntegerKey(versioned_parameters, uint256{1} << 200,
                                            contract_account_id, world_state_modifier, 1,
                                            resource_manager));
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(),
              versioned_parameters.execution_gas_per_storage_slot_creation +
                  versioned_parameters.execution_gas_per_cache_insertion);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              2);
  }

  // Try and write a new hashed key with a value of non-zero. Gas for one creation of a slot and two
  // cache insertions should be charged and two slots created (one for the type B and one for the
  // type B index).
  {
    ExecutionResourceManager resource_manager{kMaxPossibleGas, versioned_parameters};
    EXPECT(ContractStorage::WriteHashedKey(versioned_parameters, GetHashPayload("test"),
                                           contract_account_id, world_state_modifier, 1,
                                           resource_manager));
    ASSERT_EQ(resource_manager.GetTotalGasConsumed(),
              versioned_parameters.execution_gas_per_storage_slot_creation +
                  versioned_parameters.execution_gas_per_cache_insertion * 2);
    ASSERT_EQ(world_state.contract_storage_state.TakeBlockingSnapshot(storage_database)
                  .cache_snapshot.num_slots,
              4);
  }
}
