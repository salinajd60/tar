#include "somnia/lib/ops.h"
#include "somnia/lib/common_basic.h"

#include <gtest/gtest.h>

using namespace somnia;

ByteSpanConst GetBytecodeData(const std::vector<EVMOpCode>& ops) {
  return {reinterpret_cast<const std::uint8_t*>(ops.data()), ops.size()};
}

std::vector<bool> GetBitsetBooleans(const Bitset& bitset) {
  std::vector<bool> result;
  for (std::size_t i = 0; i < bitset.GetNumElements(); i++) {
    result.emplace_back(bitset.IsSet(i));
  }
  return result;
}

TEST(JumpdestAnalysisTest, BasicTest) {
  std::vector ops = {EVMOpCode::AND, EVMOpCode::JUMPDEST, EVMOpCode::SUB};
  Bitset result;
  CalculateValidJumpDestinationsForBytecode(GetBytecodeData(ops), result);
  ASSERT_EQ(GetBitsetBooleans(result), (std::vector{false, true, false}));
}

TEST(JumpdestAnalysisTest, PushPayload) {
  std::vector ops = {EVMOpCode::PUSH2, EVMOpCode::ADD, EVMOpCode::JUMPDEST, EVMOpCode::JUMPDEST};
  Bitset result;
  CalculateValidJumpDestinationsForBytecode(GetBytecodeData(ops), result);
  ASSERT_EQ(GetBitsetBooleans(result), (std::vector{false, false, false, true}));
}

TEST(JumpdestAnalysisTest, PushPayloadAtEnd) {
  std::vector ops = {EVMOpCode::ADD, EVMOpCode::JUMPDEST, EVMOpCode::PUSH23};
  Bitset result;
  CalculateValidJumpDestinationsForBytecode(GetBytecodeData(ops), result);
  ASSERT_EQ(GetBitsetBooleans(result), (std::vector{false, true, false}));
}

TEST(JumpdestAnalysisTest, LargeCode) {
  std::vector<EVMOpCode> ops;
  for (std::size_t i = 0; i < 10000; i++) {
    ops.emplace_back(EVMOpCode::PUSH3);
    ops.emplace_back(EVMOpCode::ADD);
    ops.emplace_back(EVMOpCode::JUMPDEST);
    ops.emplace_back(EVMOpCode::JUMPDEST);
    ops.emplace_back(EVMOpCode::JUMPDEST);
  }
  Bitset result;
  CalculateValidJumpDestinationsForBytecode(GetBytecodeData(ops), result);
  for (std::size_t i = 0; i < 10000; i++) {
    ASSERT_FALSE(result.IsSet(5 * i));
    ASSERT_FALSE(result.IsSet(5 * i + 1));
    ASSERT_FALSE(result.IsSet(5 * i + 2));
    ASSERT_FALSE(result.IsSet(5 * i + 3));
    ASSERT_TRUE(result.IsSet(5 * i + 4));
  }
}
