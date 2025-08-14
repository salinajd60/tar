#include "cabinet.h"
#include "somnia/test/common.h"
#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::cabinet;

struct CabinetTest : ::testing::Test {
  StorageDatabase storage_database{NewTestWorkDir("storage_db"), {}};
};

TEST_F(CabinetTest, AddAndGet) {
  // Test contract data to add and get.
  std::vector<std::uint8_t> contract_data{0xde, 0xad, 0xbe, 0xef};

  // Setup a new contract DB.
  Cabinet cabinet({}, storage_database.GetDatabaseDirectory());

  // Add contract.
  auto contract_key = cabinet.AddContract(contract_data);

  // Get contract.
  auto code_handle = cabinet.GetContractHandle(contract_key);

  // Check that added contract and getted contract are equal.
  ASSERT_EQ(contract_data.size(), code_handle->size());
  for (std::size_t i = 0; i < contract_data.size(); i++) {
    ASSERT_EQ(contract_data[i], (*code_handle)[i]);
  }
}

TEST_F(CabinetTest, AddAndGetAcrossSnapshot) {
  // Test contract data to add and get.
  std::vector<std::uint8_t> contract_data{0xde, 0xad, 0xbe, 0xef};

  // Create new contract db, create a handle from this, take a snapshot, and then destroy the
  // database.
  Cabinet::ContractKey contract_key;
  Hash cabinet_snapshot;
  {
    Cabinet cabinet({}, storage_database.GetDatabaseDirectory());
    contract_key = cabinet.AddContract(contract_data);
    cabinet_snapshot = cabinet.TakeSnapshot(storage_database);
  }

  // Create another new contract db, load the snapshot, and get the previously added contract.
  Cabinet cabinet({}, storage_database.GetDatabaseDirectory());
  cabinet.LoadSnapshot(storage_database, cabinet_snapshot);
  auto code_handle = cabinet.GetContractHandle(contract_key);

  // Check that added contract and getted contract are equal.
  ASSERT_EQ(contract_data.size(), code_handle->size());
  for (std::size_t i = 0; i < contract_data.size(); i++) {
    ASSERT_EQ(contract_data[i], (*code_handle)[i]);
  }
}

TEST_F(CabinetTest, EvictedCacheLinesReloaded) {
  std::vector<std::uint8_t> contract_data_a{0xde, 0xad, 0xbe, 0xef};
  std::vector<std::uint8_t> contract_data_b{0xca, 0xfe, 0xba, 0xbe};

  // Setup a new contract DB.
  CabinetParameters cabinet_parameters;
  cabinet_parameters.max_in_memory_cache_size = 4;

  Cabinet cabinet{cabinet_parameters, storage_database.GetDatabaseDirectory()};

  // Add contract A and get code handle
  auto key_a = cabinet.AddContract(contract_data_a);
  auto handle_a = cabinet.GetContractHandle(key_a);

  // Add and get another contract.
  auto key_b = cabinet.AddContract(contract_data_b);
  auto handle_b = cabinet.GetContractHandle(key_b);

  // Then update the cache (which should evict the cache entry used by the first code handle).
  cabinet.UpdateCache();

  // Check that A's code handle works.
  ASSERT_EQ(contract_data_a.size(), handle_a->size());
  for (std::size_t i = 0; i < contract_data_a.size(); i++) {
    ASSERT_EQ(contract_data_a[i], (*handle_a)[i]);
  }

  // Check that B's code handle works
  ASSERT_EQ(contract_data_b.size(), handle_b->size());
  for (std::size_t i = 0; i < contract_data_b.size(); i++) {
    ASSERT_EQ(contract_data_b[i], (*handle_b)[i]);
  }
}