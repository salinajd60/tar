#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_round.h"
#include "somnia/protocol/protocol_outgoing_router.h"

namespace somnia {
namespace pbft {

// This class keeps track of requests that this node has sent, and will re-broadcast sent requests
// to the entire network if they have not been executed within some timeout.
struct PbftRequestSender {
  PbftRequestSender(PbftNodeContext& context);
  void Initialise(struct PbftViewManager& in_view_manager);

  virtual ~PbftRequestSender() = default;
  NON_COPYABLE_OR_MOVABLE(PbftRequestSender)

  void SendRequest(const RequestPayload& request);
  void RequestBatchCommitted(const RequestBatch& request);
  void Tick(RealClock::time_point now);

protected:
  // This is a request which this node has submitted to the network. It tracks a timer in which
  // it will re-try the request.
  struct PendingSentRequest {
    RequestPayload request;
    bool has_been_sent_to_leader = false;
    RealClock::time_point broadcast_time;
    RealClock::duration broadcast_timeout;
  };

  virtual void TryBroadcastRequestMessage(PendingSentRequest& request);

  PbftParameters parameters;
  PbftNetworkSetup network_setup;
  crypto::PrivateKeys our_private_keys;
  EpochData epoch_data;
  PbftInterface& interface;
  PbftMessageSender& message_sender;
  struct PbftViewManager* view_manager = nullptr;
  RealClock::time_point current_time{};
  OrderedMap<Hash, PendingSentRequest> pending_sent_requests;
  bool is_initialised = false;
};

}  // namespace pbft
}  // namespace somnia