#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"

namespace somnia {

using KzgBytes48 = std::array<uint8_t, 48>;
using KzgBytes32 = std::array<uint8_t, 32>;

class Kzg4844 {
public:
  // This can be called to make sure the library is loaded before the first call to VerifyKzgProof,
  // unless `DisableLibraryPreload` has been called already (which is the case in tests, as this
  // initialisation is very slow).
  static void EnsureLibraryIsLoaded();
  static void DisableLibraryPreload();
  static Hash KzgToVersionedHash(const KzgBytes48& commitment);
  static bool VerifyKzgProof(const KzgBytes48& commitment, const KzgBytes32& z, const KzgBytes32& y,
                             const KzgBytes48& proof);
};

}  // namespace somnia