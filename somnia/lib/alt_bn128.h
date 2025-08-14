#pragma once

#include "somnia/lib/common.h"

namespace somnia {

// This is an implementation of the alt_bn128 eliptive curve, for the Etheruem precompiles. It uses
// the libff library.
struct AltBN128 {
  // These can by byte-copied straight from the precompile arguments.
  using BigEndianInt256 = std::array<std::uint8_t, 32>;

  // This represents a "group 1" point on the curve which the pre-compiles operate on.
  struct G1Point {
    BigEndianInt256 x;
    BigEndianInt256 y;
  };

  // This represents a "group 2" point on the curve which the pre-compiles operate on.
  struct G2Point {
    BigEndianInt256 a;
    BigEndianInt256 b;
    BigEndianInt256 c;
    BigEndianInt256 d;
  };

  // These return a nullopt if any of the points were invalid.
  static Optional<G1Point> EcAdd(const G1Point& point_a, const G1Point& point_b);
  static Optional<G1Point> EcMul(const G1Point& point, const BigEndianInt256& scalar);
  static Optional<bool> EcPairing(Span<const G1Point> g1_points, Span<const G2Point> g2_points);
};

}  // namespace somnia