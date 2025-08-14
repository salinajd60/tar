#include "somnia/lib/hex_utils.h"
#include <hex.h>

namespace somnia {

void EncodeHexData(Span<const std::uint8_t> data, Span<char> output) {
  DEBUG_ASSERT(output.size() == 2 + data.size() * 2);
  output[0] = '0';
  output[1] = 'x';

#ifdef __AVX2__
  encodeHexVec(reinterpret_cast<std::uint8_t*>(output.data()) + 2, data.data(), data.size());
#else
  encodeHex(reinterpret_cast<std::uint8_t*>(output.data()) + 2, data.data(), data.size());
#endif
}

void DecodeHexData(Span<const char> data, Span<std::uint8_t> output) {
  DEBUG_ASSERT(output.size() * 2 == data.size());
#ifdef __AVX2__
  decodeHexVec(output.data(), reinterpret_cast<const std::uint8_t*>(data.data()), output.size());
#else
  decodeHexLUT(output.data(), reinterpret_cast<const std::uint8_t*>(data.data()), output.size());
#endif
}

void TrimHexString(const std::string_view& hex, std::string& output) {
  output.clear();
  output += "0x";

  // Strip 0x
  std::string_view stripped = hex;
  if (hex.rfind("0x", 0) == 0) {
    stripped = hex.substr(2);
  }

  bool only_zeroes = true;
  for (const char& hex_digit : stripped) {
    if (!only_zeroes) {
      output += hex_digit;
    } else if (hex_digit != '0') {
      output += hex_digit;
      only_zeroes = false;
    }
  }

  // This is to make sure zero comes out as 0x0, not 0x
  if (only_zeroes) {
    output += "0";
  }
}

std::string TrimHexString(const std::string_view& hex) {
  std::string output;
  TrimHexString(hex, output);
  return output;
}

}  // namespace somnia