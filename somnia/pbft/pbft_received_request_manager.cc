#include "somnia/pbft/pbft_received_request_manager.h"

#include "pbft_view_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_timeout_manager.h"

namespace somnia {
namespace pbft {

inline GaugeMetric<std::uint64_t> kPbftNumRequestTimeouts{"pbft_num_request_timeouts"};

PbftReceivedRequestManager::PbftReceivedRequestManager(const PbftParameters& parameters,
                                                       const PbftNetworkSetup& network_setup,
                                                       PbftInterface& interface,
                                                       PbftMessageSender& message_sender,
                                                       const Address& our_address,
                                                       const EpochData& epoch_data)
: parameters{parameters}
, network_setup{network_setup}
, interface{interface}
, message_sender{message_sender}
, our_address{our_address}
, epoch_data{epoch_data} {}

void PbftReceivedRequestManager::Initialise(
    struct PbftRoundManager& in_round_manager, struct PbftViewManager& in_view_manager,
    struct PbftCommittedRequestBatchManager& in_committed_request_batch_manager,
    struct PbftTimeoutManager& in_timeout_manager) {
  DEBUG_ASSERT(!is_initialised);
  is_initialised = true;
  round_manager = &in_round_manager;
  view_manager = &in_view_manager;
  committed_request_batch_manager = &in_committed_request_batch_manager;
  timeout_manager = &in_timeout_manager;
}

void PbftReceivedRequestManager::ReceivedRequest(const RequestPayload& request_payload) {
  if (request_payload.payload_hash != request_payload.CalculatePayloadHash()) {
    // The data hash does not match the data.
    return;
  }

  // Try and add this request as a request timeout.
  TryAddRequestTimeout(request_payload);

  // Add this request to the proposal pool.
  interface.AddRequestToProposalPool(request_payload);
}

void PbftReceivedRequestManager::RequestBatchCommitted(const RequestBatch& request_batch) {
  // This request has been committed. Remove all of its requests from our request timeouts.
  for (const auto& payload : request_batch.request_payloads) {
    request_timeouts.erase(payload.payload_hash);
  }
}

void PbftReceivedRequestManager::OnViewChanged() {
  // The view has changed. Remove all of our request timeouts. Sending nodes will rebroadcast their
  // request if the new leader does not propose their request.
  request_timeouts.clear();
}

void PbftReceivedRequestManager::Tick(RealClock::time_point now) {
  // The Received Request Manager must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  current_time = now;

  ProcessRequestTimeouts();

  kPbftNumRequestTimeouts.Set(request_timeouts.size());
}

void PbftReceivedRequestManager::ProcessRequestTimeouts() {
  if (!committed_request_batch_manager->InterfaceHasExecutedMostRecentlyCommittedRequestBatch()) {
    // We are not up to date with the most recent committed request, so should not process any
    // request timeouts.
    return;
  }

  // Remove any timeouts for requests that are no longer executable.
  {
    UnorderedSet<HashableHash> requests_to_remove;
    for (const auto& [payload_hash, request] : request_timeouts) {
      if (interface.GetRequestExecutionStatus(request.request) !=
          PbftExecutionStatus::CAN_BE_EXECUTED) {
        // This request cannot currently be executed. Remove it.
        requests_to_remove.emplace(payload_hash);
      }
    }
    for (const auto& payload_hash : requests_to_remove) {
      request_timeouts.erase(payload_hash.value);
    }
  }

  if (view_manager->ViewHasTimedOut(view_manager->GetCurrentViewNumber())) {
    // The current view has already timed out, so no need to check for expired requests.
    return;
  }

  // Find any request timeouts that have expired.
  UnorderedSet<HashableHash> requests_to_remove;
  for (const auto& [payload_hash, request] : request_timeouts) {
    if (current_time < request.expiry_time) {
      // The request has not expired yet.
      continue;
    }

    // This request timeout has expired. This means that for some time the request has been
    // executable, and we are guaranteed to have sent this request to the leader ourselves (as all
    // requests in `request_timeouts` are for the current view).
    //
    // Verify if the request is actually valid.
    if (!interface.ValidateRequest(network_setup.network_descriptor, request.request)) {
      // This request is not valid, so it is correct the leader has not proposed it. Remove the
      // request and continue.
      //
      // We delay the validation until this point so we don't pay the validation cost for each
      // received request.
      requests_to_remove.insert(request.request.payload_hash);
      continue;
    }

    // We can now assume the leader is faulty.
    spdlog::info(
        "Replica {} has timed out received request {} in view {}.", AddressToHexString(our_address),
        HashToShortHexString(request.request.payload_hash), view_manager->GetCurrentViewNumber());
    view_manager->RequestTimeoutHasExpired();
    break;
  }
  for (const auto& payload_hash : requests_to_remove) {
    request_timeouts.erase(payload_hash.value);
  }
}

void PbftReceivedRequestManager::TryAddRequestTimeout(const RequestPayload& request_payload) {
  DEBUG_ASSERT(request_payload.payload_hash == request_payload.CalculatePayloadHash());

  if (our_address == epoch_data.ConsensusLeaderForView(view_manager->GetCurrentViewNumber())) {
    // We are the leader of the current view, so should not set a request timeout during this view.
    return;
  }

  if (request_timeouts.count(request_payload.payload_hash)) {
    // We already have a request timeout for this request.
    return;
  }

  // Add this request as a new request timeout.
  RequestTimeout request_timeout;
  request_timeout.request = request_payload;
  request_timeout.expiry_time = current_time + timeout_manager->CurrentReceivedRequestTimeout();
  request_timeouts.emplace(request_payload.payload_hash, std::move(request_timeout));

  // And forward the request to the leader of the current view - in case they haven't already
  // received it.
  message_sender.SendMessageToPeer(
      epoch_data.ConsensusLeaderForView(view_manager->GetCurrentViewNumber()),
      RequestMessage{network_setup.network_descriptor, request_payload});
}

}  // namespace pbft
}  // namespace somnia