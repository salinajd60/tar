#include "ripemd160.h"
#include <openssl/ripemd.h>

namespace somnia {
RIPEMD160::Hash RIPEMD160::HashData(Span<const std::uint8_t> data) {
  static_assert(sizeof(Hash) == RIPEMD160_DIGEST_LENGTH);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  RIPEMD160_CTX ripemd160;
  RIPEMD160_Init(&ripemd160);
  RIPEMD160_Update(&ripemd160, data.data(), data.size());
  Hash output;
  RIPEMD160_Final(output.data(), &ripemd160);
#pragma clang diagnostic pop
  return output;
}
}  // namespace somnia