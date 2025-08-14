#pragma once

#include "somnia/lib/common_basic.h"

#define MAGIC_ENUM_RANGE_MIN 0
#define MAGIC_ENUM_RANGE_MAX 512
#include "traits.h"

#include <magic_enum.hpp>
#include <magic_enum_switch.hpp>
#include <magic_enum_utility.hpp>

namespace somnia {

template <typename T, typename Func>
inline constexpr void ForEachEnum(Func&& func) {
  magic_enum::enum_for_each<T>(std::forward<Func>(func));
}

// The passed in lambda can take each instance of `T` as a constexpr.
template <typename T, typename Func>
inline constexpr auto EnumSwitch(T value, Func&& func) {
  return magic_enum::enum_switch(std::forward<Func>(func), value);
}

template <typename T>
consteval std::uint64_t MaximumEnumValue() {
  std::uint64_t max_value = 0;
  ForEachEnum<T>(
      [&](T value) { max_value = std::max(max_value, static_cast<std::uint64_t>(value)); });
  return max_value;
}

}  // namespace somnia
