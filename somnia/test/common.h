#pragma once

#include "somnia/contracts/contract_loader.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/keccak.h"
#include <gtest/gtest.h>
#include <filesystem>

namespace somnia {

// Creates a new empty temporary directory.
inline std::filesystem::path NewTestWorkDir(std::string test_name) {
  std::ostringstream oss;
  oss << std::filesystem::temp_directory_path().string();
  oss << "/somnia_test";
  CreateDirectoryIfNotExists(oss.str());
  oss << "/" << test_name;
  CreateDirectoryIfNotExists(oss.str());

  auto t = std::time(nullptr);
  auto tm = std::localtime(&t);

  oss << "/" << std::put_time(tm, "%Y%m%d-%H%M%S");

  std::vector<std::uint8_t> random_bytes(4);
  GenerateRandomBytes(random_bytes);
  oss << "-" << BytesToHex(random_bytes);

  std::filesystem::path workdir = oss.str();
  CreateDirectoryIfNotExists(workdir);
  return workdir;
}

#define ASSERT_BYTES_EQ(LHS, RHS) ASSERT_STREQ(BytesToHex(LHS).c_str(), BytesToHex(RHS).c_str())
#define ASSERT_BYTES_NE(LHS, RHS) ASSERT_STRNE(BytesToHex(LHS).c_str(), BytesToHex(RHS).c_str())

// Implementation of Solidity's formula for the storage slot of a mapping value, given the map's
// storage slot p, and the key k.
//
// See here for more details:
// https://docs.soliditylang.org/en/latest/internals/layout_in_storage.html
template <typename T>
inline uint256 CalculateSolidityMappingStorageSlot(uint256 p, T& k) {
  std::vector<std::uint8_t> hash_payload;
  SolidityABIEncoding::EncodeValue(hash_payload, std::make_tuple(k, p));

  // Return the hash of this payload.
  return Uint256FromHash(Keccak256::HashData(hash_payload));
}

}  // namespace somnia