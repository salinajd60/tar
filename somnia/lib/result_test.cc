#include "somnia/lib/result.h"
#include "somnia/lib/common_basic.h"
#include <gtest/gtest.h>

using namespace somnia;

TEST(ResultTest, StringValue) {
  std::string original = "hello";
  Result<std::string> result = original;
  *result = "test";
  ASSERT_EQ(original, "hello");
}

TEST(ResultTest, StringReference) {
  std::string original = "hello";
  Result<std::string&> result = original;
  *result = "test";
  ASSERT_EQ(original, "test");
}

TEST(ResultTest, StringMove) {
  std::string original = "hello";
  Result<std::string> result = std::move(original);
  *result = "test";
  ASSERT_EQ(original, "");
}

Result<void> FunctionTestInner(std::uint64_t value) {
  if (value == 5) {
    return {};
  } else {
    return ResultError{};
  }
}

Result<void> FunctionTestOuter(std::uint64_t value) {
  TRY(FunctionTestInner(value));
  return ResultOk{};
}

TEST(ResultTest, VoidResult) {
  Result<void> result = FunctionTestOuter(5);
  ASSERT_TRUE(result);

  result = ResultError{};
  ASSERT_FALSE(result);
}

struct NonCopyable {
  NonCopyable() = default;

  NonCopyable(const NonCopyable&) {
    RELEASE_ASSERT(false && "cannot copy");
  }
  NonCopyable(NonCopyable&&) = default;
  NonCopyable& operator=(const NonCopyable&) {
    RELEASE_ASSERT(false && "cannot copy");
  }
  NonCopyable& operator=(NonCopyable&&) = default;
};

TEST(ResultTest, NoCopy) {
  auto inner = []() NO_INLINE -> Result<NonCopyable> { return NonCopyable{}; };
  auto outer = [&]() NO_INLINE -> Result<NonCopyable> {
    NonCopyable value = TRY(inner());
    return value;
  };
  ASSERT_TRUE(outer());
}

TEST(ResultTest, TryWithReference) {
  std::uint64_t original = 10;
  auto inner = [&]() NO_INLINE -> Result<std::uint64_t&> { return original; };
  auto outer = [&]() NO_INLINE -> Result<std::uint64_t&> {
    std::uint64_t& value = TRY(inner());
    value = 500;
    return value;
  };
  ASSERT_EQ(*outer(), 500);
}

TEST(ResultTest, OkValuePreservedWithMoveConstructor) {
  std::uint64_t ok_value = 42;
  Result<std::uint64_t> src_result{ok_value};

  Result<std::uint64_t> dst_result{std::move(src_result)};

  ASSERT_TRUE(dst_result.is_ok());
  ASSERT_EQ(*dst_result, ok_value);
}

TEST(ResultTest, OkValuePreservedWithCopyConstructor) {
  std::uint64_t ok_value = 42;
  Result<std::uint64_t> src_result{ok_value};
  Result<std::uint64_t>& src_result_ref = src_result;

  Result<std::uint64_t> dst_result{src_result_ref};

  ASSERT_TRUE(dst_result.is_ok());
  ASSERT_EQ(*dst_result, ok_value);
}

TEST(ResultTest, OkValuePreservedWithConstCopyConstructor) {
  std::uint64_t ok_value = 42;
  Result<std::uint64_t> src_result{ok_value};
  const Result<std::uint64_t>& src_result_ref = src_result;

  Result<std::uint64_t> dst_result{src_result_ref};

  ASSERT_TRUE(dst_result.is_ok());
  ASSERT_EQ(*dst_result, ok_value);
}

TEST(ResultTest, ErrorValuePreservedWithMoveConstructor) {
  std::uint64_t err_value = 42;
  Result<void, std::uint64_t> src_result{err_value};

  Result<void, std::uint64_t> dst_result{std::move(src_result)};

  ASSERT_TRUE(!dst_result.is_ok());
  ASSERT_EQ(dst_result.error(), err_value);
}

TEST(ResultTest, ErrorValuePreservedWithCopyConstructor) {
  std::uint64_t err_value = 42;
  Result<void, std::uint64_t> src_result{ResultError{err_value}};
  Result<void, std::uint64_t>& src_result_ref = src_result;

  Result<void, std::uint64_t> dst_result{src_result_ref};

  ASSERT_TRUE(!dst_result.is_ok());
  ASSERT_EQ(dst_result.error(), err_value);
}

TEST(ResultTest, ErrorValuePreservedWithConstCopyConstructor) {
  std::uint64_t err_value = 42;
  Result<void, std::uint64_t> src_result{err_value};
  const Result<void, std::uint64_t>& src_result_ref = src_result;

  Result<void, std::uint64_t> dst_result{src_result_ref};

  ASSERT_TRUE(!dst_result.is_ok());
  ASSERT_EQ(dst_result.error(), err_value);
}