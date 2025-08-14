#include "contract_stager.h"
#include <gtest/gtest.h>

#include "somnia/test/common.h"

using namespace somnia;
using namespace somnia::cabinet;

TEST(ContractStagerTest, StageAndUnstage) {
  Address contract_address = AddressFromInt(0xdeadbeef);
  std::vector<std::uint8_t> contract_data = {0xde, 0xad, 0xbe, 0xef};
  ContractStager contract_stager;

  // Stage contract.
  contract_stager.Stage(contract_address, contract_data);

  // Get staged contract.
  Optional<ByteSpanConst> staged_data_1 = contract_stager.GetStaged(contract_address);

  // Assert that staged contract is as expected.
  ASSERT_TRUE(staged_data_1.has_value());
  ASSERT_EQ(staged_data_1->size(), contract_data.size());
  for (std::size_t i = 0; i < contract_data.size(); i++) {
    ASSERT_EQ(contract_data[i], (*staged_data_1)[i]);
  }

  // Unstage contract.
  contract_stager.Unstage(contract_address);

  // Try to get staged contract.
  Optional<ByteSpanConst> staged_data_2 = contract_stager.GetStaged(contract_address);

  // Assert that no staged contract was returned.
  ASSERT_FALSE(staged_data_2.has_value());
}

TEST(ContractStagerTest, ToVector) {
  // Add some arbitrary bytes as the contract data.
  std::vector<std::pair<Address, std::vector<std::uint8_t>>> contracts = {
      {AddressFromInt(1), {0xde, 0xad, 0xbe, 0xef}},
      {AddressFromInt(2), {0xca, 0xfe, 0xba, 0xbe}},
      {AddressFromInt(3), {0xf0, 0x1d, 0xab, 0x1e}},
      {AddressFromInt(4), {0x5c, 0xa1, 0xab, 0x1e}}};
  Address contract_address_to_unstage = AddressFromInt(3);
  std::vector<std::pair<Address, std::vector<std::uint8_t>>> contracts_after_unstage = {
      {AddressFromInt(1), {0xde, 0xad, 0xbe, 0xef}},
      {AddressFromInt(2), {0xca, 0xfe, 0xba, 0xbe}},
      {AddressFromInt(4), {0x5c, 0xa1, 0xab, 0x1e}}};
  ContractStager contract_stager;

  // Stage the contracts.
  for (const auto& [contract_address, contract_data] : contracts) {
    contract_stager.Stage(contract_address, contract_data);
  }

  // Convert to vector.
  std::vector<std::pair<Address, ByteSpanConst>> staged_contracts_1;
  contract_stager.ToVector(staged_contracts_1);

  // Check the returned contracts are as expected.
  ASSERT_EQ(staged_contracts_1.size(), contracts.size());
  for (std::size_t i = 0; i < staged_contracts_1.size(); i++) {
    ASSERT_EQ(staged_contracts_1[i].first, contracts[i].first);
    ASSERT_EQ(staged_contracts_1[i].second.size(), contracts[i].second.size());
    for (std::size_t j = 0; j < staged_contracts_1[i].second.size(); j++) {
      ASSERT_EQ(staged_contracts_1[i].second[j], contracts[i].second[j]);
    }
  }

  // Unstage a contract.
  contract_stager.Unstage(contract_address_to_unstage);

  // Convert to vector again.
  std::vector<std::pair<Address, ByteSpanConst>> staged_contracts_2;
  contract_stager.ToVector(staged_contracts_2);

  // Check the returned contracts are as expected.
  ASSERT_EQ(staged_contracts_2.size(), contracts_after_unstage.size());
  for (std::size_t i = 0; i < staged_contracts_2.size(); i++) {
    ASSERT_EQ(staged_contracts_2[i].first, contracts_after_unstage[i].first);
    ASSERT_EQ(staged_contracts_2[i].second.size(), contracts_after_unstage[i].second.size());
    for (std::size_t j = 0; j < staged_contracts_2[i].second.size(); j++) {
      ASSERT_EQ(staged_contracts_2[i].second[j], contracts_after_unstage[i].second[j]);
    }
  }
}

TEST(ContractStagerTest, MaybeStagedContractHandleViewsInCabinet) {
  std::vector<std::uint8_t> contract_data = {0xde, 0xad, 0xbe, 0xef};
  Cabinet cabinet{{}, NewTestWorkDir("cabinet")};

  // Add to Cabinet.
  Cabinet::ContractKey contract_key = cabinet.AddContract(contract_data);

  // Make a MaybeStagedContractHandle from Cabinet.
  Cabinet::ContractHandle contract_handle = cabinet.GetContractHandle(contract_key);
  ContractStagerHandle contract{contract_handle};

  // Check the contract is as expected.
  ByteSpanConst resolved_contract = *contract;
  ASSERT_EQ(resolved_contract.size(), contract_data.size());
  for (std::size_t i = 0; i < contract_data.size(); i++) {
    ASSERT_EQ(contract_data[i], resolved_contract[i]);
  }
}

TEST(ContractStagerTest, MaybeStagedContractHandleInStager) {
  Address contract_address = AddressFromInt(0xdeadbeef);
  std::vector<std::uint8_t> contract_data = {0xde, 0xad, 0xbe, 0xef};
  ContractStager contract_stager;

  // Stage contract.
  contract_stager.Stage(contract_address, contract_data);

  // Make a MaybeStagedContractHandle view from this staged contract.
  Optional<ByteSpanConst> staged_contract = contract_stager.GetStaged(contract_address);
  ASSERT_TRUE(staged_contract.has_value());
  ContractStagerHandle contract{*staged_contract};

  // Check the contract is as expected.
  ByteSpanConst resolved_contract = *contract;
  ASSERT_EQ(resolved_contract.size(), contract_data.size());
  for (std::size_t i = 0; i < contract_data.size(); i++) {
    ASSERT_EQ(contract_data[i], resolved_contract[i]);
  }
}