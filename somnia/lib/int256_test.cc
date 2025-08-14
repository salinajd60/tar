#include "int256.h"
#include "fuzztest/fuzztest.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/logging.h"
#include <gtest/gtest.h>

using namespace somnia;

TEST(Uint256Test, Exp) {
  std::tuple<uint256, uint256, uint256> cases[] = {
      {4, 2, 16},
      {4, 1, 4},
      {4, 0, 1},
      {LoadU256Constant(0, 0, 1, 0), 2, 0},
      {LoadU256Constant(0, 1, 0, 0), 3, LoadU256Constant(0, 0, 0, 1)},
      {2, 256, 0},
  };

  for (auto [a, b, expected] : cases) {
    auto result = Uint256Exp(a, b);
    ASSERT_EQ(result, expected) << "a       =" << a.ToHexString() << std::endl
                                << "b       =" << b.ToHexString() << std::endl
                                << "actual  =" << result.ToHexString() << std::endl
                                << "expected=" << expected.ToHexString();
  }
}

TEST(Uint256Test, ShiftRight) {
  std::tuple<uint256, uint256, uint256> cases[] = {
      {1, 256, 0},
  };

  for (auto [a, b, expected] : cases) {
    auto result = a >> b;
    ASSERT_EQ(result, expected) << "a       =" << a.ToHexString() << std::endl
                                << "b       =" << b.ToHexString() << std::endl
                                << "actual  =" << result.ToHexString() << std::endl
                                << "expected=" << expected.ToHexString();
  }
}

TEST(Uint256Test, ShiftLeft) {
  std::tuple<uint256, uint256, uint256> cases[] = {
      {1, 256, 0},
  };

  for (auto [a, b, expected] : cases) {
    auto result = a >> b;
    ASSERT_EQ(result, expected) << "a       =" << a.ToHexString() << std::endl
                                << "b       =" << b.ToHexString() << std::endl
                                << "actual  =" << result.ToHexString() << std::endl
                                << "expected=" << expected.ToHexString();
  }
}

TEST(Uint256Test, ShiftArithmeticRight) {
  std::tuple<int256, uint256, int256> cases[] = {
      {-128, 256, -1},
      {128, 256, 0},
  };

  for (auto [a, b, expected] : cases) {
    auto result = a >> b;
    ASSERT_EQ(result, expected) << "a       =" << a.ToHexString() << std::endl
                                << "b       =" << b.ToHexString() << std::endl
                                << "actual  =" << result.ToHexString() << std::endl
                                << "expected=" << expected.ToHexString();
  }
}

// The fuzzer domain is a vector of bytes up to 32 in size, which we then load into a uint256.
using FuzzerInput = std::vector<std::uint8_t>;
auto FuzzerDomain = fuzztest::Arbitrary<std::vector<std::uint8_t>>().WithMaxSize(32);
uint256 LoadFuzzerValue(const FuzzerInput& bytes) {
  uint256 value = 0;
  PotentiallyZeroMemcpy(&value, bytes.data(), bytes.size());
  return value;
}

void Uint256DivFuzz(const FuzzerInput& a_bytes, const FuzzerInput& b_bytes) {
  // Load the values.
  uint256 a = LoadFuzzerValue(a_bytes);
  uint256 b = LoadFuzzerValue(b_bytes);

  // Early out if attempting to divide by zero, as this is undefined.
  if (b == 0) {
    return;
  }

  // Expect the result to be the same as clang's built in assembly.
  uint256 result = a / b;
  uint256 expected_result = a.BuiltInValue() / b.BuiltInValue();
  EXPECT_EQ(result, expected_result);
}
FUZZ_TEST(Uint256Test, Uint256DivFuzz).WithDomains(FuzzerDomain, FuzzerDomain);

void Uint256SDivFuzz(const FuzzerInput& a_bytes, const FuzzerInput& b_bytes) {
  // Load the values.
  int256 a = static_cast<int256>(LoadFuzzerValue(a_bytes));
  int256 b = static_cast<int256>(LoadFuzzerValue(b_bytes));

  // Early out if attempting to divide by zero, as this is undefined.
  if (b == 0) {
    return;
  }

  // Expect the result to be the same as clang's built in assembly.
  int256 result = a / b;
  int256 expected_result = a.BuiltInValue() / b.BuiltInValue();
  EXPECT_EQ(result, expected_result);
}
FUZZ_TEST(Uint256Test, Uint256SDivFuzz).WithDomains(FuzzerDomain, FuzzerDomain);

void Uint256ModFuzz(const FuzzerInput& a_bytes, const FuzzerInput& b_bytes) {
  // Load the values.
  uint256 a = LoadFuzzerValue(a_bytes);
  uint256 b = LoadFuzzerValue(b_bytes);

  // Early out if attempting to divide by zero, as this is undefined.
  if (b == 0) {
    return;
  }

  // Expect the result to be the same as clang's built in assembly.
  uint256 result = a % b;
  uint256 expected_result = a.BuiltInValue() % b.BuiltInValue();
  EXPECT_EQ(result, expected_result);
}
FUZZ_TEST(Uint256Test, Uint256ModFuzz).WithDomains(FuzzerDomain, FuzzerDomain);

void Uint256ExpFuzz(const FuzzerInput& a_bytes, const FuzzerInput& b_bytes) {
  // Load the values.
  uint256 a = LoadFuzzerValue(a_bytes);
  uint256 b = LoadFuzzerValue(b_bytes);

  // Turn the exponent into something not too large, so the implementation does not run for too
  // long.
  b = b % 1024;

  // Expect the result to be the same as the naive implementation.
  uint256 result = Uint256Exp(a, b);
  uint256 expected_result = 1;
  for (std::size_t i = 0; i < b.ClampTo64Bit(); i++) {
    expected_result = uint256::MulAllowingOverflow(expected_result, a);
  }
  EXPECT_EQ(result, expected_result);
}
FUZZ_TEST(Uint256Test, Uint256ExpFuzz).WithDomains(FuzzerDomain, FuzzerDomain);

void Uint256AddModFuzz(const FuzzerInput& a_bytes, const FuzzerInput& b_bytes,
                       const FuzzerInput& n_bytes) {
  // Load the values.
  uint256 a = LoadFuzzerValue(a_bytes);
  uint256 b = LoadFuzzerValue(b_bytes);
  uint256 n = LoadFuzzerValue(n_bytes);

  // `Uint256AddMod` contains assertions that the result matches clang's 512 bit arithmetic.
  Uint256AddMod(a, b, n);
}
FUZZ_TEST(Uint256Test, Uint256AddModFuzz).WithDomains(FuzzerDomain, FuzzerDomain, FuzzerDomain);

void Uint256MulModFuzz(const FuzzerInput& a_bytes, const FuzzerInput& b_bytes,
                       const FuzzerInput& n_bytes) {
  // Load the values.
  uint256 a = LoadFuzzerValue(a_bytes);
  uint256 b = LoadFuzzerValue(b_bytes);
  uint256 n = LoadFuzzerValue(n_bytes);

  // `Uint256MulMod` contains assertions that the result matches clang's 512 bit arithmetic.
  Uint256MulMod(a, b, n);
}
FUZZ_TEST(Uint256Test, Uint256MulModFuzz).WithDomains(FuzzerDomain, FuzzerDomain, FuzzerDomain);
