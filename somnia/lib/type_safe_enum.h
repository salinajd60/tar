#pragma once

#include "somnia/lib/common.h"

namespace somnia {

template <typename Enum>
struct TypeSafeEnum {
  template <typename T>
  static void TypeUsedForEnumValue(Enum value) {
    auto& types_used_for_enum = TypesUsedForEnum();
    std::size_t value_int = static_cast<std::size_t>(value);
    if (types_used_for_enum.size() <= value_int) {
      types_used_for_enum.resize(value_int + 1);
    }
    if (types_used_for_enum[value_int] == nullptr) {
      types_used_for_enum[value_int] = &typeid(T);
    }
    if (types_used_for_enum[value_int] != &typeid(T)) {
      spdlog::error("Mismatched types used for enum {} value {}. {} vs {}.", typeid(T).name(),
                    value_int, types_used_for_enum[value_int]->name(), typeid(T).name());
      RELEASE_ASSERT(false);
    }
  }

private:
  static std::vector<const std::type_info*>& TypesUsedForEnum() {
    static std::vector<const std::type_info*> map = {};
    return map;
  }
};

}  // namespace somnia