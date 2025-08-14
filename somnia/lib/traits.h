#pragma once

#include "dynamic_slab.h"
#include "somnia/lib/collections.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/optional.h"
#include <assert.h>
#include <fmt/core.h>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

namespace somnia::traits {

// Safe enums have `kNumValues` set and fit in one byte.
template <typename T, typename = void>
struct IsSafeEnum : std::false_type {};

template <typename T>
    struct IsSafeEnum < T,
    std::enable_if_t<std::is_enum_v<T> && T::kNumValues<T(256)>> : std::true_type {};

template <typename T>
inline constexpr bool IsIntegral =
    (std::is_integral_v<T> || std::is_same_v<T, uint256> || std::is_same_v<T, int256>) &&
    !traits::IsSafeEnum<T>::value;

template <typename T>
inline constexpr bool IsFloatingPoint = std::is_floating_point_v<T>;

template <typename T>
struct IsOptional : std::false_type {};
template <typename T>
struct IsOptional<Optional<T>> : std::true_type {};

template <typename T>
struct IsUniquePtr : std::false_type {};
template <typename T>
struct IsUniquePtr<std::unique_ptr<T>> : std::true_type {};

template <typename T>
struct IsHeapOptional : std::false_type {};
template <typename T>
struct IsHeapOptional<HeapOptional<T>> : std::true_type {};

template <typename T>
struct IsSmallVector : std::false_type {};

template <typename T, std::size_t N>
struct IsSmallVector<SmallVector<T, N>> : std::true_type {};

template <typename T>
using IsVector = std::disjunction<
    std::is_same<T, std::vector<typename T::value_type, typename T::allocator_type>>,
    IsSmallVector<T>>;

template <typename T>
using IsTriviallyCopyableVector =
    std::bool_constant<IsVector<T>::value && std::is_trivially_copyable<T>::value>;

template <typename T>
using IsDynamicSlab = std::is_same<T, DynamicSlab<typename T::value_type>>;

template <typename T>
using IsNonTriviallyCopyableVector =
    std::bool_constant<IsVector<T>::value && !std::is_trivially_copyable<T>::value>;

template <typename T>
struct IsArray : std::false_type {};
template <typename T, std::size_t N>
struct IsArray<std::array<T, N>> : std::true_type {};

template <typename T>
using IsSpan = std::is_same<T, Span<typename T::element_type>>;

template <typename T>
using IsUnorderedSet = std::is_same<T, UnorderedSet<typename T::key_type>>;

template <typename T>
using IsOrderedSet = std::is_same<T, OrderedSet<typename T::key_type>>;

template <typename T>
using IsOrderedMap = std::bool_constant<
    std::is_same_v<T, OrderedMap<typename T::key_type, typename T::mapped_type>> ||
    std::is_same_v<T, std::map<typename T::key_type, typename T::mapped_type>>>;

template <typename T>
using IsUnorderedMap =
    std::is_same<T,
                 UnorderedMap<typename T::key_type, typename T::mapped_type, typename T::hasher>>;

template <typename T>
using IsMap = std::bool_constant<IsOrderedMap<T>::value || IsUnorderedMap<T>::value>;

template <typename T>
struct IsVariant : std::false_type {};

template <typename... Args>
struct IsVariant<std::variant<Args...>> : std::true_type {};

template <typename T>
inline constexpr bool IsDefinitelyTriviallyComparable = std::has_unique_object_representations_v<T>;

template <typename T>
inline constexpr bool HasAnyPaddingBytes = !std::has_unique_object_representations_v<T>;

template <typename T>
inline constexpr bool IsFormattable = fmt::is_formattable<T>::value;

template <typename T, typename Tuple>
struct TupleHasType;
template <typename T, typename... Us>
struct TupleHasType<T, std::tuple<Us...>> : std::disjunction<std::is_same<T, Us>...> {};

// Helpers to extract function parameters and return types.

template <typename T>
struct FunctionTraits;

template <typename Ret, typename... Args>
struct FunctionTraits<Ret(Args...)> {
  using ReturnType = Ret;
  using ArgsTuple = std::tuple<Args...>;
  static constexpr std::size_t NumArgs = sizeof...(Args);
};

// Specialisation for function pointers.
template <typename Ret, typename... Args>
struct FunctionTraits<Ret (*)(Args...)> : FunctionTraits<Ret(Args...)> {};

// Specialisation for class method pointers.
template <typename Ret, typename Class, typename... Args>
struct FunctionTraits<Ret (Class::*)(Args...)> : FunctionTraits<Ret(Args...)> {
  using ClassType = Class;
};

// Specialisation for const class method pointers.
template <typename Ret, typename Class, typename... Args>
struct FunctionTraits<Ret (Class::*)(Args...) const> : FunctionTraits<Ret(Args...)> {
  using ClassType = Class;
};

template <typename Func>
using ReturnType = typename FunctionTraits<Func>::ReturnType;

template <typename Func>
using ArgumentsTuple = typename FunctionTraits<Func>::ArgsTuple;

template <typename Func>
inline constexpr std::size_t NumArgs() {
  return FunctionTraits<Func>::NumArgs;
}

// This helper function is implemented solely to deduce the type of prefixed tuples. We return a
// default constructed tuple here since we're only concerned with this function's return type.
template <typename Tuple, std::size_t... Indices>
std::tuple<std::tuple_element_t<Indices, Tuple>...>
PrefixedTupleImpl(std::index_sequence<Indices...>) {
  return {};
};

// Generated a tuple type consisting of the first N types of the given tuple.
template <std::size_t N, typename Tuple>
using GetPrefixedTuple = decltype(PrefixedTupleImpl<Tuple>(std::make_index_sequence<N>{}));

}  // namespace somnia::traits
