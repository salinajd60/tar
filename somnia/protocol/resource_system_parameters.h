#pragma once

#include "somnia/lib/common.h"

namespace somnia {

struct ResourceSystemParameters {
  HELP("The name of the resource system, for debug purposes")
  std::string name = "resource_system";

  HELP("The number of peers to ask for data using the resource system")
  std::uint64_t num_peers_to_ask = 4;

  HELP("The number of peers to download the data from using the resource system")
  std::uint64_t num_peers_to_request = 1;

  HELP("The initial timeout of a resource request")
  RealClock::duration initial_request_timeout = std::chrono::seconds(4);

  HELP("The maximum timeout of a resource request")
  RealClock::duration max_request_timeout = std::chrono::minutes(4);

  HELP("The number of requests the resource system can make per second on average")
  std::uint64_t num_requests_per_second = 500;

  static ResourceSystemParameters LowTimeoutParameters() {
    ResourceSystemParameters parameters;
    parameters.initial_request_timeout = std::chrono::seconds(1);
    parameters.max_request_timeout = std::chrono::seconds(4);
    return parameters;
  }
};

}  // namespace somnia