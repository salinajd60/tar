#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"
#include <fmt/core.h>
#include <expected>
#include <type_traits>

namespace somnia {

namespace detail {

// This type holds a value, with the appropriate constructors, but we specialise this to be able to
// store references using a pointer instead, so that it can be used in std::expected and friends.
template <typename T>
struct ResultContainer {
  template <typename U>
    requires std::is_convertible_v<U, T>
  ResultContainer(const U& u) : underlying_value(u) {}
  template <typename U>
    requires std::is_convertible_v<U, T>
  ResultContainer(U&& u) : underlying_value(std::forward<U>(u)) {}

  bool operator==(const ResultContainer&) const = default;

  T& value() {
    return underlying_value;
  }

  const T& value() const {
    return underlying_value;
  }

private:
  T underlying_value;
};

template <typename T>
  requires(std::is_reference_v<T>)
struct ResultContainer<T> {
  ResultContainer(T ref) : pointer(&ref) {}

  bool operator==(const ResultContainer&) const = default;

  T value() {
    return *pointer;
  }

private:
  std::remove_reference_t<T>* pointer;
};

}  // namespace detail

// Add a custom type which will represent a "void" error type.
struct VoidResultError {
  bool operator==(const VoidResultError&) const = default;
  bool operator!=(const VoidResultError&) const = default;
};

// This type does the job of std::unexpected, and is here to make the Result construction with an
// error explicit.
template <typename ErrorValue = VoidResultError>
struct ResultError {
  template <typename U>
    requires std::is_convertible_v<U, ErrorValue>
  ResultError(const U& u) : underlying_error(u) {}
  template <typename U>
    requires std::is_convertible_v<U, ErrorValue>
  ResultError(U&& u) : underlying_error(std::forward<U>(u)) {}
  ResultError() : underlying_error() {}

  bool operator==(const ResultError&) const = default;
  bool operator!=(const ResultError&) const = default;

  constexpr ErrorValue& error() noexcept {
    return underlying_error;
  }

  constexpr const ErrorValue& error() const noexcept {
    return underlying_error;
  }

private:
  ErrorValue underlying_error;
};

// Allow type deduction for the error value.
template <typename ErrorValue>
ResultError(ErrorValue) -> ResultError<ErrorValue>;

// This type allows a caller to explicitly create an OK version of a Result, similar to ResultError.
template <typename OkValue = void>
struct ResultOk {
  template <typename U>
    requires std::is_convertible_v<U, OkValue>
  ResultOk(const U& u) : underlying_value(u) {}
  template <typename U>
    requires std::is_convertible_v<U, OkValue>
  ResultOk(U&& u) : underlying_value(std::forward<U>(u)) {}
  ResultOk() : underlying_value() {}

  bool operator==(const ResultOk&) const = default;
  bool operator!=(const ResultOk&) const = default;

  constexpr OkValue& value() noexcept {
    return underlying_value;
  }

  constexpr const OkValue& value() const noexcept {
    return underlying_value;
  }

private:
  OkValue underlying_value;
};

// Specialise for void.
template <>
struct ResultOk<void> {};

// Allow type deduction for the ok value.
template <typename OkValue>
ResultOk(OkValue) -> ResultOk<OkValue>;

// The Result type wraps an std::expected, and provides exception free access.
template <typename OkValue, typename ErrorValue = VoidResultError>
struct NO_DISCARD Result {
  // Add the error constructors. We allow converting to an ErrorValue so long as the type itself is
  // not a result.
  constexpr Result(const ErrorValue& error)
    requires(!std::is_same_v<OkValue, ErrorValue>)
  : underlying_data(std::unexpected(error)) {}
  constexpr Result(const ResultError<ErrorValue>& error)
  : underlying_data(std::unexpected(error)) {}
  constexpr Result(ResultError<ErrorValue>&& error)
  : underlying_data(std::unexpected(std::move(error))) {}
  template <typename U>
    requires std::convertible_to<U, ErrorValue>
  constexpr Result(const ResultError<U>& error) : underlying_data(std::unexpected(error.error())) {}

  // Add the ok value constructors. We allow converting to OkValue so long as the type is not itself
  // a Result.
  constexpr Result() : underlying_data(detail::ResultContainer<OkValue>(OkValue())) {}
  template <typename U>
    requires std::convertible_to<U, detail::ResultContainer<OkValue>>
  constexpr Result(const U& value) : underlying_data(detail::ResultContainer<OkValue>(value)) {}
  template <typename U>
    requires std::convertible_to<U, detail::ResultContainer<OkValue>>
  constexpr Result(U&& value)
  : underlying_data(detail::ResultContainer<OkValue>(std::forward<U>(value))) {}
  constexpr Result(const ResultOk<OkValue>& value)
  : underlying_data(detail::ResultContainer<OkValue>(value.value())) {}
  constexpr Result(ResultOk<OkValue>&& value)
  : underlying_data(detail::ResultContainer<OkValue>(std::forward<OkValue>(value.value()))) {}

  bool operator==(const Result&) const = default;
  bool operator!=(const Result&) const = default;

  constexpr explicit operator bool() const noexcept {
    return underlying_data.operator bool();
  }

  constexpr bool is_ok() const noexcept {
    return underlying_data.operator bool();
  }

  constexpr OkValue& operator*() noexcept {
    DEBUG_ASSERT(is_ok());
    return underlying_data->value();
  }

  constexpr const OkValue& operator*() const noexcept {
    DEBUG_ASSERT(is_ok());
    return underlying_data->value();
  }

  constexpr std::decay_t<OkValue>* operator->() noexcept {
    DEBUG_ASSERT(is_ok());
    return &underlying_data->value();
  }

  constexpr const std::decay_t<OkValue>* operator->() const noexcept {
    DEBUG_ASSERT(is_ok());
    return &underlying_data->value();
  }

  constexpr OkValue& value() noexcept {
    DEBUG_ASSERT(is_ok());
    return underlying_data->value();
  }

  constexpr const OkValue& value() const noexcept {
    DEBUG_ASSERT(is_ok());
    return underlying_data->value();
  }

  constexpr ErrorValue& error() noexcept {
    DEBUG_ASSERT(!is_ok());
    return underlying_data.error().error();
  }

  constexpr const ErrorValue& error() const noexcept {
    DEBUG_ASSERT(!is_ok());
    return underlying_data.error().error();
  }

  template <typename U>
  Result<U, ErrorValue> map_to() {
    if (LIKELY(underlying_data)) {
      return Result<U, ErrorValue>(value());
    } else {
      return ResultError(error());
    }
  }

  template <typename Func>
  Result<std::invoke_result_t<Func&&, OkValue>, ErrorValue> map(Func&& func) {
    if (LIKELY(underlying_data)) {
      return func(value());
    } else {
      return ResultError(error());
    }
  }

  const OkValue& value_or(const OkValue& default_value) const {
    if (LIKELY(underlying_data)) {
      return value();
    } else {
      return default_value;
    }
  }

  Optional<OkValue> to_optional() const {
    if (LIKELY(underlying_data)) {
      return value();
    } else {
      return std::nullopt;
    }
  }

  template <typename Output>
  auto FormatTo(Output output) const
    requires(fmt::formattable<OkValue> && fmt::formattable<ErrorValue>)
  {
    if (underlying_data) {
      return fmt::format_to(output, "Ok({})", value());
    } else {
      return fmt::format_to(output, "Error({})", error());
    }
  }

  // These methods get an r-value out of the result for the purposes of the TRY macro. We have to
  // special case references.
  constexpr OkValue&& InternalGetTryRef() noexcept
    requires(!std::is_reference_v<OkValue>)
  {
    return std::move(underlying_data->value());
  }

  constexpr OkValue InternalGetTryRef() noexcept
    requires(std::is_reference_v<OkValue>)
  {
    return underlying_data->value();
  }

  NO_INLINE constexpr std::string InternalGetErrorString() noexcept {
    if constexpr (fmt::formattable<ErrorValue>) {
      return fmt::format("got error: {}", error());
    } else {
      return std::string("got error: error is not formattable");
    }
  }

private:
  std::expected<detail::ResultContainer<OkValue>, ResultError<ErrorValue>> underlying_data;
};

// Specialise the void result with an error.
template <typename ErrorValue>
struct NO_DISCARD Result<void, ErrorValue> {
  // Add the error constructors.
  constexpr Result(const ErrorValue& error)
    requires(!std::is_same_v<void, ErrorValue>)
  : underlying_data(std::unexpected(error)) {}
  constexpr Result(const ResultError<ErrorValue>& error)
  : underlying_data(std::unexpected(error)) {}
  constexpr Result(ResultError<ErrorValue>&& error)
  : underlying_data(std::unexpected(std::move(error))) {}
  template <typename U>
    requires(std::is_convertible_v<U, ErrorValue>)
  constexpr Result(const ResultError<U>& error) : underlying_data(std::unexpected(error.error())) {}

  // Add the default constructor for ok.
  constexpr Result() noexcept = default;
  constexpr Result(const ResultOk<void>&) : underlying_data() {}

  bool operator==(const Result&) const = default;
  bool operator!=(const Result&) const = default;

  constexpr explicit operator bool() const noexcept {
    return underlying_data.operator bool();
  }

  constexpr bool is_ok() const noexcept {
    return underlying_data.operator bool();
  }

  constexpr ErrorValue& error() noexcept {
    return underlying_data.error().error();
  }

  constexpr const ErrorValue& error() const noexcept {
    return underlying_data.error().error();
  }

  constexpr void InternalGetTryRef() noexcept {}

  template <typename Output>
  auto FormatTo(Output output) const {
    if (underlying_data) {
      return fmt::format_to(output, "Ok");
    } else {
      return fmt::format_to(output, "Error({})", error());
    }
  }

  NO_INLINE constexpr std::string InternalGetErrorString() noexcept {
    if constexpr (fmt::formattable<ErrorValue>) {
      return fmt::format("got error: {}", error());
    } else {
      return std::string("got error: error is not formattable");
    }
  }

private:
  std::expected<void, ResultError<ErrorValue>> underlying_data;
};

// Specialise the void result with a void error. This compiles to the equivalent of a boolean.
template <>
struct NO_DISCARD Result<void, VoidResultError> {
  // Add the error constructor.
  constexpr Result(const ResultError<VoidResultError>& error) : result_is_ok(false) {}

  // Add the default constructor for ok.
  constexpr Result() noexcept : result_is_ok{true} {}
  constexpr Result(const ResultOk<void>&) noexcept : result_is_ok(true) {}

  bool operator==(const Result&) const = default;
  bool operator!=(const Result&) const = default;

  constexpr explicit operator bool() const noexcept {
    return result_is_ok;
  }

  constexpr bool is_ok() const noexcept {
    return result_is_ok;
  }

  constexpr VoidResultError error() const noexcept {
    return VoidResultError{};
  }

  constexpr void InternalGetTryRef() noexcept {}

  template <typename Output>
  auto FormatTo(Output output) const {
    if (result_is_ok) {
      return fmt::format_to(output, "Ok");
    } else {
      return fmt::format_to(output, "Error");
    }
  }

  NO_INLINE constexpr std::string InternalGetErrorString() noexcept {
    return std::string("got error: void error");
  }

private:
  bool result_is_ok;
};

#define TRY(expr)                                  \
  (({                                              \
    auto expr_result = (expr);                     \
    if (UNLIKELY(!static_cast<bool>(expr_result))) \
      return ResultError{expr_result.error()};     \
    std::move(expr_result);                        \
  })).InternalGetTryRef()

#define TRY_WITH_ERROR(expr, err)                  \
  (({                                              \
    auto expr_result = (expr);                     \
    if (UNLIKELY(!static_cast<bool>(expr_result))) \
      return ResultError{err};                     \
    std::move(expr_result);                        \
  })).InternalGetTryRef()

#define TRY_WITH_RETURNED_ERROR(expr, err)         \
  (({                                              \
    auto expr_result = (expr);                     \
    if (UNLIKELY(!static_cast<bool>(expr_result))) \
      return err;                                  \
    std::move(expr_result);                        \
  })).InternalGetTryRef()

#define EXPECT(expr)                                                                          \
  (({                                                                                         \
    auto expr_result = (expr);                                                                \
    if (UNLIKELY(!static_cast<bool>(expr_result))) {                                          \
      ASSERT_FAILURE_IMPL("EXPECT(" #expr ")", expr_result.InternalGetErrorString().c_str()); \
    }                                                                                         \
    std::move(expr_result);                                                                   \
  })).InternalGetTryRef()

#ifndef NDEBUG
#define EXPECT_DEBUG(expr)                                               \
  (({                                                                    \
    auto expr_result = (expr);                                           \
    if (UNLIKELY(!static_cast<bool>(expr_result))) {                     \
      ASSERT_FAILURE_IMPL("EXPECT_DEBUG(" #expr ")",                     \
                          expr_result.InternalGetErrorString().c_str()); \
    }                                                                    \
    std::move(expr_result);                                              \
  })).InternalGetTryRef()
#else
#define EXPECT_DEBUG(expr) (expr).InternalGetTryRef()
#endif

}  // namespace somnia
