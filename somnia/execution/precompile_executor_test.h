#pragma once

#include "somnia/execution/precompile_executor.h"
#include "somnia/lib/common_basic.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

namespace somnia {

struct PrecompileExecutorTest : public testing::Test {
  VersionedProtocolParameters versioned_parameters;
  // Start with a large gas value, but not `kMaxPossibleGas` as some pre-compiles clamp gas to this
  // amount to avoid overflow.
  ExecutionResourceManager resource_manager{1000000000, {}};

  EvmCallFrameRequest CreateRequest(Address address, ByteSpanConst data) {
    ByteSpanConst stored_data = storage.emplace_back(data.begin(), data.end());
    return EvmCallFrameRequest::CallRequest(ZeroAddress(), ZeroAddress(), address, stored_data, 0,
                                            false);
  }

  EvmCallFrameResult ExecutePrecompile(Address address, ByteSpanConst data) {
    EvmCallFrameRequest request = CreateRequest(address, data);
    return PrecompileExecutor::ExecutePrecompile(request, resource_manager, versioned_parameters);
  }

  ByteSpanConst ModExpInputAsBytes(std::uint64_t base_len, std::uint64_t exp_len,
                                   std::uint64_t mod_len, uint256 base, uint256 exp, uint256 mod) {
    Hash base_len_hash = HashFromInt(base_len);
    Hash exp_len_hash = HashFromInt(exp_len);
    Hash mod_len_hash = HashFromInt(mod_len);

    Hash base_hash = HashFromInt(base);
    Hash exp_hash = HashFromInt(exp);
    Hash mod_hash = HashFromInt(mod);

    auto hash_to_bytes = [](const Hash& hash, std::uint64_t len) {
      std::vector<std::uint8_t> output(len, 0);

      // Copy hash bytes to output in reverse order
      for (std::int64_t i = static_cast<std::int64_t>(hash.size()) - 1,
                        j = static_cast<std::int64_t>(len) - 1;
           i >= 0 && j >= 0; i--, j--) {
        output[j] = hash[i];
      }

      return output;
    };

    std::vector<std::uint8_t> base_bytes = hash_to_bytes(base_hash, base_len);
    std::vector<std::uint8_t> exp_bytes = hash_to_bytes(exp_hash, exp_len);
    std::vector<std::uint8_t> mod_bytes = hash_to_bytes(mod_hash, mod_len);

    static thread_local std::vector<std::uint8_t> input;
    input.clear();

    // Build input in format: base_len|exp_len|mod_len|base|exp|mod
    for (ByteSpanConst value :
         {ByteSpanConst(base_len_hash), ByteSpanConst(exp_len_hash), ByteSpanConst(mod_len_hash),
          ByteSpanConst(base_bytes), ByteSpanConst(exp_bytes), ByteSpanConst(mod_bytes)}) {
      input.insert(input.end(), value.begin(), value.end());
    }

    return ByteSpanConst(input.data(), input.size());
  }

private:
  std::vector<std::vector<std::uint8_t>> storage;
};

}  // namespace somnia