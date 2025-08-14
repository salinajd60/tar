#pragma once

#include <algorithm>
#include <atomic>
#include <cassert>
#include <charconv>
#include <cstring>
#include <expected>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#define LIKELY(x) (__builtin_expect(false || (x), true))
#define UNLIKELY(x) (__builtin_expect(false || (x), false))
#define FLATTEN __attribute__((flatten))
#define NO_INLINE __attribute__((noinline))
#define PACKED_STRUCT_START _Pragma("pack(1)")
#define PACKED_STRUCT_END _Pragma("pack()")
#define FORCE_COMPILE_TIME_EVAL(e) (std::integral_constant<decltype(e), e>::value)
#define NO_DISCARD [[nodiscard]]
#define MAYBE_UNUSED [[maybe_unused]]
#define MUST_TAIL __attribute__((musttail))
#define ALLOW_OVERFLOW                                    \
  __attribute__((no_sanitize("signed-integer-overflow"))) \
  __attribute__((no_sanitize("unsigned-integer-overflow")))

#ifndef NDEBUG
// We don't force inline in debug mode, as it increases compile times significantly.
#define FORCE_INLINE inline
#define FORCE_INLINE_LAMBDA
#else
#define FORCE_INLINE inline __attribute__((always_inline))
#define FORCE_INLINE_LAMBDA __attribute__((always_inline))
#endif

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ASAN_ENABLED 1
#endif
#endif

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define TSAN_ENABLED 1
#endif
#endif

#ifdef TSAN_ENABLED
constexpr bool kTsanEnabled = true;
#else
constexpr bool kTsanEnabled = false;
#endif

#if defined(__has_feature)
#if __has_feature(undefined_behavior_sanitizer)
#define UBSAN_ENABLED 1
#endif
#endif

// clang-19 doesn't work with `preserve_none` and ASAN, so we don't use it when compiling with ASAN.
// https://github.com/llvm/llvm-project/issues/95928
#ifdef ASAN_ENABLED
#define PRESERVE_NO_REGISTERS
#else
#define PRESERVE_NO_REGISTERS __attribute__((preserve_none))
#endif

// This can be placed as an attribute on a function, and it will cause the function to be non
// inlined, and preserve all of its own registers. This means the caller does not need to preserve
// any registers (besides the parameters).
#define SLOW_PATH __attribute__((noinline)) __attribute__((cold)) __attribute__((preserve_all))

namespace somnia {
// This is implemented in common.cc, and use spdlog, but this avoids spdlog needing to be included
// in common_basic.h
void LogAssertFailure(const char* macro_invocation, const char* function, const char* file,
                      std::size_t line, const char* message);
}  // namespace somnia

#define ASSERT_FAILURE_IMPL(macro_invocation, message)                                     \
  (({                                                                                      \
    somnia::LogAssertFailure(macro_invocation, __FUNCTION__, __FILE__, __LINE__, message); \
    abort();                                                                               \
  }))

#define RELEASE_ASSERT(condition)                                     \
  do {                                                                \
    if (UNLIKELY(!(condition))) {                                     \
      ASSERT_FAILURE_IMPL("RELEASE_ASSERT(" #condition ")", nullptr); \
    }                                                                 \
  } while (0)

#ifdef NDEBUG
#define DEBUG_ASSERT(x)
#else
#define DEBUG_ASSERT(x)                                     \
  do {                                                      \
    if (UNLIKELY(!(x))) {                                   \
      ASSERT_FAILURE_IMPL("DEBUG_ASSERT(" #x ")", nullptr); \
    }                                                       \
  } while (0)
#endif

#ifdef NDEBUG
#define UNREACHABLE __builtin_unreachable();
#else
#define UNREACHABLE RELEASE_ASSERT(false);
#endif

#define ALLOW_UNUSED(x) (void)x

#define NON_COPYABLE_OR_MOVABLE(ClassName)         \
  ClassName(const ClassName&) = delete;            \
  ClassName(ClassName&&) = delete;                 \
  ClassName& operator=(const ClassName&) = delete; \
  ClassName& operator=(ClassName&&) = delete;

#define ONLY_MOVABLE(ClassName)                    \
  ClassName(const ClassName&) = delete;            \
  ClassName(ClassName&&) = default;                \
  ClassName& operator=(const ClassName&) = delete; \
  ClassName& operator=(ClassName&&) = default;

// These macros wrap a string literal in the ANSI colour escape codes.
#define ANSI_COLOUR(text, colour) "\033[" colour "m" text "\033[0m"
#define ANSI_RED(text) ANSI_COLOUR(text, "31")
#define ANSI_GREEN(text) ANSI_COLOUR(text, "32")
#define ANSI_BLUE(text) ANSI_COLOUR(text, "34")

namespace somnia {

#ifdef NDEBUG
static constexpr bool kDebugMode = false;
#else
static constexpr bool kDebugMode = true;
#endif

template <typename T>
using Span = std::span<T>;

// Somnia uses Keccak256 and BLAKE3, both of which are 256-bits.
using Hash = std::array<std::uint8_t, 32>;

using ByteSpan = Span<std::uint8_t>;
using ByteSpanConst = Span<const std::uint8_t>;

using EpochNumber = std::uint64_t;
using SequenceNumber = std::uint64_t;
using LedgerBlockNumber = std::uint64_t;
using UnixTimestampMillis = std::uint64_t;

using RealClock = std::chrono::system_clock;
using MonotonicClock = std::chrono::steady_clock;

using Address = std::array<std::uint8_t, 20>;

// Every transaction gets a unique ID which identifies it in the API. For Ethereum-style
// single-transactions this is the Keccak256 hash of the encoded transaction, matching Ethereum.
// For batched transactions, this is the first 30 bytes of the batch's merkle root, followed by
// the index of the transaction in the batch.
using TransactionId = Hash;

// Every transaction is submitted in a "transaction bundle", each of which includes N
// transactions. These also get a unique ID. This is the first 30 bytes of all of the bundle's
// transaction atoms, followed by two zero bytes.
using TransactionBundleId = Hash;

// Every account gets an account ID. This is unique to each account, and is assigned upon account
// creation.
using AccountId = std::uint64_t;

// We limit all account IDs to this value.
static constexpr AccountId kMaxAccountId = (1ull << 48) - 1;

// We only support 2^48 gas, for both validation and execution, as we downcast gas to 48 bits
// during execution.
static constexpr std::uint64_t kMaxPossibleGas = (1ull << 48) - 1;

inline std::string_view ByteSpanToStringView(ByteSpanConst byte_span) {
  return std::string_view{reinterpret_cast<const char*>(byte_span.data()), byte_span.size()};
}

inline ByteSpanConst StringViewToByteSpan(std::string_view string) {
  return ByteSpanConst(reinterpret_cast<const std::uint8_t*>(string.data()), string.size());
}

template <typename T>
inline ByteSpanConst StaticTypeToByteSpan(const T& element) {
  return ByteSpanConst(reinterpret_cast<const std::uint8_t*>(&element), sizeof(element));
}

template <typename T>
inline ByteSpanConst StaticTypeSpanToByteSpan(Span<const T> elements) {
  return ByteSpanConst(reinterpret_cast<const std::uint8_t*>(elements.data()),
                       sizeof(T) * elements.size());
}

template <typename T>
inline T ByteSpanToStaticType(ByteSpanConst data) {
  static_assert(std::is_trivially_copyable_v<T>);
  RELEASE_ASSERT(data.size() == sizeof(T));
  T value;
  memcpy(&value, data.data(), sizeof(T));
  return value;
}

template <typename T>
inline T StringViewToStaticType(std::string_view data) {
  static_assert(std::is_trivially_copyable_v<T>);
  RELEASE_ASSERT(data.size() == sizeof(T));
  T value;
  memcpy(&value, data.data(), sizeof(T));
  return value;
}

inline std::vector<std::uint8_t> StringViewToVector(std::string_view string) {
  return {reinterpret_cast<const std::uint8_t*>(string.data()),
          reinterpret_cast<const std::uint8_t*>(string.data()) + string.size()};
}

inline std::vector<std::uint8_t> StringToBytes(const std::string_view& string) {
  return std::vector<std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(string.data()),
      reinterpret_cast<const std::uint8_t*>(string.data()) + string.size());
}

template <typename T>
  requires(std::integral<T>)
inline bool ParseDecimalInteger(std::string_view string, T& value) {
  auto [ptr, ec] = std::from_chars(string.data(), string.data() + string.size(), value);
  if (ec != std::errc{}) {
    return false;
  }
  if (ptr != string.data() + string.size()) {
    // There were extra characters at the end of the string.
    return false;
  }
  return true;
}

template <typename SpanA, typename SpanB>
inline bool SpanDeepEquals(SpanA a, SpanB b) {
  return std::equal(std::begin(a), std::end(a), std::begin(b), std::end(b));
}

template <typename T>
constexpr FORCE_INLINE T SwapEndian(T value) {
  T result = 0;
  for (size_t i = 0; i < sizeof(T); ++i) {
    result |= ((value >> (8 * i)) & 0xFF) << (8 * (sizeof(T) - 1 - i));
  }
  return result;
}

inline bool IsPowerOfTwo(std::uint64_t value) {
  return (value > 0) && ((value & (~value + 1)) == value);
}

FORCE_INLINE void PotentiallyZeroMemcpy(void* dest, const void* src, std::size_t num_bytes) {
  // It is actually undefined to call memcpy with null pointers, even when num_bytes is set to 0.
  // This can cause compilers to assume certain pointers are non-null, which can cause them to
  // optimise out control flow.
  //
  // gcc does this, but clang intentionally does not (this can be verified on godbolt here:
  // https://godbolt.org/z/sfcGWb6Gz, if you switch between gcc and clang).
  //
  // See this article for details:
  // https://developers.redhat.com/articles/2024/12/11/making-memcpynull-null-0-well-defined
  //
  // We would like to avoid running a zero check every time we do a memcpy, although this is
  // required to have defined behaviour, so we skip the check only on clang.
#if !defined(__clang__) || defined(UBSAN_ENABLED)
  if (num_bytes == 0) {
    return;
  }
#endif

  memcpy(dest, src, num_bytes);
}

FORCE_INLINE void PotentiallyZeroMemmove(void* dest, const void* src, std::size_t num_bytes) {
  // See comment in PotentiallyZeroMemcpy.
#if !defined(__clang__) || defined(UBSAN_ENABLED)
  if (num_bytes == 0) {
    return;
  }
#endif

  memmove(dest, src, num_bytes);
}

FORCE_INLINE void PotentiallyZeroMemset(void* dest, int ch, std::size_t count) {
  // See comment in PotentiallyZeroMemcpy.
#if !defined(__clang__) || defined(UBSAN_ENABLED)
  if (count == 0) {
    return;
  }
#endif

  memset(dest, ch, count);
}

template <typename T, typename... Ts>
  requires(std::is_integral_v<T> && std::is_unsigned_v<T>)
FORCE_INLINE bool AdditionWillOverflow(T first, Ts... rest) {
  // Accumulate the values, checking for overflow with each addition.
  T sum = first;
  bool overflow = false;
  (
      [&](T value) {
        if (__builtin_add_overflow(sum, value, &sum)) {
          overflow = true;
        }
      }(rest),
      ...);
  return overflow;
}

// Gets the index of a specific type in a std::variant.
template <typename VariantType, typename T, std::size_t index = 0>
static inline consteval std::size_t VariantIndex() {
  static_assert(std::variant_size_v<VariantType> > index, "Type not found in variant");
  if constexpr (index == std::variant_size_v<VariantType>) {
    return index;
  } else if constexpr (std::is_same_v<std::variant_alternative_t<index, VariantType>, T>) {
    return index;
  } else {
    return VariantIndex<VariantType, T, index + 1>();
  }
}

// A type trait to determine if a type is in a variant, e.g.
// `TypeIsInVariant<int, std::variant<int, float>>::value`.
template <class T, class TypeList>
struct TypeIsInVariant;
template <class T, class... Ts>
struct TypeIsInVariant<T, std::variant<Ts...>>
: std::bool_constant<(... || std::is_same<T, Ts>{})> {};

template <typename Tuple, std::size_t FromIndex = 0, typename Func>
FLATTEN FORCE_INLINE void ForEachTupleElement(Tuple&& tuple, Func&& func) {
  if constexpr (FromIndex < std::tuple_size_v<std::decay_t<Tuple>>) {
    func(std::get<FromIndex>(tuple));
    ForEachTupleElement<Tuple, FromIndex + 1, Func>(std::forward<Tuple>(tuple),
                                                    std::forward<Func>(func));
  }
}

namespace detail {

template <std::size_t N, typename Tuple, std::size_t... Is>
auto TuplePrefixImpl(Tuple&& t, std::index_sequence<Is...>) {
  return std::tuple{std::get<Is>(std::forward<Tuple>(t))...};
}

}  // namespace detail

template <std::size_t N, typename Tuple>
auto TuplePrefix(Tuple&& t) {
  constexpr auto tuple_size = std::tuple_size<std::remove_reference_t<Tuple>>::value;
  static_assert(N <= tuple_size, "Requested prefix exceeds tuple size");
  return detail::TuplePrefixImpl<N>(std::forward<Tuple>(t), std::make_index_sequence<N>{});
}

class AtomicLock {
  std::atomic_flag locked = ATOMIC_FLAG_INIT;

public:
  void lock() {
    while (locked.test_and_set(std::memory_order_acquire)) {
      ;
    }
  }
  void unlock() {
    locked.clear(std::memory_order_release);
  }
};

// This is an equivalent to `std::function` but is move-only and supports move-only captured
// elements. We don't have access to `std::move_only_function` yet.
//
// Adapted from https://stackoverflow.com/questions/25330716/move-only-version-of-stdfunction.
template <typename T>
struct MoveOnlyFunction : public std::function<T> {
  template <typename Fn, typename En = void>
  struct wrapper;

  // specialization for CopyConstructible Fn
  template <typename Fn>
  struct wrapper<Fn, std::enable_if_t<std::is_copy_constructible<Fn>::value>> {
    Fn fn;

    template <typename... Args>
    auto operator()(Args&&... args) {
      return fn(std::forward<Args>(args)...);
    }
  };

  // specialization for MoveConstructible-only Fn
  template <typename Fn>
  struct wrapper<Fn,
                 std::enable_if_t<!std::is_copy_constructible<Fn>::value &&
                                  std::is_move_constructible<Fn>::value>> {
    Fn fn;

    wrapper(Fn&& fn) : fn(std::forward<Fn>(fn)) {}

    wrapper(wrapper&&) = default;
    wrapper& operator=(wrapper&&) = default;

    // these two functions are instantiated by std::function
    // and are never called
    wrapper(const wrapper& rhs) : fn(const_cast<Fn&&>(rhs.fn)) {
      RELEASE_ASSERT(false);
    }

    wrapper& operator=(wrapper&) {
      RELEASE_ASSERT(false);
    }

    template <typename... Args>
    auto operator()(Args&&... args) {
      return fn(std::forward<Args>(args)...);
    }
  };

  using base = std::function<T>;

public:
  MoveOnlyFunction() noexcept = default;
  MoveOnlyFunction(std::nullptr_t) noexcept : base(nullptr) {}

  template <typename Fn>
  MoveOnlyFunction(Fn&& f) : base(wrapper<Fn>{std::forward<Fn>(f)}) {}

  MoveOnlyFunction(MoveOnlyFunction&&) = default;
  MoveOnlyFunction& operator=(MoveOnlyFunction&&) = default;

  MoveOnlyFunction& operator=(std::nullptr_t) {
    base::operator=(nullptr);
    return *this;
  }

  template <typename Fn>
  MoveOnlyFunction& operator=(Fn&& f) {
    base::operator=(wrapper<Fn>{std::forward<Fn>(f)});
    return *this;
  }

  using base::operator();
};

// Any struct which is used in ChainParameters can use the `HELP` macro defined below, which will
// add a help message on the generated CLI arguments. See somnia/parameters/parameters.h for an
// example.
namespace detail {
struct ParametersHelpMessage {
  ParametersHelpMessage(const char* message, const char* file, std::size_t line)
  : message{message}, file{file}, line{line} {}

  const char* message;
  const char* file;
  std::size_t line;

  // Ignore this struct on equality checks.
  bool operator==(const ParametersHelpMessage& other) const {
    return true;
  };
};
#define HELP_CONCATENATE_DETAIL(x, y) x##y
#define HELP_CONCATENATE(x, y) HELP_CONCATENATE_DETAIL(x, y)
#define HELP(message)                                                       \
  detail::ParametersHelpMessage HELP_CONCATENATE(_kHelpMessage, __LINE__) = \
      detail::ParametersHelpMessage(message, __FILE__, __LINE__);
}  // namespace detail

}  // namespace somnia

template <>
struct std::hash<somnia::ByteSpanConst> {
  auto operator()(const somnia::ByteSpanConst& value) const {
    std::hash<std::string_view> hash{};
    return hash(std::string_view(reinterpret_cast<const char*>(value.data()), value.size()));
  }
};