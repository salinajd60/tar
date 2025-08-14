#pragma once

#include "somnia/lib/common_basic.h"

namespace somnia {

// This class provides some basic operations for big numbers represented as Big Endian byte arrays.
class BigNum {
public:
  static void ModExp(ByteSpanConst base, ByteSpanConst exp, ByteSpanConst mod,
                     std::vector<uint8_t>& result);
  static bool IsZero(ByteSpanConst value);
  static std::size_t BitLength(ByteSpanConst value);
};

}  // namespace somnia