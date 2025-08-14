#include "somnia/lib/alt_bn128.h"

#include <libff/algebra/curves/alt_bn128/alt_bn128_g1.hpp>
#include <libff/algebra/curves/alt_bn128/alt_bn128_pp.hpp>

namespace somnia {

// These helpers are adapted from
// https://github.com/erigontech/silkpre/blob/main/lib/silkpre/precompile.cpp.
namespace detail {

using Scalar = libff::bigint<libff::alt_bn128_q_limbs>;

void EnsureLibffInitialised() {
  static std::atomic_bool is_initialised = false;
  if (is_initialised) {
    return;
  }

  libff::inhibit_profiling_info = true;
  libff::inhibit_profiling_counters = true;
  libff::alt_bn128_pp::init_public_params();
  is_initialised = true;
}

static Scalar ToScalar(AltBN128::BigEndianInt256 integer) noexcept {
  mpz_t m;
  mpz_init(m);
  mpz_import(m, 32, /*order=*/1, /*size=*/1, /*endian=*/0, /*nails=*/0, integer.data());
  Scalar out{m};
  mpz_clear(m);
  return out;
}

static bool ValidElementOfFp(const Scalar& x) noexcept {
  return mpn_cmp(x.data, libff::alt_bn128_modulus_q.data, libff::alt_bn128_q_limbs) < 0;
}

static Optional<libff::alt_bn128_G1> DecodeG1Element(const AltBN128::G1Point& point_data) noexcept {
  Scalar x = ToScalar(point_data.x);
  if (!ValidElementOfFp(x)) {
    return std::nullopt;
  }

  Scalar y = ToScalar(point_data.y);
  if (!ValidElementOfFp(y)) {
    return std::nullopt;
  }

  if (x.is_zero() && y.is_zero()) {
    return libff::alt_bn128_G1::zero();
  }

  libff::alt_bn128_G1 point{x, y, libff::alt_bn128_Fq::one()};
  if (!point.is_well_formed()) {
    return {};
  }

  return point;
}

static Optional<libff::alt_bn128_Fq2> DecodeFP2Element(AltBN128::BigEndianInt256 a,
                                                       AltBN128::BigEndianInt256 b) noexcept {
  Scalar c0 = ToScalar(b);
  Scalar c1 = ToScalar(a);

  if (!ValidElementOfFp(c0) || !ValidElementOfFp(c1)) {
    return std::nullopt;
  }

  return libff::alt_bn128_Fq2{c0, c1};
}

static Optional<libff::alt_bn128_G2> DecodeG2Element(const AltBN128::G2Point& point_data) noexcept {
  Optional<libff::alt_bn128_Fq2> x = DecodeFP2Element(point_data.a, point_data.b);
  if (!x) {
    return std::nullopt;
  }

  Optional<libff::alt_bn128_Fq2> y = DecodeFP2Element(point_data.c, point_data.d);
  if (!y) {
    return std::nullopt;
  }

  if (x->is_zero() && y->is_zero()) {
    return libff::alt_bn128_G2::zero();
  }

  libff::alt_bn128_G2 point{*x, *y, libff::alt_bn128_Fq2::one()};
  if (!point.is_well_formed()) {
    return std::nullopt;
  }

  if (!(libff::alt_bn128_G2::order() * point).is_zero()) {
    // Wrong order, doesn't belong to the subgroup G2
    return std::nullopt;
  }

  return point;
}

static AltBN128::G1Point EncodeG1Element(libff::alt_bn128_G1 p) noexcept {
  AltBN128::G1Point out = {{}, {}};
  if (p.is_zero()) {
    return out;
  }

  p.to_affine_coordinates();

  auto x = p.X.as_bigint();
  auto y = p.Y.as_bigint();

  // Copy out the little endian values.
  static_assert(sizeof(x.data) == 32);
  std::memcpy(&out.x[0], x.data, 32);
  std::memcpy(&out.y[0], y.data, 32);

  // And swap to big-endian.
  std::reverse(out.x.begin(), out.x.end());
  std::reverse(out.y.begin(), out.y.end());
  return out;
}

}  // namespace detail

Optional<AltBN128::G1Point> AltBN128::EcAdd(const G1Point& point_a, const G1Point& point_b) {
  detail::EnsureLibffInitialised();

  Optional<libff::alt_bn128_G1> a = detail::DecodeG1Element(point_a);
  if (!a) {
    return std::nullopt;
  }

  Optional<libff::alt_bn128_G1> b = detail::DecodeG1Element(point_b);
  if (!b) {
    return std::nullopt;
  }

  libff::alt_bn128_G1 sum = *a + *b;
  return detail::EncodeG1Element(sum);
}

Optional<AltBN128::G1Point> AltBN128::EcMul(const G1Point& point, const BigEndianInt256& scalar) {
  detail::EnsureLibffInitialised();

  Optional<libff::alt_bn128_G1> x = detail::DecodeG1Element(point);
  if (!x) {
    return std::nullopt;
  }

  detail::Scalar n = detail::ToScalar(scalar);

  libff::alt_bn128_G1 product = n * *x;
  return detail::EncodeG1Element(product);
}

Optional<bool> AltBN128::EcPairing(Span<const G1Point> g1_points, Span<const G2Point> g2_points) {
  detail::EnsureLibffInitialised();

  RELEASE_ASSERT(g1_points.size() == g2_points.size());
  libff::alt_bn128_Fq12 accumulator = libff::alt_bn128_Fq12::one();

  for (std::size_t i = 0; i < g1_points.size(); i++) {
    Optional<libff::alt_bn128_G1> a = detail::DecodeG1Element(g1_points[i]);
    if (!a) {
      return std::nullopt;
    }

    Optional<libff::alt_bn128_G2> b = detail::DecodeG2Element(g2_points[i]);
    if (!b) {
      return std::nullopt;
    }

    if (a->is_zero() || b->is_zero()) {
      continue;
    }

    accumulator = accumulator *
        alt_bn128_miller_loop(alt_bn128_precompute_G1(*a), alt_bn128_precompute_G2(*b));
  }

  return alt_bn128_final_exponentiation(accumulator) == libff::alt_bn128_Fq12::one();
}
}  // namespace somnia