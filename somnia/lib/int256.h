#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/result.h"
#include <limits>
#include <random>
#include <type_traits>

namespace somnia {

// We use our own wrapper around clang's built in 256-bit integer types. This is because we special
// case expensive operations such as division, for much faster routines, and allows us to implement
// our own custom formatting for these big integers.
//
// Note that this type intentionally does not implement static_cast downcasts. You must use the
// explicit downcast methods.
template <bool IsSigned>
class BigInt256 {
public:
  using BuiltIn64BitType = std::conditional_t<IsSigned, std::int64_t, std::uint64_t>;

#ifdef __CLION_IDE__
  // Clion does not yet support the _BigInt types, so it complains when assigning native integers to
  // this type via the `BuiltInType` constructor. This fixes it so the IDE does not complain.
  using BuiltInType = BuiltIn64BitType;
#else
  using BuiltInType = std::conditional_t<IsSigned, _BitInt(256), unsigned _BitInt(256)>;
#endif

private:
  BuiltInType value;

public:
  FORCE_INLINE constexpr BigInt256() = default;
  FORCE_INLINE constexpr BigInt256(BuiltInType v) : value(v) {}
  FORCE_INLINE constexpr BigInt256(const BigInt256& other) = default;
  FORCE_INLINE constexpr BigInt256(BigInt256&& other) = default;
  FORCE_INLINE constexpr BigInt256& operator=(const BigInt256& other) = default;
  FORCE_INLINE constexpr BigInt256& operator=(BigInt256&& other) = default;

  // Allow explicit type signed to unsigned conversions.
  FORCE_INLINE constexpr explicit BigInt256(BigInt256<!IsSigned> v)
  : value(static_cast<BuiltInType>(v.BuiltInValue())) {}

  FORCE_INLINE constexpr BigInt256 operator+() const {
    return *this;
  }

  FORCE_INLINE constexpr BigInt256 operator-() const {
    return BigInt256(-value);
  }

  FORCE_INLINE constexpr BigInt256 operator~() const {
    return BigInt256(~value);
  }

  FORCE_INLINE constexpr BigInt256& operator++() {
    ++value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256 operator++(int) {
    BigInt256 temp = *this;
    ++(*this);
    return temp;
  }

  FORCE_INLINE constexpr BigInt256& operator--() {
    --value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256 operator--(int) {
    BigInt256 temp = *this;
    --(*this);
    return temp;
  }

  ALLOW_OVERFLOW FORCE_INLINE constexpr BigInt256<false> Abs() const {
    if constexpr (IsSigned) {
      // We need to run the negation in the unsigned type, as otherwise -2^255 overflows when
      // negated which is undefined behaviour (although on a 2's complement machine it will be
      // identical).
      return value < 0 ? (static_cast<BigInt256<false>::BuiltInType>(0) -
                          static_cast<BigInt256<false>::BuiltInType>(value))
                       : value;
    } else {
      return value;
    }
  }

  FORCE_INLINE constexpr bool FitsIn64Bit() const {
    if constexpr (IsSigned) {
      return Abs() < (static_cast<BigInt256<false>::BuiltInType>(1) << 63);
    } else {
      return value < (static_cast<BigInt256<false>::BuiltInType>(1) << 64);
    }
  }

  FORCE_INLINE constexpr bool FitsIn48Bit() const {
    if constexpr (IsSigned) {
      return Abs() < (static_cast<BigInt256<false>::BuiltInType>(1) << 47);
    } else {
      return value < (static_cast<BigInt256<false>::BuiltInType>(1) << 48);
    }
  }

  FORCE_INLINE constexpr BuiltIn64BitType To64BitUnsafe() const {
    DEBUG_ASSERT(FitsIn64Bit());
    return static_cast<BuiltIn64BitType>(value);
  }

  FORCE_INLINE constexpr BuiltIn64BitType To64BitTruncated() const {
    return static_cast<BuiltIn64BitType>(value);
  }

  FORCE_INLINE constexpr Result<BuiltIn64BitType> To64Bit() const {
    if (LIKELY(FitsIn64Bit())) {
      return static_cast<BuiltIn64BitType>(value);
    } else {
      return ResultError{};
    }
  }

  FORCE_INLINE constexpr BuiltIn64BitType ClampTo64Bit() const
    requires(!IsSigned)
  {
    if (LIKELY(FitsIn64Bit())) {
      return static_cast<BuiltIn64BitType>(value);
    } else {
      return std::numeric_limits<std::uint64_t>::max();
    }
  }

  // For indices, we downcast them to 48-bits so that they can be safely operated on.
  FORCE_INLINE constexpr Result<BuiltIn64BitType> To48Bit() const {
    if (LIKELY(FitsIn48Bit())) {
      return static_cast<BuiltIn64BitType>(value);
    } else {
      return ResultError{};
    }
  }

  FORCE_INLINE constexpr BuiltIn64BitType ClampTo48Bit() const
    requires(!IsSigned)
  {
    if (LIKELY(FitsIn48Bit())) {
      return static_cast<BuiltIn64BitType>(value);
    } else {
      return (1ull << 48) - 1;
    }
  }

  FORCE_INLINE constexpr double ToDouble() const {
    return static_cast<double>(value);
  }

  FORCE_INLINE constexpr BigInt256 operator+(const BigInt256& other) const {
    return BigInt256(value + other.value);
  }

  FORCE_INLINE constexpr BigInt256 operator-(const BigInt256& other) const {
    return BigInt256(value - other.value);
  }

  FORCE_INLINE constexpr BigInt256 operator*(const BigInt256& other) const {
    return BigInt256(value * other.value);
  }

  static ALLOW_OVERFLOW FORCE_INLINE constexpr BigInt256 AddAllowingOverflow(const BigInt256& a,
                                                                             const BigInt256& b) {
    return BigInt256(a.value + b.value);
  }

  static ALLOW_OVERFLOW FORCE_INLINE constexpr BigInt256 SubAllowingUnderflow(const BigInt256& a,
                                                                              const BigInt256& b) {
    return BigInt256(a.value - b.value);
  }

  static ALLOW_OVERFLOW FORCE_INLINE constexpr BigInt256 MulAllowingOverflow(const BigInt256& a,
                                                                             const BigInt256& b) {
    return BigInt256(a.value * b.value);
  }

  // The result of -2^255 / -1 is technically undefined in C++, as the result overflows, but
  // Ethereum defines this to be -2^255. This routine converts the values to unsigned integers
  // via Abs, and then divides unsigned and corrects the sign afterwards. In this case,
  // `abs_value` will end up as the same value (which Abs defines to be the case), and
  // `abs_other_value` will be 1. The unsigned division will then be left as
  // `static_cast<uint256>(-2^255)`, and the sign will be determined to be positive, leaving the
  // value alone, which matches what Ethereum defines.
  //
  // The `DEBUG_ASSERT` below would still cause an overflow in this case though, which is why this
  // method is marked as ALLOW_OVERFLOW.
  ALLOW_OVERFLOW FORCE_INLINE BigInt256 operator/(const BigInt256& other) const {
    if (LIKELY(FitsIn64Bit() && other.FitsIn64Bit())) {
      // Fall back to native. The result is always <= `value` so this is safe.
      return To64BitUnsafe() / other.To64BitUnsafe();
    }

    if constexpr (IsSigned) {
      // For signed integers, divide the absolute values and then work out the sign.
      BigInt256<false> abs_value = static_cast<BigInt256<false>>(Abs());
      BigInt256<false> abs_other_value = static_cast<BigInt256<false>>(other.Abs());
      BigInt256<false> abs_result = abs_value / abs_other_value;

      bool this_is_positive = value >= 0;
      bool other_is_positive = other.value >= 0;
      bool result_is_negative = this_is_positive ^ other_is_positive;
      BigInt256 result = result_is_negative ? SubAllowingUnderflow(0, BigInt256(abs_result))
                                            : BigInt256(abs_result);
      DEBUG_ASSERT(result == (value / other.value));

      return result;
    } else {
      // For unsigned integers, use the fp256 library.
      auto [remainder, quotient] = FastUnsignedDivision(value, other.value);
      return BigInt256(quotient);
    }
  }

  FORCE_INLINE BigInt256 operator%(const BigInt256& other) const {
    if (LIKELY(FitsIn64Bit() && other.FitsIn64Bit())) {
      // Fall back to native. The result is always <= `other.value` so this is safe.
      return To64BitUnsafe() % other.To64BitUnsafe();
    }

    if constexpr (IsSigned) {
      // For signed integers, work out the modulo from the division itself.
      // a%b == a - (a/b)*b
      BigInt256 signed_division = *this / other;
      BigInt256 result = *this - (signed_division * other);
      DEBUG_ASSERT(result == (value % other.value));
      return result;
    } else {
      // For unsigned integers, use the fp256 library, which is faster.
      auto [remainder, quotient] = FastUnsignedDivision(value, other.value);
      return BigInt256(remainder);
    }
  }

  FORCE_INLINE constexpr BigInt256& operator+=(const BigInt256& other) {
    value += other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator-=(const BigInt256& other) {
    value -= other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator*=(const BigInt256& other) {
    value *= other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator/=(const BigInt256& other) {
    *this = *this / other;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator%=(const BigInt256& other) {
    *this = *this % other;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256 operator&(const BigInt256& other) const {
    return BigInt256(value & other.value);
  }

  FORCE_INLINE constexpr BigInt256 operator|(const BigInt256& other) const {
    return BigInt256(value | other.value);
  }

  FORCE_INLINE constexpr BigInt256 operator^(const BigInt256& other) const {
    return BigInt256(value ^ other.value);
  }

  FORCE_INLINE constexpr BigInt256 operator<<(const BigInt256<false>& other) const {
    if (other.BuiltInValue() >= 256) {
      // Special cased because the << operator is undefined when the shift is larger than the width
      // of the first operand.
      return 0;
    }
    return BigInt256(value << other.BuiltInValue());
  }

  FORCE_INLINE constexpr BigInt256 operator>>(const BigInt256<false>& other) const {
    if (other.BuiltInValue() >= 256) {
      // Special cased because the << operator is undefined when the shift is larger than the width
      // of the first operand.
      if constexpr (!IsSigned) {
        return 0;
      } else {
        // Handle sign extension.
        if (value < 0) {
          // Set all bits to 1.
          return -1;
        } else {
          // Set all bits to 0.
          return 0;
        }
      }
    }
    return BigInt256(value >> other.BuiltInValue());
  }

  FORCE_INLINE constexpr BigInt256& operator&=(const BigInt256& other) {
    value &= other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator|=(const BigInt256& other) {
    value |= other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator^=(const BigInt256& other) {
    value ^= other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator<<=(const BigInt256& other) {
    value <<= other.value;
    return *this;
  }

  FORCE_INLINE constexpr BigInt256& operator>>=(const BigInt256& other) {
    value >>= other.value;
    return *this;
  }

  FORCE_INLINE constexpr bool operator==(const BigInt256& other) const {
    return value == other.value;
  }

  FORCE_INLINE constexpr bool operator!=(const BigInt256& other) const {
    return value != other.value;
  }

  FORCE_INLINE constexpr bool operator<(const BigInt256& other) const {
    return value < other.value;
  }

  FORCE_INLINE constexpr bool operator<=(const BigInt256& other) const {
    return value <= other.value;
  }

  FORCE_INLINE constexpr bool operator>(const BigInt256& other) const {
    return value > other.value;
  }

  FORCE_INLINE constexpr bool operator>=(const BigInt256& other) const {
    return value >= other.value;
  }

  // This outputs a big endian hex representation.
  std::string ToHexString() const {
    return StaticTypeToHex(ByteSwapped());
  }

  // This outputs a big endian hex representation with leading zeroes removed.
  std::string ToShortHexString() const {
    if (operator==(0)) {
      return "0x0";
    }

    std::string full_hex_no_prefix = ToHexString().substr(2);
    int num_leading_zeros = 0;
    for (int i = 0; i < full_hex_no_prefix.length(); i++) {
      if (full_hex_no_prefix[i] == '0') {
        num_leading_zeros++;
      } else {
        break;
      }
    }

    std::string short_hex_no_prefix = full_hex_no_prefix.substr(num_leading_zeros);
    return "0x" + short_hex_no_prefix;
  }

  // This takes a big endian hex representation.
  static BigInt256 FromHexString(std::string_view hex)
    requires(!IsSigned)
  {
    // Load the big-endian hex into the value.
    BuiltInType value = HexToArrayWithStrippedLeadingZeros<BuiltInType>(hex);

    // Then swap endianness.
    value = SwapEndian(value);
    return value;
  }

  FORCE_INLINE constexpr BigInt256 ByteSwapped() const {
    return BigInt256(SwapEndian(value));
  }

  FORCE_INLINE constexpr BuiltInType BuiltInValue() const {
    return value;
  }

private:
  // We use the fp256 for integer division, it's around 10x faster than clang. This returns the
  // [remainder, quotient].
  static std::pair<BuiltInType, BuiltInType> FastUnsignedDivision(BuiltInType a, BuiltInType b)
    requires(!IsSigned);
};

using uint256 = BigInt256<false>;
using int256 = BigInt256<true>;

FORCE_INLINE uint256 LoadU256Constant(std::uint64_t a, std::uint64_t b, std::uint64_t c,
                                      std::uint64_t d) {
  uint256 output;
  std::uint64_t* output_ints = reinterpret_cast<std::uint64_t*>(&output);
  memcpy(output_ints, &a, 8);
  memcpy(output_ints + 1, &b, 8);
  memcpy(output_ints + 2, &c, 8);
  memcpy(output_ints + 3, &d, 8);
  return output;
}

FORCE_INLINE uint256 LoadU256Constant(std::uint64_t a) {
  return LoadU256Constant(a, 0, 0, 0);
}

#define UINT256_MAX LoadU256Constant(UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX)

inline std::string GetU256ConstantExpression(uint256 value) {
  std::uint64_t a;
  std::uint64_t b;
  std::uint64_t c;
  std::uint64_t d;
  std::uint64_t* value_ints = reinterpret_cast<std::uint64_t*>(&value);
  memcpy(&a, value_ints, 8);
  memcpy(&b, value_ints + 1, 8);
  memcpy(&c, value_ints + 2, 8);
  memcpy(&d, value_ints + 3, 8);
  std::stringstream os;
  os << "LoadU256Constant(" << a << "ull, " << b << "ull, " << c << "ull, " << d << "ull)";
  return os.str();
}

template <>
FORCE_INLINE uint256 SwapEndian(uint256 val) {
  union U {
    uint256 val;
    std::uint64_t raw[4];
  } src, dst;

  src.val = val;
  dst.raw[3] = __builtin_bswap64(src.raw[0]);
  dst.raw[2] = __builtin_bswap64(src.raw[1]);
  dst.raw[1] = __builtin_bswap64(src.raw[2]);
  dst.raw[0] = __builtin_bswap64(src.raw[3]);

  return dst.val;
}

inline Span<const std::uint8_t> GetUint256Bytes(const uint256& value) {
  return Span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&value), 32);
}

NO_INLINE inline uint256 Uint256Exp(uint256 base, uint256 exp) {
  // Solidity often does 2^x or 256^X using EXP. Special case this situation.
  if (LIKELY(base == 2)) {
    return static_cast<uint256>(1) << exp;
  }

  // This logic only works when `exp * 8` does not overflow, so we bound the exponent to something
  // reasonable (although the result is zero if exp is 32 or above).
  if (LIKELY(base == 256 && exp < 256)) {
    return static_cast<uint256>(1) << (exp * 8);
  }

  // Iterative exponentation by squares
  // https://en.wikipedia.org/wiki/Exponentiation_by_squaring#With_constant_auxiliary_memory
  // Also note that because of wrap-arounds, this function is effectively exponention mod 2**256.
  if (exp == 0) {
    return 1;
  }

  // We intentionally allow overflow in the calculation below as the semantics is modulo 2^256.
  uint256 y = 1;
  while (exp > 1) {
    if (exp % 2 == 1) {
      y = uint256::MulAllowingOverflow(y, base);
      exp--;
    }
    base = uint256::MulAllowingOverflow(base, base);
    exp /= 2;
  }

  return uint256::MulAllowingOverflow(base, y);
}

uint256 Uint256AddMod(uint256 a, uint256 b, uint256 n);
uint256 Uint256MulMod(uint256 a, uint256 b, uint256 n);

NO_INLINE inline uint256 Uint256SignExtend(uint256 b_big, uint256 x) {
  // If b == 31, then the length of the integer value is already 32 bytes
  // so there's no sign extension needed.
  // Although not explicity documented, any values larger than this seem to be
  // treated as if b == 31.
  if (b_big >= 31) {
    return x;
  }

  // Downcast b.
  std::uint64_t b = b_big.To64BitUnsafe();

  // Get the MSB of the (b+1)-byte integer to see what sign it has (uint256 is little-endian)
  bool is_negative = GetUint256Bytes(x)[b] & 0x80;  // 0b1000000 - get the MSB

  // Calculate the mask for each size b.
  constexpr std::array<uint256, 31> kSignExtendMasks = [] consteval {
    std::array<uint256, 31> masks;
    for (std::size_t i = 0; i < 31; i++) {
      // This is a mask for the first b+1 bytes of x (i.e. the value being sign-extended).
      masks[i] = (static_cast<uint256>(1) << (i + 1) * 8) - 1;
    }
    return masks;
  }();

  uint256 value_mask = kSignExtendMasks[b];
  if (is_negative) {
    // If it is negative, we need to set all bytes above b+1 to 0xff
    x |= ~value_mask;
  } else {
    // If it positive, we need to set all bytes above b+1 to 0x00
    x &= value_mask;
  }

  return x;
}

consteval Hash ZeroHash() {
  return Hash{};
}

inline Hash HashFromInt(uint256 integer) {
  // Convert the integer to big endian.
  integer = SwapEndian(integer);
  Hash hash{};
  static_assert(sizeof(hash) == sizeof(integer));
  memcpy(&hash, &integer, sizeof(integer));
  return hash;
}

inline uint256 Uint256FromHash(const Hash& hash) {
  uint256 integer;
  static_assert(sizeof(hash) == sizeof(integer));
  memcpy(&integer, &hash, sizeof(hash));
  // Convert the integer to little endian.
  integer = SwapEndian(integer);
  return integer;
}

inline std::string HashToHexString(Hash value) {
  return StaticTypeToHex(value);
}

inline std::string HashToShortHexString(Hash value) {
  return BytesToHex(ByteSpanConst(value.data(), 8));
}

inline std::ostream& operator<<(std::ostream& os, const Hash& value) {
  os << BytesToHex(value);
  return os;
}

inline constexpr uint256 Somi(std::uint64_t amount) {
  return static_cast<uint256>(amount) * static_cast<uint256>(1e18);
}

inline constexpr uint256 MilliSomi(std::uint64_t amount) {
  return static_cast<uint256>(amount) * static_cast<uint256>(1e15);
}

inline constexpr uint256 MicroSomi(std::uint64_t amount) {
  return static_cast<uint256>(amount) * static_cast<uint256>(1e12);
}

inline constexpr uint256 NanoSomi(std::uint64_t amount) {
  return static_cast<uint256>(amount) * static_cast<uint256>(1e9);
}

// Silly name, but this is a struct you can put a uint256 value which is already a hash.
// It can be used as a key in a hashmap, and it will just use the lower 64-bits as a hash,
// as it is already a hash itself.
struct HashableHash {
  Hash value;

  HashableHash(Hash v) : value{v} {}

  bool operator==(const HashableHash& other) const {
    return value == other.value;
  }
};

struct HashableHashLikeUint256 {
  uint256 value;

  HashableHashLikeUint256() : value{0} {}

  HashableHashLikeUint256(uint256 v) : value{v} {}

  bool operator==(const HashableHashLikeUint256& other) const {
    return value == other.value;
  }
};
}  // namespace somnia

template <>
struct std::hash<somnia::HashableHash> {
  auto operator()(const somnia::HashableHash& key) const {
    size_t result;
    memcpy(&result, &key.value, sizeof(size_t));
    return result;
  }
};

template <>
struct std::hash<somnia::HashableHashLikeUint256> {
  auto operator()(const somnia::HashableHashLikeUint256& key) const {
    size_t result;
    memcpy(&result, &key.value, sizeof(size_t));
    return result;
  }
};

#ifndef __CLION_IDE__
// CLion complains about duplicate definintions due to the CLion fix at the top of this file.
template <>
struct std::hash<somnia::uint256> {
  auto operator()(const somnia::uint256& key) const {
    return std::hash<std::string_view>{}({reinterpret_cast<const char*>(&key), sizeof(key)});
  }
};
#endif
