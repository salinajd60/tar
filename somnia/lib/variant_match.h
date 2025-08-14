#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/tagged_variant.h"
#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>
#include <variant>

// This file defines a global function called somnia::Match, which is designed to dispatch a
// variant to different functors depending on the variant alternative, as fast as possible.
//
// This serves as an alternative to std::visit that doesn't rely on a function table in the
// implementation, and allows the compiler to generate assembly which is almost identical to a
// switch statement.
//
// This file also defines the function somnia::variant_index<V, T>(), which is a constexpr
// function that returns the index of a variant alternative type T that exists as part of variant V.
namespace somnia {
namespace detail {
// This is mostly based on visitor #4 in https://en.cppreference.com/w/cpp/utility/variant/visit
template <typename... Ts>
struct overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts>
overloaded(Ts...) -> overloaded<Ts...>;
}  // namespace detail

template <typename V, std::size_t FromIndex, typename Func>
FLATTEN FORCE_INLINE auto MatchHelper(V&& variant, Func&& func) {
  using DecayedVariant = std::decay_t<V>;
  if (std::holds_alternative<std::variant_alternative_t<FromIndex, DecayedVariant>>(variant)) {
    if constexpr (std::is_lvalue_reference_v<V>) {
      return func(*std::get_if<FromIndex>(&variant));
    } else {
      return func(std::move(*std::get_if<FromIndex>(&variant)));
    }
  } else if constexpr (FromIndex + 1 < std::variant_size_v<DecayedVariant>) {
    return MatchHelper<V, FromIndex + 1, Func>(std::forward<V>(variant), std::forward<Func>(func));
  } else {
    UNREACHABLE
  }
}

template <typename V, typename... Ts>
FLATTEN FORCE_INLINE auto Match(V&& variant, Ts&&... functors) {
  auto visitor = detail::overloaded{std::forward<Ts>(functors)...};
  return MatchHelper<V, 0>(std::forward<V>(variant), std::move(visitor));
}

template <typename VariantType, typename T, std::size_t index = 0>
constexpr std::size_t variant_index() {
  if constexpr (index == std::variant_size_v<VariantType>) {
    return index;
  } else if constexpr (std::is_same_v<std::variant_alternative_t<index, VariantType>, T>) {
    return index;
  } else {
    return variant_index<VariantType, T, index + 1>();
  }
}

template <typename... Ts>
[[nodiscard]] std::variant<Ts...> default_construct_variant(std::size_t index) {
  RELEASE_ASSERT(index < sizeof...(Ts));
  static constexpr std::variant<Ts...> table[] = {Ts{}...};
  return table[index];
}

}  // namespace somnia