#include "somnia/lib/int256.h"

#include "somnia/lib/common_basic.h"
#include "somnia/lib/logging.h"
#include <ll/ll_div.c>

#include <gmp.h>

namespace somnia {

// We use the GMP big integer library for division, as it is considerably faster than clang's
// built-in implementation. GMP does have a very expensive overhead to (heap) allocate integers
// however, so this struct can be used to cache that overhead, and load the clang's built in integer
// types into the pre-allocated GMP integer. This is used in the routines below.
template <typename NativeInt>
struct AllocatedGMPInteger {
  mpz_t gmp_value;

  AllocatedGMPInteger() {
    // Initialise the GMP number.
    mpz_init(gmp_value);

    // Then import one bytes to bring to the native size, forcing GMP to allocate the correct number
    // of limbs.
    std::array<std::uint8_t, sizeof(NativeInt)> bytes;
    memset(bytes.data(), 1, bytes.size());
    mpz_import(gmp_value, sizeof(NativeInt), 1, 1, 1, 0, bytes.data());

    // This must have set the correct number of limbs.
    static_assert(sizeof(NativeInt) % 8 == 0);
    static_assert(sizeof(mp_limb_t) == 8);
    RELEASE_ASSERT(gmp_value->_mp_alloc == (sizeof(NativeInt) / 8));
    RELEASE_ASSERT(gmp_value->_mp_size == (sizeof(NativeInt) / 8));
  }

  ~AllocatedGMPInteger() {
    mpz_clear(gmp_value);
  }

  NON_COPYABLE_OR_MOVABLE(AllocatedGMPInteger);

  void SetValue(NativeInt value) {
    // Copy the bytes directly into the allocated space.
    DEBUG_ASSERT(gmp_value->_mp_alloc * sizeof(mp_limb_t) == sizeof(NativeInt));
    memcpy(gmp_value->_mp_d, &value, sizeof(NativeInt));

    // Then count the number of required limbs.
    gmp_value->_mp_size = sizeof(NativeInt) / sizeof(mp_limb_t);
    while (gmp_value->_mp_size > 0 && gmp_value->_mp_d[gmp_value->_mp_size - 1] == 0) {
      gmp_value->_mp_size--;
    }
  }

  NativeInt GetValue() const {
    // Copy the bytes directly out of the allocated space.
    DEBUG_ASSERT(gmp_value->_mp_alloc * sizeof(mp_limb_t) == sizeof(NativeInt));
    NativeInt value;
    memcpy(&value, gmp_value->_mp_d, sizeof(NativeInt));

    // Then mask by the number of limbs actually used, if that is under the full size.
    if (gmp_value->_mp_size != (sizeof(NativeInt) / sizeof(mp_limb_t))) {
      NativeInt mask = (NativeInt{1} << (gmp_value->_mp_size * 8 * sizeof(mp_limb_t))) - 1;
      value &= mask;
    }
    return value;
  }
};

template <bool IsSigned>
FLATTEN
    std::pair<typename BigInt256<IsSigned>::BuiltInType, typename BigInt256<IsSigned>::BuiltInType>
    BigInt256<IsSigned>::FastUnsignedDivision(BuiltInType a, BuiltInType b)
  requires(!IsSigned)
{
  // It's undefined to divide by zero.
  DEBUG_ASSERT(b != 0);

  // Statically allocate the GMP numbers used in this routine, to hide the overhead.
  static thread_local AllocatedGMPInteger<BuiltInType> dividend, divisor, quotient_gmp,
      remainder_gmp;

  // Load the values.
  dividend.SetValue(a);
  divisor.SetValue(b);

  // Run the GMP division routine.
  mpz_tdiv_qr(quotient_gmp.gmp_value, remainder_gmp.gmp_value, dividend.gmp_value,
              divisor.gmp_value);

  // And load the built-in values back out of GMP.
  BuiltInType quotient = quotient_gmp.GetValue();
  BuiltInType remainder = remainder_gmp.GetValue();

  // Expect this to match clang.
  DEBUG_ASSERT(remainder == (a % b));
  DEBUG_ASSERT(quotient == (a / b));
  return {remainder, quotient};
}

template class BigInt256<true>;
template class BigInt256<false>;

uint256 Uint256AddMod(uint256 a, uint256 b, uint256 n) {
  if (n == 0) {
    // This is the EVM semantics for ADDMOD.
    return 0;
  }

  // Load the values into GMP integers.
  using BuiltIn512 = unsigned _BitInt(512);
  static thread_local AllocatedGMPInteger<BuiltIn512> a_gmp, b_gmp, n_gmp;
  a_gmp.SetValue(a.BuiltInValue());
  b_gmp.SetValue(b.BuiltInValue());
  n_gmp.SetValue(n.BuiltInValue());

  // Add a and b.
  static thread_local AllocatedGMPInteger<BuiltIn512> added_gmp;
  mpz_add(added_gmp.gmp_value, a_gmp.gmp_value, b_gmp.gmp_value);

  // Then modulo that result.
  static thread_local AllocatedGMPInteger<BuiltIn512> result_gmp;
  mpz_mod(result_gmp.gmp_value, added_gmp.gmp_value, n_gmp.gmp_value);

  // Make sure this matches clang.
  DEBUG_ASSERT(
      result_gmp.GetValue() ==
      ((static_cast<BuiltIn512>(a.BuiltInValue()) + static_cast<BuiltIn512>(b.BuiltInValue())) %
       static_cast<BuiltIn512>(n.BuiltInValue())));

  // And return the result.
  return result_gmp.GetValue();
}

uint256 Uint256MulMod(uint256 a, uint256 b, uint256 n) {
  if (n == 0) {
    // This is the EVM semantics for MULMOD.
    return 0;
  }

  // Load the values into GMP integers.
  using BuiltIn512 = unsigned _BitInt(512);
  static thread_local AllocatedGMPInteger<BuiltIn512> a_gmp, b_gmp, n_gmp;
  a_gmp.SetValue(a.BuiltInValue());
  b_gmp.SetValue(b.BuiltInValue());
  n_gmp.SetValue(n.BuiltInValue());

  // Multiply a and b.
  static thread_local AllocatedGMPInteger<BuiltIn512> multiplied_gmp;
  mpz_mul(multiplied_gmp.gmp_value, a_gmp.gmp_value, b_gmp.gmp_value);

  // Then modulo that result.
  static thread_local AllocatedGMPInteger<BuiltIn512> result_gmp;
  mpz_mod(result_gmp.gmp_value, multiplied_gmp.gmp_value, n_gmp.gmp_value);

  // Make sure this matches clang.
  DEBUG_ASSERT(
      result_gmp.GetValue() ==
      ((static_cast<BuiltIn512>(a.BuiltInValue()) * static_cast<BuiltIn512>(b.BuiltInValue())) %
       static_cast<BuiltIn512>(n.BuiltInValue())));

  // And return the result.
  return result_gmp.GetValue();
}

}  // namespace somnia