#pragma once

#include "somnia/lib/address.h"
#include "somnia/smash/smash.h"

namespace somnia {

using DataChainBlockNumber = std::uint64_t;

struct DataChainId {
  Address data_chain_owner = {};
  EpochNumber data_chain_epoch_number = 0;

  auto CollectFixedProperties() const {
    return smash::FixedProperties(data_chain_owner, data_chain_epoch_number);
  }

  bool operator==(const DataChainId& other) const {
    return data_chain_owner == other.data_chain_owner &&
        data_chain_epoch_number == other.data_chain_epoch_number;
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "DataChain(owner: {}, epoch: {})", data_chain_owner,
                          data_chain_epoch_number);
  }
};

}  // namespace somnia

template <>
struct std::hash<somnia::DataChainId> {
  std::size_t operator()(const somnia::DataChainId& value) const {
    std::size_t seed = 0;
    somnia::HashCombine(seed, somnia::HashableAddress{value.data_chain_owner});
    somnia::HashCombine(seed, value.data_chain_epoch_number);
    return seed;
  }
};