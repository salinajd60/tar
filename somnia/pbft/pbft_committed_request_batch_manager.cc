#include "somnia/pbft/pbft_committed_request_batch_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_request_sender.h"
#include "somnia/pbft/pbft_timeout_manager.h"

namespace somnia {
namespace pbft {

inline GaugeMetric<std::uint64_t> kPbftCommittedInterfaceDistance{
    "pbft_committed_interface_distance"};

PbftCommittedRequestBatchManager::PbftCommittedRequestBatchManager(
    const PbftParameters& parameters, const PbftNetworkSetup& in_network_setup,
    const Address& our_address, PbftInterface& interface, PbftMessageSender& message_sender,
    const EpochData& epoch_data, PbftReceivedRequestManager& received_request_manager,
    RealClock::time_point now)
: parameters{parameters}
, network_setup{in_network_setup}
, our_address{our_address}
, interface{interface}
, message_sender{message_sender}
, received_request_manager{received_request_manager}
, epoch_data{epoch_data}
, fetch_missing_requests_resource_system{
      parameters.local_parameters.fetch_missing_requests_resource_system_parameters, our_address,
      now, *this} {
  // Register the resource system request handler.
  fetch_missing_requests_resource_system.RegisterRequestHandler(
      [this](const FetchMissingRequestsRequest& request) -> bool {
        for (SequenceNumber sequence_number = request.from; sequence_number <= request.to;
             sequence_number++) {
          if (!committed_request_batches.count(sequence_number)) {
            // We do not have this request batch.
            return false;
          }
        }

        // We have all of the request batches.
        return true;
      },
      [this](const FetchMissingRequestsRequest& request) -> Optional<FetchMissingRequestsResponse> {
        FetchMissingRequestsResponse response;
        for (SequenceNumber sequence_number = request.from; sequence_number <= request.to;
             sequence_number++) {
          if (!committed_request_batches.count(sequence_number)) {
            // We do not have this request batch.
            return std::nullopt;
          } else {
            response.request_batches.emplace_back(
                committed_request_batches.at(sequence_number).request_batch);
          }
        }
        return response;
      });
}

void PbftCommittedRequestBatchManager::Initialise(struct PbftRequestSender& in_request_sender,
                                                  struct PbftTimeoutManager& in_timeout_manager) {
  DEBUG_ASSERT(!is_initialised);
  is_initialised = true;
  request_sender = &in_request_sender;
  timeout_manager = &in_timeout_manager;
}

void PbftCommittedRequestBatchManager::RequestBatchCommitted(
    const RequestBatch& request_batch, const Hash& cumulative_request_batch_hash) {
  if (has_applied_finalised_network_receipt) {
    // We have already finalised the network. Ignore.
    return;
  }

  // Add this request batch to our committed request batches.
  RELEASE_ASSERT(request_batch.sequence_number == next_sequence_number_to_be_committed);
  RELEASE_ASSERT(!committed_request_batches.count(request_batch.sequence_number));
  committed_request_batches.emplace(
      request_batch.sequence_number,
      CommittedRequestBatch{request_batch, cumulative_request_batch_hash});

  // And update our cumulative request hash.
  RELEASE_ASSERT(cumulative_request_batch_hash ==
                 UpdateCumulativeRequestBatchHash(current_cumulative_request_batch_hash,
                                                  request_batch.request_batch_hash));
  current_cumulative_request_batch_hash = cumulative_request_batch_hash;
  next_sequence_number_to_be_committed = request_batch.sequence_number + 1;

  // And try and send this to the interface.
  TrySendRequestBatchesToInterface();
}

void PbftCommittedRequestBatchManager::SkipToRequestBatch(
    SequenceNumber sequence_number, const Hash& cumulative_request_batch_hash) {
  if (has_applied_finalised_network_receipt) {
    // We have already finalised the network. Ignore.
    return;
  }

  RELEASE_ASSERT(sequence_number >= next_sequence_number_to_be_committed);

  // We are skipping some request batches, fetch the missing request batches using the resource
  // system.
  InFlightFetch fetch;
  fetch.from_sequence_number = next_sequence_number_to_be_committed;
  fetch.to_sequence_number = sequence_number;
  fetch.from_cumulative_request_batch_hash = current_cumulative_request_batch_hash;
  fetch.to_cumulative_request_batch_hash = cumulative_request_batch_hash;
  RELEASE_ASSERT(!in_flight_fetches.count(fetch.from_sequence_number));
  in_flight_fetches.emplace(fetch.from_sequence_number, fetch);

  // And run the fetch.
  FetchMissingRequestsRequest fetch_request;
  fetch_request.from = next_sequence_number_to_be_committed;
  fetch_request.to = sequence_number;
  fetch_missing_requests_resource_system.RequestObject(
      epoch_data, fetch_request,
      [this, from_sequence_number = next_sequence_number_to_be_committed](
          FetchMissingRequestsResponse response) -> bool {
        if (has_applied_finalised_network_receipt) {
          // We have already finalised the network. Ignore.
          return true;
        }

        // A node has responded with the missing request batches. Verify the response.
        RELEASE_ASSERT(in_flight_fetches.count(from_sequence_number));
        const InFlightFetch& fetch = in_flight_fetches.at(from_sequence_number);

        if (response.request_batches.size() !=
            1 + fetch.to_sequence_number - fetch.from_sequence_number) {
          return false;
        }

        if (response.request_batches.front().sequence_number != fetch.from_sequence_number) {
          return false;
        }

        if (response.request_batches.back().sequence_number != fetch.to_sequence_number) {
          return false;
        }

        for (const auto& request_batch : response.request_batches) {
          if (!request_batch.VerifyHashes()) {
            return false;
          }
        }

        // Check the returned responses take us from the from_cumulative_request_batch_hash to
        // to_cumulative_request_batch_hash.
        std::vector<Hash> cumulative_request_batch_hashes_per_request_batch;
        cumulative_request_batch_hashes_per_request_batch.emplace_back(
            fetch.from_cumulative_request_batch_hash);
        for (const RequestBatch& request_batch : response.request_batches) {
          cumulative_request_batch_hashes_per_request_batch.emplace_back(
              UpdateCumulativeRequestBatchHash(
                  cumulative_request_batch_hashes_per_request_batch.back(),
                  request_batch.request_batch_hash));
        }
        if (cumulative_request_batch_hashes_per_request_batch.back() !=
            fetch.to_cumulative_request_batch_hash) {
          // At least one of the request batches is incorrect.
          return false;
        }

        // These are the correct request batches. Add them locally.
        RELEASE_ASSERT(cumulative_request_batch_hashes_per_request_batch.size() ==
                       response.request_batches.size() + 1);
        for (std::size_t i = 0; i < response.request_batches.size(); i++) {
          committed_request_batches.emplace(
              response.request_batches[i].sequence_number,
              CommittedRequestBatch{response.request_batches[i],
                                    cumulative_request_batch_hashes_per_request_batch[i + 1]});
        }

        // And close the in flight request.
        in_flight_fetches.erase(from_sequence_number);

        // And try and send more request batches to the interface.
        TrySendRequestBatchesToInterface();
        return true;
      });

  // Then skip to this sequence number.
  next_sequence_number_to_be_committed = sequence_number + 1;
  current_cumulative_request_batch_hash = cumulative_request_batch_hash;
}

void PbftCommittedRequestBatchManager::ReceivedFinalCheckpointCertificate(
    const CheckpointQuorumCertificate& checkpoint_quorum_certificate) {
  RELEASE_ASSERT(checkpoint_quorum_certificate.sequence_number + 1 ==
                 network_setup.total_num_request_batches);
  spdlog::debug("PbftCommittedRequestBatchManager received final checkpoint certificate.");
  final_checkpoint_certificate = checkpoint_quorum_certificate;
}

bool PbftCommittedRequestBatchManager::InterfaceHasExecutedMostRecentlyCommittedRequestBatch()
    const {
  return next_sequence_number_to_send_to_interface == next_sequence_number_to_be_committed;
}

void PbftCommittedRequestBatchManager::ApplyFinalisedNetworkReceipt(
    const FinalisedNetworkReceipt& network_receipt) {
  // Apply all of the included request batches locally.
  Hash cumulative_request_batch_hash = ZeroHash();
  RELEASE_ASSERT(network_receipt.all_request_batches.size() ==
                 network_setup.total_num_request_batches);
  for (SequenceNumber sequence_number = 0;
       sequence_number < network_setup.total_num_request_batches; sequence_number++) {
    const auto& request_batch = network_receipt.all_request_batches[sequence_number];

    // Update the cumulative request batch hash.
    cumulative_request_batch_hash = UpdateCumulativeRequestBatchHash(
        cumulative_request_batch_hash, request_batch.request_batch_hash);

    // This must match our locally committed request batches, as the caller has verified this
    // network receipt. It is fatal if this is not the case.
    if (committed_request_batches.count(sequence_number)) {
      Hash expected_hash =
          committed_request_batches.at(sequence_number).cumulative_request_batch_hash;
      if (expected_hash != cumulative_request_batch_hash) {
        spdlog::fatal(
            "Unexpected cumulative request batch hash at sequence number {} when applying "
            "finalised network receipt for network {}. This is fatal. Request batch {} vs {}.",
            sequence_number, network_setup.network_descriptor.pbft_network_id, request_batch,
            committed_request_batches.at(sequence_number).request_batch);
      }
    }

    // Add the committed request batch.
    committed_request_batches[sequence_number] =
        CommittedRequestBatch{request_batch, cumulative_request_batch_hash};
  }

  // And add the final checkpoint certificate locally so that we can generate the finalised receipt
  // ourselves.
  ReceivedFinalCheckpointCertificate(network_receipt.final_checkpoint_certificate);

  // We must end up at the checkpointed cumulative request hash (this has been verified by the
  // caller).
  RELEASE_ASSERT(cumulative_request_batch_hash ==
                 network_receipt.final_checkpoint_certificate.cumulative_request_batch_hash);

  // This has now "committed" all request batches.
  next_sequence_number_to_be_committed = network_setup.total_num_request_batches;
  current_cumulative_request_batch_hash = cumulative_request_batch_hash;

  // Mark a flag which ignores all future calls to the committed request batch manager, as we have
  // finished the network out of band.
  has_applied_finalised_network_receipt = true;

  // Send them all to the interface. This will only send the request batches that we locally have
  // the sequence commitment for.
  TrySendRequestBatchesToInterface();
}

bool PbftCommittedRequestBatchManager::HasAppliedFinalisedNetworkReceipt() const {
  return has_applied_finalised_network_receipt;
}

bool PbftCommittedRequestBatchManager::HasFinishedNetworkInInterface() const {
  return has_finished_network_in_interface;
}

void PbftCommittedRequestBatchManager::Tick(RealClock::time_point now) {
  // The Committed Request Manager must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  // Tick the resource system.
  fetch_missing_requests_resource_system.Tick(now);

  // And try and send any pending request batches to the interface.
  TrySendRequestBatchesToInterface();

  RELEASE_ASSERT(next_sequence_number_to_be_committed >= next_sequence_number_to_send_to_interface);
  kPbftCommittedInterfaceDistance.Set(next_sequence_number_to_be_committed -
                                      next_sequence_number_to_send_to_interface);
}

void PbftCommittedRequestBatchManager::ReceivedResourceSystemMessage(
    FetchMissingRequestsResourceSystemMessage message) {
  fetch_missing_requests_resource_system.OnReceivedMessage(std::move(message.message));
}

void PbftCommittedRequestBatchManager::TrySendRequestBatchesToInterface() {
  while (committed_request_batches.count(next_sequence_number_to_send_to_interface)) {
    // We have the next request batch.
    const RequestBatch& request_batch =
        committed_request_batches.at(next_sequence_number_to_send_to_interface).request_batch;

    if (request_batch.sequence_number %
            parameters.local_parameters.sequence_commitment_check_interval ==
        0) {
      // Get the local sequence commitment for this request batch.
      Optional<Hash> sequence_commitment = interface.GetSequenceCommitment(
          network_setup.network_descriptor, request_batch.sequence_number);
      if (!sequence_commitment) {
        // We cannot locally commit this sequence number as we don't have the local sequence
        // commitment yet.
        break;
      }

      if (request_batch.sequence_commitment != *sequence_commitment) {
        spdlog::critical(
            "Node {} had a different local sequence commitment for network {} seq {}. Locally "
            "had {} but {} was committed. This is a fatal unexpected state divergence.",
            our_address, network_setup.network_descriptor.pbft_network_id,
            request_batch.sequence_number, *sequence_commitment, request_batch.sequence_commitment);

        if (parameters.local_parameters.should_continue_on_divergence) {
          // Return from this function despite having a different local sequence commitment.
          return;
        }

        if (parameters.local_parameters.should_sleep_pbft_thread_on_divergence) {
          // Sleep the PBFT thread indefinitely. This lets us query the node API or attach a
          // debugger to the running node process to troubleshoot the divergence.
          spdlog::warn("Sleeping the PBFT thread indefinitely.");
          while (true) {
            std::this_thread::sleep_for(std::chrono::hours(1));
          }
        }

        // Exit with an error code but no stack trace, as we have logged the critical above.
        std::exit(1);
      }
    }

    if (!request_batch.request_payloads.empty()) {
      spdlog::debug("Replica {} committing request batch {} with sequence number {}",
                    AddressToHexString(our_address),
                    HashToShortHexString(request_batch.request_batch_hash),
                    request_batch.sequence_number);
    }

    // Send it to the interface.
    interface.RequestBatchCommitted(request_batch);

    // Every request in this request batch must now never be executable. This is a requirement of
    // the implementation of `GetRequestExecutionStatus`.
    for (const auto& payload : request_batch.request_payloads) {
      RELEASE_ASSERT(interface.GetRequestExecutionStatus(payload) ==
                     PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
    }

    // And notify the managers.
    request_sender->RequestBatchCommitted(request_batch);
    received_request_manager.RequestBatchCommitted(request_batch);

    // And move to the next request batch.
    next_sequence_number_to_send_to_interface++;
  }

  if (!has_finished_network_in_interface &&
      next_sequence_number_to_send_to_interface == network_setup.total_num_request_batches &&
      final_checkpoint_certificate) {
    // We have now finished the network, and have a certificate which proves all committed request
    // batches. Collect the finalised network receipt.
    FinalisedNetworkReceipt finalised_network_receipt;
    finalised_network_receipt.final_checkpoint_certificate = *final_checkpoint_certificate;

    // Collect all of the request batches. We must now have these locally as we have committed all
    // of them to the interface.
    for (SequenceNumber sequence_number = 0;
         sequence_number < network_setup.total_num_request_batches; sequence_number++) {
      const RequestBatch& request_batch =
          committed_request_batches.at(sequence_number).request_batch;
      finalised_network_receipt.all_request_batches.emplace_back(request_batch);
    }
    interface.NetworkFinished(finalised_network_receipt);
    timeout_manager->OnNetworkFinished();

    has_finished_network_in_interface = true;
  }
}

void PbftCommittedRequestBatchManager::SendMessageToPeer(
    const Address& peer, ResourceSystemBase::ResourceSystemMessage message) {
  FetchMissingRequestsResourceSystemMessage fetch_message{network_setup.network_descriptor,
                                                          std::move(message)};
  message_sender.SendMessageToPeer(peer, fetch_message);
}

void PbftCommittedRequestBatchManager::SendMessageToPeers(
    const std::vector<Address>& peers, ResourceSystemBase::ResourceSystemMessage message) {
  FetchMissingRequestsResourceSystemMessage fetch_message{network_setup.network_descriptor,
                                                          std::move(message)};
  for (const Address& address : peers) {
    message_sender.SendMessageToPeer(address, fetch_message);
  }
}

void PbftCommittedRequestBatchManager::BroadcastMessageToAllPeers(
    ResourceSystemBase::ResourceSystemMessage message) {
  FetchMissingRequestsResourceSystemMessage fetch_message{network_setup.network_descriptor,
                                                          std::move(message)};
  message_sender.SendMessageToAllPeers(fetch_message);
}

}  // namespace pbft
}  // namespace somnia