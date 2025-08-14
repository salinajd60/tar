#include "somnia/contracts/contract_loader.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

TEST(ContractLoaderTest, StaticTuple) {
  std::vector<std::uint8_t> encoded_data = HexToBytes(
      "0x000000000000000000000000000000000000000000000000000000000000000500000000000000000000000000"
      "00000000000000000000000000000000000006");

  // Decode the value.
  std::tuple<uint256, uint256> value;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(encoded_data, cursor, value);
  ASSERT_TRUE(result);
  ASSERT_EQ(cursor, encoded_data.size());
  ASSERT_EQ(std::get<0>(value), 5);
  ASSERT_EQ(std::get<1>(value), 6);

  // Then re-encode the value.
  std::vector<std::uint8_t> reencoded;
  SolidityABIEncoding::EncodeValue(reencoded, value);
  ASSERT_EQ(reencoded, encoded_data);
}

TEST(ContractLoaderTest, DynamicTuple) {
  std::vector<std::uint8_t> encoded_data = HexToBytes(
      "0x000000000000000000000000000000000000000000000000000000000000002000000000000000000000000000"
      "0000000000000000000000000000000000000200000000000000000000000000"
      "00000000000000000000000000000000000005000000000000000000000000000000000000000000000000000000"
      "0000000006");

  // Decode the value.
  std::tuple<std::vector<uint256>> value;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(encoded_data, cursor, value);
  ASSERT_TRUE(result);
  ASSERT_EQ(cursor, encoded_data.size());
  ASSERT_EQ(std::get<0>(value).size(), 2);
  ASSERT_EQ(std::get<0>(value)[0], 5);
  ASSERT_EQ(std::get<0>(value)[1], 6);

  // Then re-encode the value.
  std::vector<std::uint8_t> reencoded;
  SolidityABIEncoding::EncodeValue(reencoded, value);
  ASSERT_EQ(reencoded, encoded_data);
}

TEST(ContractLoaderTest, NestedDynamicTuple) {
  std::vector<std::uint8_t> encoded_data = HexToBytes(
      "0x000000000000000000000000000000000000000000000000000000000000002000000000000000000000000000"
      "00000000000000000000000000000000000005000000000000000000000000000000000000000000000000000000"
      "0000000040000000000000000000000000000000000000000000000000000000000000000668656c6c6f61000000"
      "0000000000000000000000000000000000000000000000");

  // Decode the value.
  std::tuple<std::tuple<uint256, std::vector<std::uint8_t>>> value;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(encoded_data, cursor, value);
  ASSERT_TRUE(result);
  ASSERT_EQ(cursor, encoded_data.size());
  ASSERT_EQ(std::get<0>(std::get<0>(value)), 5);
  ASSERT_EQ(std::get<1>(std::get<0>(value)).size(), 6);
  ASSERT_EQ(BytesToString(std::get<1>(std::get<0>(value))), "helloa");

  // Then re-encode the value.
  std::vector<std::uint8_t> reencoded;
  SolidityABIEncoding::EncodeValue(reencoded, value);
  ASSERT_EQ(reencoded, encoded_data);
}

TEST(ContractLoaderTest, StaticList) {
  std::vector<std::uint8_t> encoded_data = HexToBytes(
      "0x000000000000000000000000000000000000000000000000000000000000000200000000000000000000000000"
      "00000000000000000000000000000000000005000000000000000000000000000000000000000000000000000000"
      "0000000006");

  // Decode the value.
  std::vector<uint256> value;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(encoded_data, cursor, value);
  ASSERT_TRUE(result);
  ASSERT_EQ(cursor, encoded_data.size());
  ASSERT_EQ(value.size(), 2);
  ASSERT_EQ(value[0], 5);
  ASSERT_EQ(value[1], 6);

  // Then re-encode the value.
  std::vector<std::uint8_t> reencoded;
  SolidityABIEncoding::EncodeValue(reencoded, value);
  ASSERT_EQ(reencoded, encoded_data);
}

TEST(ContractLoaderTest, DynamicList) {
  std::vector<std::uint8_t> encoded_data = HexToBytes(
      "0x000000000000000000000000000000000000000000000000000000000000000200000000000000000000000000"
      "00000000000000000000000000000000000040000000000000000000000000000000000000000000000000000000"
      "0000000080000000000000000000000000000000000000000000000000000000000000000568656c6c6f00000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "0000000000000000047465737400000000000000000000000000000000000000000000000000000000");

  // Decode the value.
  std::vector<std::vector<std::uint8_t>> value;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(encoded_data, cursor, value);
  ASSERT_TRUE(result);
  ASSERT_EQ(cursor, encoded_data.size());
  ASSERT_EQ(value.size(), 2);
  ASSERT_EQ(BytesToString(value[0]), "hello");
  ASSERT_EQ(BytesToString(value[1]), "test");

  // Then re-encode the value.
  std::vector<std::uint8_t> reencoded;
  SolidityABIEncoding::EncodeValue(reencoded, value);
  ASSERT_EQ(reencoded, encoded_data);
}
