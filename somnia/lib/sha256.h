#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"

namespace somnia {

class Sha256 {
public:
  static Hash HashData(Span<const std::uint8_t> data);
};

}  // namespace somnia