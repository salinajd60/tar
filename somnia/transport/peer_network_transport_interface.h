#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common.h"

namespace somnia {

struct PeerNetworkTransportInterface {
  virtual ~PeerNetworkTransportInterface() = default;

  // This can be called from any thread. FlushMessages must be called at some point after sending
  // this message.
  virtual void TrySendToPeer(const Address& peer, std::vector<std::uint8_t> message) = 0;
  // This can be called from any thread.
  virtual void FlushMessages() = 0;
  // This can be called from any thread.
  virtual UnorderedSet<HashableAddress> GetConnectedPeers() = 0;
  // This can be called from any thread.
  virtual std::uint64_t GetApproximateBytesUsedByNetwork() const = 0;
};

}  // namespace somnia