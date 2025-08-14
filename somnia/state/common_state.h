#pragma once

#include "somnia/crypto/bls.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/ice_group.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia {

// This is a fixed key which is always the same value.
struct SingletonKey {
  SingletonKey() = default;

  bool operator==(const SingletonKey& other) const {
    RELEASE_ASSERT(other.fixed == 0);
    return true;
  }

  auto CollectProperties() const {
    return smash::Properties(fixed);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "SingletonKey({})", fixed);
  }

private:
  std::uint8_t fixed = 0;
};

}  // namespace somnia