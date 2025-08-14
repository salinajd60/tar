#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include <ethash/keccak.hpp>

namespace somnia {

class Keccak256 {
public:
  static constexpr std::size_t HashLength = 32;

  static void HashData(Span<const std::uint8_t> data, Span<std::uint8_t> output) {
    RELEASE_ASSERT(output.size() == 32);
    Hash hash = HashData(data);
    memcpy(&output[0], &hash, 32);
  }

  static Hash HashData(Span<const std::uint8_t> data) {
    ethash::hash256 et_hash = ethash::keccak256(data.data(), data.size());
    Hash hash;
    memcpy(&hash, &et_hash.bytes, 32);
    return hash;
  }

  // Returns the empty hash, that is the hash of an empty byte array (i.e. HashData({})).
  static Hash EmptyHash() {
    static const Hash kEmptyHash = HashData({});
    return kEmptyHash;
  }
};

}  // namespace somnia