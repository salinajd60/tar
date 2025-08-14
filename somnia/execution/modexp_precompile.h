#pragma once

#include "somnia/lib/bignum.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include <limits>

namespace somnia {

// This class has helper functions for the ModExp precompile.
struct ModExp {
  // This will retrieve `size` bytes from input at `offset`, and pad with zeros if the input is too
  // short.
  static std::vector<std::uint8_t> GetBytesAt(ByteSpanConst input, std::size_t offset,
                                              std::size_t size) {
    // Calculate the number of bytes that are available in the input.
    std::size_t num_bytes_available = 0;
    if (input.size() >= offset) {
      num_bytes_available = input.size() - offset;
    }

    // Calculate the number of bytes to consume.
    std::size_t num_bytes_to_consume = std::min(num_bytes_available, size);

    // Build the output as zeros.
    std::vector<std::uint8_t> output;
    output.resize(size);

    // And copy in the bytes to consume.
    if (num_bytes_to_consume > 0) {
      PotentiallyZeroMemcpy(&output[0], &input[offset], num_bytes_to_consume);
    }
    return output;
  }

  static std::uint64_t CalculateGasRequired(uint256 base_len, uint256 exp_len, uint256 mod_len,
                                            ByteSpanConst input) {
    // This is an implementation of Geth's contracts.go:bigModExp:RequiredGas. Geth uses an
    // arbitrary width big integer library, but we are using 256-bit integers, so care is taken
    // below not to overflow intermediate steps by clamping values to 64-bits and staying in
    // 256-bit.

    // Retrieve the head 32 bytes of the exponent.
    std::vector<std::uint8_t> exponent_head;
    if (exp_len <= 32) {
      // The exponent is already under 32 bytes.
      exponent_head = GetBytesAt(input, base_len.ClampTo48Bit(), exp_len.To64BitUnsafe());
    } else {
      // The exponent is over 32 bytes. Get the first 32 bytes.
      exponent_head = GetBytesAt(input, base_len.ClampTo48Bit(), 32);
    }

    // Calculate the adjusted exponent length.
    std::uint64_t most_significant_bit_index = 0;
    std::uint64_t exponent_head_bit_length = BigNum::BitLength(exponent_head);
    if (exponent_head_bit_length > 0) {
      most_significant_bit_index = exponent_head_bit_length - 1;
    }

    uint256 adjusted_exponent_length = 0;
    if (!exp_len.FitsIn64Bit()) {
      // exp_len is very large, which will make adjusted_exponent_length very large. Clamp it to 64
      // bits to avoid any overflow.
      adjusted_exponent_length = std::numeric_limits<std::uint64_t>::max();
    } else if (exp_len > 32) {
      adjusted_exponent_length = exp_len - 32;
      adjusted_exponent_length *= 8;
    }
    adjusted_exponent_length += most_significant_bit_index;

    // Calculate the gas cost of the operation.
    uint256 gas = std::max(base_len, mod_len);

    // Clamp the lengths to 64-bits to avoid overflow below.
    gas = gas.ClampTo64Bit();

    // Add the EIP-2565 logic.
    gas = (gas + 7) / 8;
    gas = gas * gas;
    if (adjusted_exponent_length > 1) {
      gas = gas * adjusted_exponent_length;
    }
    gas /= 3;

    // Set a minimum of 200 gas.
    gas = std::max<uint256>(gas, 200);

    // Clamp to kMaxPossibleGas.
    return gas.ClampTo48Bit();
  }

  static void Execute(const ByteSpanConst base, const ByteSpanConst exp, const ByteSpanConst mod,
                      std::vector<std::uint8_t>& result) {
    BigNum::ModExp(base, exp, mod, result);
  }
};

}  // namespace somnia