#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/optional.h"
#include "somnia/lib/traits.h"
#include <blake3.h>
#include <fcntl.h>
#include <spdlog/spdlog.h>

namespace somnia {

struct StreamingBLAKE3 {
  StreamingBLAKE3() {
    blake3_hasher_init(&hasher);
  }

  void AddData(ByteSpanConst data) {
    blake3_hasher_update(&hasher, data.data(), data.size());
  }

  template <typename T>
  void AddStaticType(const T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    AddData(ByteSpanConst(reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)));
  }

  template <typename T>
  void AddStaticTypeSpan(Span<const T> values) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    AddData(Span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(values.data()),
                                     values.size() * sizeof(T)));
  }

  Hash Finalise() const {
    Hash hash;
    blake3_hasher_finalize(&hasher, hash.data(), hash.size());
    return hash;
  }

  void Reset() {
    blake3_hasher_reset(&hasher);
  }

private:
  blake3_hasher hasher;
};

class BLAKE3 {
public:
  static constexpr std::size_t HashLength = 32;

  static void HashData(Span<const std::uint8_t> data, Span<std::uint8_t> output) {
    DEBUG_ASSERT(output.size() == HashLength);
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    blake3_hasher_update(&hasher, data.data(), data.size());
    blake3_hasher_finalize(&hasher, output.data(), HashLength);
  }

  static Hash HashData(Span<const std::uint8_t> data) {
    Hash hash;
    HashData(data, Span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(&hash), 32));
    return hash;
  }

  static Hash HashData(std::string_view data) {
    return HashData(StringViewToByteSpan(data));
  }

  template <typename T>
  static Hash HashStaticType(const T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    return HashData(StaticTypeToByteSpan(value));
  }
};

}  // namespace somnia