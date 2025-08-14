#pragma once

#include "somnia/lib/common_basic.h"

namespace somnia {

struct PeerNetworkParameters {
  HELP("The timeout for handshakes to occur on the peer network")
  std::chrono::milliseconds handshake_timeout = std::chrono::seconds(30);

  HELP("The initial backoff period for peer connections")
  std::chrono::milliseconds peer_connection_initial_backoff_period = std::chrono::milliseconds(100);

  HELP("The maximum backoff period for peer connections")
  std::chrono::milliseconds peer_connection_max_backoff_period = std::chrono::minutes(5);
};

}  // namespace somnia