#pragma once

#include "evm_common.h"
#include "modexp_precompile.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/lib/alt_bn128.h"
#include "somnia/lib/blake_two.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/kzg4844.h"
#include "somnia/lib/ripemd160.h"
#include "somnia/lib/sha256.h"

namespace somnia {

struct PrecompileExecutor {
  FORCE_INLINE static bool IsPrecompile(const Address& contract_address) {
    // Pre-compiles are small integer addresses in big endian format. A target address whose first 8
    // bytes are non-zero is therefore definitely not a precompile, and this is a trivial check
    // which can be inlined.
    std::uint64_t first_eight_bytes;
    static_assert(8 <= sizeof(contract_address));
    memcpy(&first_eight_bytes, contract_address.data(), 8);
    if (first_eight_bytes != 0) {
      // This is definitely not a precompile.
      return false;
    }

    // This could be a precompile. Convert the address to a little endian integer.
    uint256 address_integer = AddressToUint256(contract_address);

    // And see if this is in our precompile range.
    return address_integer >= 0x1 && address_integer <= 0xa;
  }

  static EvmCallFrameResult
  ExecutePrecompile(const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager,
                    const VersionedProtocolParameters& versioned_parameters) {
    DEBUG_ASSERT(IsPrecompile(request.GetAccountUsedForCode()));

    // These are defined here:
    // https://github.com/ethereum/go-ethereum/blob/master/core/vm/contracts.go#L44
    // also see https://www.evm.codes/precompiled
    if (request.GetAccountUsedForCode() == AddressFromInt(0x1)) {
      return ExecuteECRecover(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x2)) {
      return ExecuteSHA256(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x3)) {
      return ExecuteRIPEMD160(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x4)) {
      return ExecuteIdentity(request, resource_manager);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x5)) {
      return ExecuteModExp(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x6)) {
      return ExecuteEcAdd(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x7)) {
      return ExecuteEcMul(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x8)) {
      return ExecuteEcPairing(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0x9)) {
      return ExecuteBlake2f(request, resource_manager, versioned_parameters);
    } else if (request.GetAccountUsedForCode() == AddressFromInt(0xa)) {
      return ExecutePointEvaluation(request, resource_manager, versioned_parameters);
    }

    // This must not be reachable as we assume the contract is a precompile.
    RELEASE_ASSERT(false);
    return EvmExecutionStatus::PRECOMPILE_REVERTED;
  }

private:
  static EvmCallFrameResult
  ExecuteECRecover(const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager,
                   const VersionedProtocolParameters& versioned_parameters) {
    DEBUG_ASSERT(request.GetAccountUsedForCode() == AddressFromInt(0x1));

    // This is the ecrecover precompile. Defined in
    // https://github.com/ethereum/go-ethereum/blob/master/core/vm/contracts.go#L215
    //
    // This costs 3000 gas.
    if (!resource_manager.ConsumeGas(versioned_parameters.ecrecover_execution_gas)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Pad the input to 128 bytes.
    std::array<std::uint8_t, 128> padded_data = {};
    std::size_t num_bytes_to_copy = std::min<std::size_t>(request.GetCallData().size(), 128);
    PotentiallyZeroMemcpy(&padded_data[0], request.GetCallData().data(), num_bytes_to_copy);

    // The input is defined as [hash, v, r, s], each 32 bytes.
    Hash hash;
    uint256 v_raw;
    uint256 r;
    uint256 s;
    memcpy(&hash, &padded_data[0], 32);
    memcpy(&v_raw, &padded_data[32], 32);
    memcpy(&r, &padded_data[64], 32);
    memcpy(&s, &padded_data[96], 32);

    // Swap the endian-ness to little-endian.
    v_raw = v_raw.ByteSwapped();
    r = r.ByteSwapped();
    s = s.ByteSwapped();

    // This whole conversion appears not to be documented anywhere - this is likely because of how
    // type 0 (legacy) ethereum transaction signatures are encoded. This behaviour was gleaned
    // from geth's code:
    // https://github.com/ethereum/go-ethereum/blob/9848e9b046f67bfef015b4ac7c834c8de9229147/core/vm/contracts.go#L252
    if (v_raw != 27 && v_raw != 28) {
      return EvmCallFrameResult::SuccessWithData({});
    }
    bool v = v_raw.To64BitUnsafe() == 28;

    // Then build the signature.
    ecdsa::Signature signature =
        ecdsa::BuildSignatureFromParts(static_cast<std::uint64_t>(v), r, s);

    // Recover the address.
    Optional<Address> address = ecdsa::RecoverAddressFromSignature(hash, signature);
    if (!address) {
      // EC recover returns no data when the recovery fails.
      return EvmCallFrameResult::SuccessWithData({});
    }

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::array<std::uint8_t, 32> return_data;
    return_data = {};
    static_assert(sizeof(Address) == 20);
    memcpy(&return_data[12], address->data(), 20);

    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult ExecuteSHA256(const EvmCallFrameRequest& request,
                                          ExecutionResourceManager& resource_manager,
                                          const VersionedProtocolParameters& versioned_parameters) {
    // This is the SHA-256 precompile. Calculate the gas required.
    std::uint64_t gas_required = 60 + 12 * ((request.GetCallData().size() + 31) / 32);
    gas_required *= versioned_parameters.sha256_precompile_gas_multiplier;
    if (!resource_manager.ConsumeGas(gas_required)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Then hash the call data.
    Hash hash = Sha256::HashData(request.GetCallData());

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::array<std::uint8_t, 32> return_data;
    return_data = hash;
    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult
  ExecuteRIPEMD160(const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager,
                   const VersionedProtocolParameters& versioned_parameters) {
    // This is the RIPEMD-160 precompile. Calculate the gas required.
    std::uint64_t gas_required = 600 + 120 * ((request.GetCallData().size() + 31) / 32);
    gas_required *= versioned_parameters.ripemd160_precompile_gas_multiplier;
    if (!resource_manager.ConsumeGas(gas_required)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Then hash the call data.
    RIPEMD160::Hash hash = RIPEMD160::HashData(request.GetCallData());

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::array<std::uint8_t, 32> return_data;
    return_data = {};

    static_assert(sizeof(RIPEMD160::Hash) <= sizeof(decltype(return_data)));
    static constexpr std::size_t kStartOffset =
        sizeof(decltype(return_data)) - sizeof(RIPEMD160::Hash);

    memcpy(&return_data[kStartOffset], hash.data(), hash.size());

    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult ExecuteIdentity(const EvmCallFrameRequest& request,
                                            ExecutionResourceManager& resource_manager) {
    // identity precompile, just returns the input (i.e. same as MCOPY).
    // https://www.evm.codes/precompiled?fork=cancun#0x04
    ByteSpanConst calldata = request.GetCallData();

    std::uint64_t data_word_size = (calldata.size() + 31ull) / 32ull;
    if (!resource_manager.ConsumeGas(15 + 3 * data_word_size)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::vector<std::uint8_t> return_data;
    return_data.clear();

    // Simply copy the data over and return.
    return_data.insert(return_data.end(), calldata.begin(), calldata.end());
    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult ExecuteModExp(const EvmCallFrameRequest& request,
                                          ExecutionResourceManager& resource_manager,
                                          const VersionedProtocolParameters& versioned_parameters) {
    ByteSpanConst input = request.GetCallData();

    // Parse lengths
    uint256 base_len, exp_len, mod_len;
    {
      std::vector<std::uint8_t> base_len_data = ModExp::GetBytesAt(input, 0, 32);
      std::vector<std::uint8_t> exp_len_data = ModExp::GetBytesAt(input, 32, 32);
      std::vector<std::uint8_t> mod_len_data = ModExp::GetBytesAt(input, 64, 32);

      Hash base_len_hash, exp_len_hash, mod_len_hash;
      std::move(base_len_data.begin(), base_len_data.end(), base_len_hash.begin());
      std::move(exp_len_data.begin(), exp_len_data.end(), exp_len_hash.begin());
      std::move(mod_len_data.begin(), mod_len_data.end(), mod_len_hash.begin());

      base_len = Uint256FromHash(base_len_hash);
      exp_len = Uint256FromHash(exp_len_hash);
      mod_len = Uint256FromHash(mod_len_hash);
    }

    // Remove the lengths from the input.
    if (input.size() > 96) {
      input = ByteSpanConst{input.data() + 96, input.size() - 96};
    } else {
      input = ByteSpanConst{};
    }

    std::uint64_t gas_required = ModExp::CalculateGasRequired(base_len, exp_len, mod_len, input);
    gas_required *= versioned_parameters.modexp_precompile_gas_multiplier;
    if (!resource_manager.ConsumeGas(gas_required)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    std::uint64_t base_len_64 = base_len.ClampTo64Bit();
    std::uint64_t exp_len_64 = exp_len.ClampTo64Bit();
    std::uint64_t mod_len_64 = mod_len.ClampTo64Bit();

    // Handle a special case when both the base and mod length is zero
    if (base_len == 0 && mod_len == 0) {
      return EvmCallFrameResult::SuccessWithData({});
    }

    std::vector<std::uint8_t> base = ModExp::GetBytesAt(input, 0, base_len_64);
    std::vector<std::uint8_t> exp = ModExp::GetBytesAt(input, base_len_64, exp_len_64);
    std::vector<std::uint8_t> mod = ModExp::GetBytesAt(input, base_len_64 + exp_len_64, mod_len_64);

    static thread_local std::vector<std::uint8_t> result;
    ModExp::Execute(base, exp, mod, result);

    // Left pad the result to the length of the modulus.
    result.insert(result.begin(), std::max(0UL, mod_len_64 - result.size()), 0);

    return EvmCallFrameResult::SuccessWithData(result);
  }

  static EvmCallFrameResult ExecuteEcAdd(const EvmCallFrameRequest& request,
                                         ExecutionResourceManager& resource_manager,
                                         const VersionedProtocolParameters& versioned_parameters) {
    // Try and consume a fixed gas fee of 150.
    if (!resource_manager.ConsumeGas(150 * versioned_parameters.ecadd_precompile_gas_multiplier)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Pad the input to 128 bytes.
    std::array<std::uint8_t, 128> padded_data = {};
    std::size_t num_bytes_to_copy = std::min<std::size_t>(request.GetCallData().size(), 128);
    PotentiallyZeroMemcpy(&padded_data[0], request.GetCallData().data(), num_bytes_to_copy);

    // Copy straight into the big-endian `AltBN128` points.
    AltBN128::G1Point point_a;
    AltBN128::G1Point point_b;
    static_assert(sizeof(point_a) == 64);
    memcpy(&point_a, &padded_data[0], 64);
    memcpy(&point_b, &padded_data[64], 64);

    // Then add the points.
    Optional<AltBN128::G1Point> result = AltBN128::EcAdd(point_a, point_b);

    if (!result) {
      // The points were invalid. Revert.
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::array<std::uint8_t, 64> return_data;
    static_assert(sizeof(*result) == 64);
    memcpy(&return_data[0], &(*result), 64);
    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult ExecuteEcMul(const EvmCallFrameRequest& request,
                                         ExecutionResourceManager& resource_manager,
                                         const VersionedProtocolParameters& versioned_parameters) {
    // Try and consume a fixed gas fee of 6000.
    if (!resource_manager.ConsumeGas(6000 * versioned_parameters.ecmul_precompile_gas_multiplier)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Pad the input to 96 bytes.
    std::array<std::uint8_t, 96> padded_data = {};
    std::size_t num_bytes_to_copy = std::min<std::size_t>(request.GetCallData().size(), 96);
    PotentiallyZeroMemcpy(&padded_data[0], request.GetCallData().data(), num_bytes_to_copy);

    // Copy straight into the big-endian `AltBN128` point and scalar.
    AltBN128::G1Point point;
    AltBN128::BigEndianInt256 scalar;
    static_assert(sizeof(point) == 64);
    memcpy(&point, &padded_data[0], 64);
    static_assert(sizeof(scalar) == 32);
    memcpy(&scalar, &padded_data[64], 32);

    // Then multiply the point by the scalar.
    Optional<AltBN128::G1Point> result = AltBN128::EcMul(point, scalar);

    if (!result) {
      // The point was invalid. Revert.
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::array<std::uint8_t, 64> return_data;
    static_assert(sizeof(*result) == 64);
    memcpy(&return_data[0], &(*result), 64);
    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult
  ExecuteEcPairing(const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager,
                   const VersionedProtocolParameters& versioned_parameters) {
    // The input must be a multiple of 192.
    static constexpr std::size_t kNumBytesPerElement = 192;
    if (request.GetCallData().size() % 192 != 0) {
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // Calculate how many elements we are pairing.
    std::uint64_t num_elements = request.GetCallData().size() / kNumBytesPerElement;

    // Try and consume the gas for this number of elements.
    std::uint64_t gas_required = 34000 * num_elements + 45000;
    gas_required *= versioned_parameters.ecpairing_precompile_gas_multiplier;
    if (!resource_manager.ConsumeGas(gas_required)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Copy out the G1 and G2 points for the elements.
    std::vector<AltBN128::G1Point> g1_points;
    std::vector<AltBN128::G2Point> g2_points;
    g1_points.reserve(num_elements);
    g2_points.reserve(num_elements);
    for (std::size_t i = 0; i < num_elements; i++) {
      static_assert(sizeof(AltBN128::G1Point) == 64);
      static_assert(sizeof(AltBN128::G2Point) == 128);
      static_assert(sizeof(AltBN128::G1Point) + sizeof(AltBN128::G2Point) == kNumBytesPerElement);
      AltBN128::G1Point g1_point;
      memcpy(&g1_point, &request.GetCallData()[i * kNumBytesPerElement], 64);
      AltBN128::G2Point g2_point;
      memcpy(&g2_point, &request.GetCallData()[i * kNumBytesPerElement + 64], 128);
      g1_points.emplace_back(g1_point);
      g2_points.emplace_back(g2_point);
    }

    // And run the EcPairing.
    Optional<bool> result = AltBN128::EcPairing(g1_points, g2_points);

    if (!result) {
      // The elements were invalid. Revert.
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::array<std::uint8_t, 32> return_data;
    return_data = {};
    return_data[31] = *result ? 1 : 0;
    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult
  ExecutePointEvaluation(const EvmCallFrameRequest& request,
                         ExecutionResourceManager& resource_manager,
                         const VersionedProtocolParameters& versioned_parameters) {
    DEBUG_ASSERT(request.GetAccountUsedForCode() == AddressFromInt(0xa));

    // point evaluation precompile. Defined in
    // https://github.com/ethereum/go-ethereum/blob/4d94bd83b20ce430e435f3107f29632c627cfb26/core/vm/contracts.go#L1200-L1262
    //
    // This costs a static 50000 gas.
    if (!resource_manager.ConsumeGas(50000 *
                                     versioned_parameters.point_eval_precompile_gas_multiplier)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Verify input length == 192
    if (request.GetCallData().size() != 192) {
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    Hash versioned_hash;
    KzgBytes32 z;  // BLS field element
    KzgBytes32 y;  // Claimed evaluation value in a specific point
    KzgBytes48 commitment;
    KzgBytes48 proof;
    memcpy(&versioned_hash, request.GetCallData().data(), 32);
    memcpy(&z, request.GetCallData().data() + 32, 32);
    memcpy(&y, request.GetCallData().data() + 64, 32);
    memcpy(&commitment, request.GetCallData().data() + 96, 48);
    memcpy(&proof, request.GetCallData().data() + 144, 48);

    // Verify commitment matches versioned_hash
    Hash commitment_hash = Kzg4844::KzgToVersionedHash(commitment);
    if (commitment_hash != versioned_hash) {
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // Verify KZG proof
    if (!Kzg4844::VerifyKzgProof(commitment, z, y, proof)) {
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // Return the constant return value
    // https://github.com/ethereum/go-ethereum/blob/4d94bd83b20ce430e435f3107f29632c627cfb26/core/vm/contracts.go#L1253
    static const auto return_data = HexToArray<std::array<std::uint8_t, 64>>(
        "0x000000000000000000000000000000000000000000000000000000000000100073eda753299d7d483339d808"
        "09a1d80553bda402fffe5bfeffffffff00000001");
    return EvmCallFrameResult::SuccessWithData(return_data);
  }

  static EvmCallFrameResult
  ExecuteBlake2f(const EvmCallFrameRequest& request, ExecutionResourceManager& resource_manager,
                 const VersionedProtocolParameters& versioned_parameters) {
    static constexpr std::size_t kBlake2InputLength = 213;
    DEBUG_ASSERT(request.GetAccountUsedForCode() == AddressFromInt(0x9));

    if (request.GetCallData().size() != kBlake2InputLength) {
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    PACKED_STRUCT_START
    struct Blake2Message {
      std::uint32_t rounds;
      std::array<std::uint64_t, 8> h;
      std::array<std::uint64_t, 16> m;
      std::array<std::uint64_t, 2> t;
      std::uint8_t final_block;
    };
    PACKED_STRUCT_END

    // According to geth tests, we shouldn't be modifying the input.
    static_assert(sizeof(Blake2Message) == kBlake2InputLength);
    RELEASE_ASSERT(sizeof(Blake2Message) == request.GetCallData().size());
    Blake2Message msg;
    memcpy(&msg, request.GetCallData().data(), sizeof(Blake2Message));

    static constexpr std::uint8_t kNonFinalBlock{0};
    static constexpr std::uint8_t kFinalBlock{1};
    if (msg.final_block != kNonFinalBlock && msg.final_block != kFinalBlock) {
      return EvmExecutionStatus::PRECOMPILE_REVERTED;
    }

    // blake2 execution precompile. Defined in
    // https://github.com/ethereum/go-ethereum/blob/master/core/vm/contracts.go#L669
    //
    // This will cost a gas fee based on the rounds.
    msg.rounds = SwapEndian<std::uint32_t>(msg.rounds);
    if (!resource_manager.ConsumeGas(msg.rounds *
                                     versioned_parameters.blake2_precompile_gas_multiplier)) {
      return EvmExecutionStatus::OUT_OF_GAS;
    }

    // Run the compression
    BLAKE2::Compress(msg.h, msg.m, msg.t, msg.final_block, msg.rounds);

    // Return the result in a statically allocated buffer (valid until the next call to this on
    // this thread).
    static thread_local std::vector<std::uint8_t> return_data{};
    const std::uint8_t* output = reinterpret_cast<const std::uint8_t*>(msg.h.data());
    return_data.assign(output, output + 64);
    return EvmCallFrameResult::SuccessWithData(return_data);
  }
};

}  // namespace somnia