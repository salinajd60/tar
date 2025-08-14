#pragma once
#include "somnia/lib/common_basic.h"

namespace somnia {

class RIPEMD160 {
public:
  using Hash = std::array<std::uint8_t, 20>;

  static Hash HashData(Span<const std::uint8_t> data);
};

}  // namespace somnia