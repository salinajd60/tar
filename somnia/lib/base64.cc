#include "somnia/lib/base64.h"
#include <turbob64.h>

namespace somnia {

void EncodeBase64Data(Span<const std::uint8_t> data, std::string& output) {
  output.resize(tb64enclen(data.size()));
#ifdef __AVX2__
  std::size_t num_bytes_encoded =
      tb64v256enc(data.data(), data.size(), reinterpret_cast<std::uint8_t*>(output.data()));
#else
  std::size_t num_bytes_encoded =
      tb64senc(data.data(), data.size(), reinterpret_cast<std::uint8_t*>(output.data()));
#endif
  DEBUG_ASSERT(num_bytes_encoded == output.size());
  ALLOW_UNUSED(num_bytes_encoded);
}

void DecodeBase64Data(Span<const char> data, std::vector<std::uint8_t>& output) {
  output.resize(tb64declen(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
#ifdef __AVX2__
  std::size_t num_bytes_decoded =
      tb64v256dec(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), output.data());
#else
  std::size_t num_bytes_decoded =
      tb64sdec(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), output.data());
#endif
  DEBUG_ASSERT(num_bytes_decoded == output.size());
  ALLOW_UNUSED(num_bytes_decoded);
}

}  // namespace somnia