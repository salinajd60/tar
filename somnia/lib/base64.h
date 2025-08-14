#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include <vector>

namespace somnia {

void EncodeBase64Data(Span<const std::uint8_t> data, std::string& output);
void DecodeBase64Data(Span<const char> data, std::vector<std::uint8_t>& output);

}  // namespace somnia