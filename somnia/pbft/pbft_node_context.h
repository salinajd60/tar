#pragma once
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_parameters.h"
#include "somnia/pbft/pbft_persistent_state.h"

namespace somnia {
namespace pbft {

// A small wrapper object containing various states and parameters of a PBFT node.
struct PbftNodeContext {
  const PbftParameters& parameters;
  const PbftNetworkSetup& network_setup;
  const crypto::PrivateKeys& our_private_keys;
  const EpochData& epoch_data;

  PbftInterface& interface;
  PbftMessageSender& message_sender;
  PbftPersistentState& persistent_state;
  RealClock::time_point current_time;
};

}  // namespace pbft
}  // namespace somnia