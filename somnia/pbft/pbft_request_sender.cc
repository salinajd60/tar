#include "somnia/pbft/pbft_request_sender.h"

#include "pbft_view_manager.h"

namespace somnia {
namespace pbft {

PbftRequestSender::PbftRequestSender(PbftNodeContext& context)
: parameters{context.parameters}
, network_setup{context.network_setup}
, our_private_keys{context.our_private_keys}
, epoch_data{context.epoch_data}
, interface{context.interface}
, message_sender{context.message_sender} {}

void PbftRequestSender::Initialise(PbftViewManager& in_view_manager) {
  RELEASE_ASSERT(!is_initialised);
  is_initialised = true;
  view_manager = &in_view_manager;
}

void PbftRequestSender::SendRequest(const RequestPayload& request) {
  // The Request Sender must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  // We should only send valid requests.
  DEBUG_ASSERT(interface.ValidateRequest(network_setup.network_descriptor, request));

  if (interface.GetRequestExecutionStatus(request) == PbftExecutionStatus::CAN_NEVER_BE_EXECUTED) {
    // This request can never be executed.
    spdlog::warn("Replica {} attempting to send request {} which can never be executed.",
                 AddressToHexString(our_private_keys.GetAddress()),
                 HashToShortHexString(request.CalculatePayloadHash()));
    return;
  }

  spdlog::debug("Replica {} sending request {}", AddressToHexString(our_private_keys.GetAddress()),
                HashToShortHexString(request.CalculatePayloadHash()));

  // Add this into our pending sent requests, which will get sent during the next tick.
  PendingSentRequest pending_sent_request;
  pending_sent_request.request = request;
  pending_sent_request.has_been_sent_to_leader = false;
  // And set a timeout for rebroadcast if needed.
  pending_sent_request.broadcast_timeout =
      parameters.local_parameters.sent_request_initial_broadcast_timeout;
  pending_sent_request.broadcast_time = current_time + pending_sent_request.broadcast_timeout;
  pending_sent_requests[request.CalculatePayloadHash()] = pending_sent_request;
}

void PbftRequestSender::RequestBatchCommitted(const RequestBatch& request_batch) {
  // This request has been committed. Remove all of its requests from our sent requests.
  for (const auto& payload : request_batch.request_payloads) {
    pending_sent_requests.erase(payload.payload_hash);
  }
}

void PbftRequestSender::Tick(RealClock::time_point now) {
  // The Request Sender must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  // Update the current time.
  current_time = now;

  // See if we should send any of our current requests.
  std::vector<Hash> requests_to_remove;
  for (auto& [payload_hash, pending_request] : pending_sent_requests) {
    PbftExecutionStatus execution_status =
        interface.GetRequestExecutionStatus(pending_request.request);

    if (execution_status == PbftExecutionStatus::CAN_NEVER_BE_EXECUTED) {
      // This request can never be executed. Stop trying to rebroadcast it.
      requests_to_remove.emplace_back(pending_request.request.payload_hash);
      continue;
    }

    if (execution_status != PbftExecutionStatus::CAN_BE_EXECUTED) {
      // We cannot currently execute this request, so we should not send or broadcast it yet.
      continue;
    }

    TryBroadcastRequestMessage(pending_request);
  }

  for (const Hash& hash : requests_to_remove) {
    pending_sent_requests.erase(hash);
  }
}

void PbftRequestSender::TryBroadcastRequestMessage(PendingSentRequest& pending_request) {
  if (pending_request.has_been_sent_to_leader && current_time < pending_request.broadcast_time) {
    // No need to send or broadcast yet.
    return;
  }

  if (!pending_request.has_been_sent_to_leader) {
    // We have not sent this request to the current leader yet. Send it.
    RequestMessage request_message;
    request_message.network_descriptor = network_setup.network_descriptor;
    request_message.request = pending_request.request;
    const Address& current_leader =
        epoch_data.ConsensusLeaderForView(view_manager->GetCurrentViewNumber());
    message_sender.SendMessageToPeer(current_leader, request_message);
    pending_request.has_been_sent_to_leader = true;
    return;
  }

  // We have already sent this request to the leader, and it has still not been committed, so we
  // should broadcast it to all replicas.
  spdlog::info("Replica {} broadcasting request payload {}",
               AddressToHexString(our_private_keys.GetAddress()),
               HashToShortHexString(pending_request.request.payload_hash));

  RequestMessage request_message;
  request_message.network_descriptor = network_setup.network_descriptor;
  request_message.request = pending_request.request;
  message_sender.SendMessageToAllPeers(request_message);

  // And reset the timer for rebroadcast.
  pending_request.broadcast_timeout *= 2;
  pending_request.broadcast_timeout =
      std::min<RealClock::duration>(pending_request.broadcast_timeout,
                                    parameters.local_parameters.sent_request_max_broadcast_timeout);
  pending_request.broadcast_time = current_time + pending_request.broadcast_timeout;
}

}  // namespace pbft
}  // namespace somnia