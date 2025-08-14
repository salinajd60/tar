#pragma once

#include "somnia/lib/common.h"

namespace somnia::api {

// This is implemented by the API server actor, which will forward the methods to the appropriate
// actors.
struct APIHostInterface {
  virtual ~APIHostInterface() = default;

  // These must be fully thread safe.
  virtual bool NodeIsReady() = 0;

  // These do not need to be thread safe.
  virtual void ConnectToPeer(const Address& address, const std::string& hostname,
                             std::uint16_t protocol_port, std::uint16_t data_port) = 0;
};

}  // namespace somnia::api