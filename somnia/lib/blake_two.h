#pragma once

#include <array>
#include <cstdint>

namespace somnia {

struct BLAKE2 {
public:
  static void Compress(std::array<std::uint64_t, 8>& h, const std::array<std::uint64_t, 16>& m,
                       const std::array<std::uint64_t, 2>& t, bool final, std::uint32_t rounds);
};

}  // namespace somnia