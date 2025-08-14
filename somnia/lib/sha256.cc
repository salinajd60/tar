#include "somnia/lib/sha256.h"
#include <openssl/sha.h>

namespace somnia {

Hash Sha256::HashData(Span<const std::uint8_t> data) {
  static_assert(sizeof(Hash) == SHA256_DIGEST_LENGTH);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  SHA256_CTX sha256;
  SHA256_Init(&sha256);
  SHA256_Update(&sha256, data.data(), data.size());
  Hash output;
  SHA256_Final(output.data(), &sha256);
#pragma clang diagnostic pop
  return output;
};

}  // namespace somnia