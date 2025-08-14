#include "somnia/lib/bignum.h"
#include "somnia/lib/common_basic.h"
#include <openssl/bn.h>

namespace somnia {

struct BigNumDeleter {
  void operator()(BIGNUM* bn) const {
    BN_free(bn);
  }
};

using UniqueBigNum = std::unique_ptr<BIGNUM, BigNumDeleter>;

struct BigNumCtxDeleter {
  void operator()(BN_CTX* ctx) const {
    BN_CTX_free(ctx);
  }
};

using UniqueBigNumCtx = std::unique_ptr<BN_CTX, BigNumCtxDeleter>;

void BigNum::ModExp(ByteSpanConst base, ByteSpanConst exp, ByteSpanConst mod,
                    std::vector<std::uint8_t>& result) {
  UniqueBigNum bn_base{BN_bin2bn(base.data(), base.size(), nullptr)};
  UniqueBigNum bn_exp{BN_bin2bn(exp.data(), exp.size(), nullptr)};
  UniqueBigNum bn_mod{BN_bin2bn(mod.data(), mod.size(), nullptr)};
  UniqueBigNum bn_result{BN_new()};
  UniqueBigNumCtx ctx(BN_CTX_new());

  if (BN_is_zero(bn_mod.get())) {
    // If the mod is zero, return an empty result.
    result.clear();
    return;
  }

  int success = BN_mod_exp(bn_result.get(), bn_base.get(), bn_exp.get(), bn_mod.get(), ctx.get());
  RELEASE_ASSERT(success == 1);

  int result_size = BN_num_bytes(bn_result.get());
  result.resize(result_size);
  BN_bn2bin(bn_result.get(), result.data());
}

bool BigNum::IsZero(ByteSpanConst value) {
  UniqueBigNum bn{BN_bin2bn(value.data(), value.size(), nullptr)};
  return BN_is_zero(bn.get());
}

std::size_t BigNum::BitLength(ByteSpanConst value) {
  if (value.empty()) {
    return 0;
  }

  UniqueBigNum bn{BN_bin2bn(value.data(), value.size(), nullptr)};
  return BN_num_bits(bn.get());
}

}  // namespace somnia