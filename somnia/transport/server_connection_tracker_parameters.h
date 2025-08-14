#pragma once

#include "somnia/lib/common.h"

namespace somnia {

struct ServerConnectionTrackerParameters {
  HELP("The maximum number of connections to the server")
  std::int64_t max_connections = 32 * 1024;

  HELP("The maximum socket memory used by the server")
  std::int64_t max_bytes_across_all_connections = 1ull * 1024 * 1024 * 1024;

  HELP("Name of the tracked server")
  std::string tracker_name;

  static ServerConnectionTrackerParameters
  WithNameAndLimits(const std::string& name, std::int64_t max_connections,
                    std::int64_t max_bytes_across_all_connections) {
    ServerConnectionTrackerParameters parameters;

    parameters.max_connections = max_connections;
    parameters.max_bytes_across_all_connections = max_bytes_across_all_connections;
    parameters.tracker_name = name;

    return parameters;
  }
};

}  // namespace somnia