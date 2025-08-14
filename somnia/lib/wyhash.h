#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/traits.h"

// This is a stripped-down implementation of wyhash: https://github.com/wangyi-fudan/wyhash
// No big-endian support (because different values on different machines don't matter),
// hardcodes seed and the secret, reformats the code, and clang-tidy fixes.
//
// Adapted from
// https://github.com/martinus/unordered_dense/blob/d911053e390816ecc5dedd5a9d6b4bb5ed92b4c9/include/ankerl/unordered_dense.h#L161.
namespace somnia::wyhash {

using Salt = std::array<uint64_t, 4>;

namespace detail {
ALLOW_OVERFLOW inline void mum(uint64_t* a, uint64_t* b) {
#if defined(__SIZEOF_INT128__)
  __uint128_t r = *a;
  r *= *b;
  *a = static_cast<uint64_t>(r);
  *b = static_cast<uint64_t>(r >> 64U);
#elif defined(_MSC_VER) && defined(_M_X64)
  *a = _umul128(*a, *b, b);
#else
  uint64_t ha = *a >> 32U;
  uint64_t hb = *b >> 32U;
  uint64_t la = static_cast<uint32_t>(*a);
  uint64_t lb = static_cast<uint32_t>(*b);
  uint64_t hi{};
  uint64_t lo{};
  uint64_t rh = ha * hb;
  uint64_t rm0 = ha * lb;
  uint64_t rm1 = hb * la;
  uint64_t rl = la * lb;
  uint64_t t = rl + (rm0 << 32U);
  auto c = static_cast<uint64_t>(t < rl);
  lo = t + (rm1 << 32U);
  c += static_cast<uint64_t>(lo < t);
  hi = rh + (rm0 >> 32U) + (rm1 >> 32U) + c;
  *a = lo;
  *b = hi;
#endif
}

// multiply and xor mix function, aka MUM
ALLOW_OVERFLOW inline auto mix(uint64_t a, uint64_t b) -> uint64_t {
  mum(&a, &b);
  return a ^ b;
}

// read functions. WARNING: we don't care about endianness, so results are different on big endian!
ALLOW_OVERFLOW inline auto r8(const uint8_t* p) -> uint64_t {
  uint64_t v{};
  std::memcpy(&v, p, 8U);
  return v;
}

ALLOW_OVERFLOW inline auto r4(const uint8_t* p) -> uint64_t {
  uint32_t v{};
  std::memcpy(&v, p, 4);
  return v;
}

// reads 1, 2, or 3 bytes
ALLOW_OVERFLOW inline auto r3(const uint8_t* p, size_t k) -> uint64_t {
  return (static_cast<uint64_t>(p[0]) << 16U) | (static_cast<uint64_t>(p[k >> 1U]) << 8U) |
      p[k - 1];
}

// modified from https://github.com/going-digital/Prime64
ALLOW_OVERFLOW static inline unsigned long long mul_mod(unsigned long long a, unsigned long long b,
                                                        unsigned long long m) {
  unsigned long long r = 0;
  while (b) {
    if (b & 1) {
      unsigned long long r2 = r + a;
      if (r2 < r) {
        r2 -= m;
      }
      r = r2 % m;
    }
    b >>= 1;
    if (b) {
      unsigned long long a2 = a + a;
      if (a2 < a) {
        a2 -= m;
      }
      a = a2 % m;
    }
  }
  return r;
}
ALLOW_OVERFLOW static inline unsigned long long pow_mod(unsigned long long a, unsigned long long b,
                                                        unsigned long long m) {
  unsigned long long r = 1;
  while (b) {
    if (b & 1) {
      r = mul_mod(r, a, m);
    }
    b >>= 1;
    if (b) {
      a = mul_mod(a, a, m);
    }
  }
  return r;
}
ALLOW_OVERFLOW static inline unsigned sprp(unsigned long long n, unsigned long long a) {
  unsigned long long d = n - 1;
  unsigned char s = 0;
  while (!(d & 0xff)) {
    d >>= 8;
    s += 8;
  }
  if (!(d & 0xf)) {
    d >>= 4;
    s += 4;
  }
  if (!(d & 0x3)) {
    d >>= 2;
    s += 2;
  }
  if (!(d & 0x1)) {
    d >>= 1;
    s += 1;
  }
  unsigned long long b = pow_mod(a, d, n);
  if ((b == 1) || (b == (n - 1))) {
    return 1;
  }
  unsigned char r;
  for (r = 1; r < s; r++) {
    b = mul_mod(b, b, n);
    if (b <= 1) {
      return 0;
    }
    if (b == (n - 1)) {
      return 1;
    }
  }
  return 0;
}
ALLOW_OVERFLOW static inline unsigned is_prime(unsigned long long n) {
  if (n < 2 || !(n & 1)) {
    return 0;
  }
  if (n < 4) {
    return 1;
  }
  if (!sprp(n, 2)) {
    return 0;
  }
  if (n < 2047) {
    return 1;
  }
  if (!sprp(n, 3)) {
    return 0;
  }
  if (!sprp(n, 5)) {
    return 0;
  }
  if (!sprp(n, 7)) {
    return 0;
  }
  if (!sprp(n, 11)) {
    return 0;
  }
  if (!sprp(n, 13)) {
    return 0;
  }
  if (!sprp(n, 17)) {
    return 0;
  }
  if (!sprp(n, 19)) {
    return 0;
  }
  if (!sprp(n, 23)) {
    return 0;
  }
  if (!sprp(n, 29)) {
    return 0;
  }
  if (!sprp(n, 31)) {
    return 0;
  }
  if (!sprp(n, 37)) {
    return 0;
  }
  return 1;
}

// The wyrand PRNG that pass BigCrush and PractRand
ALLOW_OVERFLOW static inline uint64_t wyrand(uint64_t* seed) {
  *seed += 0x2d358dccaa6c78a5ull;
  return mix(*seed, *seed ^ 0x8bb84b93962eacc9ull);
}
}  // namespace detail

static constexpr Salt kDefaultSalt =
    std::array{UINT64_C(0xa0761d6478bd642f), UINT64_C(0xe7037ed1a0b428db),
               UINT64_C(0x8ebc6af09c88c6e3), UINT64_C(0x589965cc75374cc3)};

ALLOW_OVERFLOW inline auto hash(void const* key, size_t len, const Salt& salt) -> uint64_t {
  const auto secret = salt;

  auto const* p = static_cast<uint8_t const*>(key);
  uint64_t seed = secret[0];
  uint64_t a{};
  uint64_t b{};
  if (LIKELY(len <= 16)) {
    if (LIKELY(len >= 4)) {
      a = (detail::r4(p) << 32U) | detail::r4(p + ((len >> 3U) << 2U));
      b = (detail::r4(p + len - 4) << 32U) | detail::r4(p + len - 4 - ((len >> 3U) << 2U));
    } else if (LIKELY(len > 0)) {
      a = detail::r3(p, len);
      b = 0;
    } else {
      a = 0;
      b = 0;
    }
  } else {
    size_t i = len;
    if (UNLIKELY(i > 48)) {
      uint64_t see1 = seed;
      uint64_t see2 = seed;
      do {
        seed = detail::mix(detail::r8(p) ^ secret[1], detail::r8(p + 8) ^ seed);
        see1 = detail::mix(detail::r8(p + 16) ^ secret[2], detail::r8(p + 24) ^ see1);
        see2 = detail::mix(detail::r8(p + 32) ^ secret[3], detail::r8(p + 40) ^ see2);
        p += 48;
        i -= 48;
      } while (LIKELY(i > 48));
      seed ^= see1 ^ see2;
    }
    while (UNLIKELY(i > 16)) {
      seed = detail::mix(detail::r8(p) ^ secret[1], detail::r8(p + 8) ^ seed);
      i -= 16;
      p += 16;
    }
    a = detail::r8(p + i - 16);
    b = detail::r8(p + i - 8);
  }

  return detail::mix(secret[1] ^ len, detail::mix(a ^ secret[1], b ^ seed));
}

ALLOW_OVERFLOW inline auto hash(ByteSpanConst data, const Salt& salt) {
  return hash(reinterpret_cast<const char*>(data.data()), data.size(), salt);
}

ALLOW_OVERFLOW inline auto hash(uint64_t x, const Salt& salt) -> uint64_t {
  return detail::mix(x, salt[0]);
}

// This is a very fast 32-byte hasher. In my experiments (in MeasureHashQualities), it performs as
// well as default wyhash for 32-byte inputs, but is around 10x the speed if the data inputs are not
// spilled onto the stack.
ALLOW_OVERFLOW static inline uint64_t FastHashComponents(std::uint64_t data_a, std::uint64_t data_b,
                                                         std::uint64_t data_c, std::uint64_t data_d,
                                                         const Salt& salt) {
  auto a = (data_a ^ salt[0]);
  auto b = (data_b ^ salt[1]);
  auto c = (data_c ^ salt[2]);
  auto d = (data_d ^ salt[3]);
  auto f = detail::mix(a, b);
  auto g = detail::mix(c, d);
  auto result = detail::mix(f, g);
  return result;
}

template <typename T>
struct hasher {
  ALLOW_OVERFLOW std::uint64_t operator()(const T& value, const Salt& salt) {
    // This must be a packed struct which is trivially copyable.
    static_assert(somnia::traits::IsDefinitelyTriviallyComparable<T>);
    static_assert(std::is_trivially_copyable_v<T>);
    if constexpr (sizeof(T) <= 8) {
      // Hash the value as a uint64.
      std::uint64_t int_value = 0;
      memcpy(&int_value, &value, sizeof(T));
      return hash(int_value, salt);
    } else {
      // Hash the bytes.
      return hash(&value, sizeof(T), salt);
    }
  }
};

ALLOW_OVERFLOW static inline Salt make_salt(uint64_t seed) {
  Salt secret;

  uint8_t c[] = {15,  23,  27,  29,  30,  39,  43,  45,  46,  51,  53,  54,  57,  58,
                 60,  71,  75,  77,  78,  83,  85,  86,  89,  90,  92,  99,  101, 102,
                 105, 106, 108, 113, 114, 116, 120, 135, 139, 141, 142, 147, 149, 150,
                 153, 154, 156, 163, 165, 166, 169, 170, 172, 177, 178, 180, 184, 195,
                 197, 198, 201, 202, 204, 209, 210, 212, 216, 225, 226, 228, 232, 240};
  for (size_t i = 0; i < 4; i++) {
    uint8_t ok;
    do {
      ok = 1;
      secret[i] = 0;
      for (size_t j = 0; j < 64; j += 8) {
        secret[i] |= ((uint64_t)c[detail::wyrand(&seed) % sizeof(c)]) << j;
      }
      if (secret[i] % 2 == 0) {
        ok = 0;
        continue;
      }
      for (size_t j = 0; j < i; j++) {
#if defined(__GNUC__) || defined(__INTEL_COMPILER) || defined(__clang__)
        if (__builtin_popcountll(secret[j] ^ secret[i]) != 32) {
          ok = 0;
          break;
        }
#elif defined(_MSC_VER) && defined(_M_X64)
        if (_mm_popcnt_u64(secret[j] ^ secret[i]) != 32) {
          ok = 0;
          break;
        }
#else
        // manual popcount
        uint64_t x = secret[j] ^ secret[i];
        x -= (x >> 1) & 0x5555555555555555;
        x = (x & 0x3333333333333333) + ((x >> 2) & 0x3333333333333333);
        x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0f;
        x = (x * 0x0101010101010101) >> 56;
        if (x != 32) {
          ok = 0;
          break;
        }
#endif
      }
      if (ok && !detail::is_prime(secret[i])) {
        ok = 0;
      }
    } while (!ok);
  }
  return secret;
}

inline Salt RandomSalt() {
  return make_salt(RandomInteger<uint64_t>());
}

template <typename T>
struct default_randomised_hasher {
  std::uint64_t operator()(const T& value) const {
    return hasher<T>{}(value, kDefaultSalt);
  }
};

}  // namespace somnia::wyhash