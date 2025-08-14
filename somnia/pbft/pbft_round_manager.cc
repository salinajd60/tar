#include "somnia/pbft/pbft_round_manager.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_checkpoint_manager.h"
#include "somnia/pbft/pbft_types.h"
#include "somnia/pbft/pbft_view_manager.h"
#include <memory>

namespace somnia {
namespace pbft {

inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftNumProposedRounds{"pbft_num_proposed_rounds"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftNumProposedRequests{
    "pbft_num_proposed_requests"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftProposalReasonProposed{
    "pbft_proposal_reason", {{"reason", "proposed"}}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftProposalReasonTooSoon{
    "pbft_proposal_reason", {{"reason", "too_soon"}}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftProposalReasonTooManyInFlight{
    "pbft_proposal_reason", {{"reason", "too_many_in_flight"}}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftProposalReasonNoSequenceCommitment{
    "pbft_proposal_reason", {{"reason", "no_sequence_commitment"}}};

PbftRoundManager::PbftRoundManager(PbftNodeContext& context)
: parameters{context.parameters}
, network_setup{context.network_setup}
, our_private_keys{context.our_private_keys}
, interface{context.interface}
, message_sender{context.message_sender}
, persistent_state{context.persistent_state}
, epoch_data{context.epoch_data}
, current_time{context.current_time} {}

void PbftRoundManager::Initialise(PbftViewManager& in_view_manager,
                                  PbftCheckpointManager& in_checkpoint_manager) {
  DEBUG_ASSERT(!is_initialised);
  is_initialised = true;
  view_manager = &in_view_manager;
  checkpoint_manager = &in_checkpoint_manager;
}

void PbftRoundManager::Tick(RealClock::time_point now) {
  // The Round Manager must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  // Update the current time.
  current_time = now;

  // We tick every round in the current view, since our last checkpointed request batch.
  for (SequenceNumber sequence_number = checkpoint_manager->GetFirstNonCheckpointedSequenceNumber(),
                      num_sequence_numbers_processed = 0;
       num_sequence_numbers_processed <
       parameters.local_parameters.max_num_sequence_numbers_processed_per_tick;
       sequence_number++, num_sequence_numbers_processed++) {
    if (!persistent_state.HasSequenceState(sequence_number)) {
      // This sequence number does not exist yet.
      break;
    }
    PbftRound& round = GetRound(view_manager->GetCurrentViewNumber(), sequence_number);

    PbftRound::TransientState& transient_state =
        GetRoundTransientState(view_manager->GetCurrentViewNumber(), sequence_number);

    if (!round.partial_prepare_quorum_certificate || !round.full_prepare_quorum_certificate) {
      // Try and build the prepare certificates using our received prepare messages.
      round.TryBuildPrepareQuorumCertificates(transient_state, epoch_data);
    }

    if (!round.commit_quorum_certificate) {
      // Try and build the commit certificate using our received commit messages.
      round.TryBuildCommitQuorumCertificate(transient_state, epoch_data);
    }

    // See if we can send our prepare message.
    if (!round.has_sent_prepare_message) {
      round.has_sent_prepare_message = TryBroadcastPrepareMessage(round);
    }

    // See if we can then send our commit message.
    if (!round.has_sent_commit_message) {
      round.has_sent_commit_message = TryBroadcastCommitMessage(round);
    }
  }
}

Optional<SequenceNumber> PbftRoundManager::TryGetNewSequenceNumberToPropose() {
  // Find a new sequence number, which is the first round in the current view where we have not
  // yet set a request batch.
  SequenceNumber sequence_number_to_propose =
      checkpoint_manager->GetFirstNonCheckpointedSequenceNumber();
  while (sequence_number_to_propose < network_setup.total_num_request_batches) {
    PbftRound& round = GetRound(view_manager->GetCurrentViewNumber(), sequence_number_to_propose);
    if (!round.request_batch && !round.needs_noop_request_batch) {
      // This round does not have a request batch yet. We should propose this sequence number.
      break;
    }

    sequence_number_to_propose++;
  }

  if (sequence_number_to_propose == network_setup.total_num_request_batches) {
    // This network cannot propose any more request batches.
    return std::nullopt;
  }

  return sequence_number_to_propose;
}

void PbftRoundManager::TryProposeRequestBatch() {
  // Get the next sequence number we can propose.
  Optional<SequenceNumber> sequence_number_to_propose = TryGetNewSequenceNumberToPropose();

  if (!sequence_number_to_propose) {
    // We are not able to get a valid sequence number to propose on.
    return;
  }

  // Create a new round and broadcast a proposal.
  PbftRound& round = GetRound(view_manager->GetCurrentViewNumber(), *sequence_number_to_propose);
  TryBroadcastPrePrepareMessage(round);
}

void PbftRoundManager::FillRequestBatchForRound(PbftRound& round) const {
  if (round.request_batch) {
    // This round is already filled with a request batch.
    return;
  }

  // Find any requests that we should propose (from the application layer).
  std::vector<RequestPayload> requests_to_propose = interface.GetRequestsToProposeFromProposalPool(
      network_setup.network_descriptor, round.sequence_number);

  // All requests in the proposal pool must be valid ones.
  for (const auto& payload : requests_to_propose) {
    DEBUG_ASSERT(interface.ValidateRequest(network_setup.network_descriptor, payload));
    ALLOW_UNUSED(payload);
  }

  // Add the sequence commitment, which we must have as `CanSendPrePrepareMessage` is true.
  Optional<Hash> commitment =
      interface.GetSequenceCommitment(network_setup.network_descriptor, round.sequence_number);
  RELEASE_ASSERT(commitment.has_value() &&
                 "Sequence commitment should exist, checked by "
                 "PbftRoundManager::CanSendPrePrepareMessage.");

  // Create a new request batch for the round.
  RequestBatch& new_request_batch = round.request_batch.emplace();
  new_request_batch.network_descriptor = network_setup.network_descriptor;
  new_request_batch.sequence_number = round.sequence_number;
  new_request_batch.timestamp = DurationToUnixMillis(current_time.time_since_epoch());
  new_request_batch.proposer_address = our_private_keys.GetAddress();
  new_request_batch.request_payloads = requests_to_propose;
  new_request_batch.sequence_commitment = *commitment;

  // And calculate the request batch hash.
  new_request_batch.request_batch_hash = new_request_batch.CalculateHash();

  if (!new_request_batch.request_payloads.empty()) {
    spdlog::debug(
        "Replica {} proposing request batch {} as sequence {} in view {} with {} requests.",
        AddressToHexString(our_private_keys.GetAddress()),
        HashToShortHexString(new_request_batch.request_batch_hash),
        new_request_batch.sequence_number, view_manager->GetCurrentViewNumber(),
        requests_to_propose.size());
  }
}

bool PbftRoundManager::CanSendPrepareMessage(const PbftRound& round) const {
  if (parameters.local_parameters.disable_signing) {
    // This node has been configured to not sign any messages.
    return false;
  }

  if (view_manager->ViewHasTimedOut(round.view_number)) {
    // There is no point to sending prepare messages when the view has timed out.
    return false;
  }

  // Check whether we have the sequence commitment locally.
  Optional<Hash> commitment =
      interface.GetSequenceCommitment(network_setup.network_descriptor, round.sequence_number);
  if (!commitment.has_value()) {
    // We do not have the local sequence commitment for this sequence number, so we cannot
    // validate this round's request batch just yet.
    return false;
  }

  // Check whether this is a no-op round.
  if (round.needs_noop_request_batch) {
    // This round is already set to be a no-op round. No need to check the request batch as we will
    // fill this ourselves.
    RELEASE_ASSERT(!round.request_batch);
    return true;
  }

  // Then validate the received request batch.
  if (!round.request_batch) {
    // We have not received the pre-prepared request batch for this round yet.
    return false;
  }

  if (network_setup.network_descriptor != round.request_batch->network_descriptor) {
    // This request is for the wrong network ID.
    return false;
  }

  if (!round.skip_timestamp_validation) {
    // We are not in a view change, make sure this request batch has been proposed with a
    // reasonable time.
    auto time_difference_to_local =
        std::chrono::abs(current_time - UnixMillisToTimePoint(round.request_batch->timestamp));
    if (parameters.protocol_parameters.enforce_request_batch_timestamps &&
        time_difference_to_local > parameters.local_parameters.max_timestamp_toleration) {
      // The timestamp is too different to our local time.
      return false;
    }
  }

  if (*commitment != round.request_batch->sequence_commitment) {
    // We do not agree with the commitment for this sequence number. We must therefore time out
    // this view, as we will never vote for this request batch.
    spdlog::warn(
        "Node {} received incorrect state commitment from {} for PBFT network {} sequence number "
        "{} view number {}. We had {} but round had {}.",
        our_private_keys.GetAddress(), round.request_batch->proposer_address,
        network_setup.network_descriptor, round.sequence_number, round.view_number, *commitment,
        round.request_batch->sequence_commitment);
    // Currently, we don't timeout the view on an invalid request batch, and instead just ignore the
    // request batch (i.e. don't vote on it).
    // We do this because we used to have a problem where: if some bug in the application causes the
    // state commitment to always be wrong, we would rapidly change views, which causes knockon
    // issues that aren't desirable. By not timing out here, we defer to the 'new sequence number
    // timeout' (as a new sequence number will never get committed). This timeout is dynamic and so
    // will slow down view changes in the scenario described above.
    return false;
  }

  // Validate each request in the request batch.
  RELEASE_ASSERT(round.request_batch->network_descriptor == network_setup.network_descriptor);
  if (!interface.ValidateRequests(network_setup.network_descriptor,
                                  round.request_batch->request_payloads)) {
    // One of the request batches was not valid.
    spdlog::warn(
        "Node {} received invalid request batch from {} for PBFT network {} sequence number {} "
        "view number {}.",
        our_private_keys.GetAddress(), round.request_batch->proposer_address,
        network_setup.network_descriptor, round.sequence_number, round.view_number);
    view_manager->ReceivedInvalidRequestBatch(round, "invalid_request");
    return false;
  }

  return true;
}

bool PbftRoundManager::CanSendCommitMessage(const PbftRound& round) const {
  if (parameters.local_parameters.disable_signing) {
    // This node has been configured to not sign any messages.
    return false;
  }

  if (!round.partial_prepare_quorum_certificate) {
    // We cannot send a commit message if we do not have a partial prepare quorum certificate.
    return false;
  }

  if (view_manager->ViewHasTimedOut(round.view_number)) {
    // There is no point to sending commit messages when the view has timed out.
    return false;
  }

  return true;
}

PbftRound& PbftRoundManager::GetRound(ViewNumber view_number, SequenceNumber sequence_number) {
  // We should never be creating a round after our total number of request batches in this
  // network.
  RELEASE_ASSERT(sequence_number < network_setup.total_num_request_batches);
  auto& rounds_per_view = persistent_state.GetOrCreateSequenceState(sequence_number).rounds;
  if (!rounds_per_view.count(view_number)) {
    PbftRound& new_round =
        *rounds_per_view
             .emplace(view_number,
                      std::make_unique<PbftRound>(network_setup.network_descriptor, view_number,
                                                  sequence_number))
             .first->second;
    return new_round;
  } else {
    return *rounds_per_view.at(view_number);
  }
}

PbftRound::TransientState&
PbftRoundManager::GetRoundTransientState(ViewNumber view_number, SequenceNumber sequence_number) {
  // We should never be creating a round after our total number of request batches in this
  // network.
  RELEASE_ASSERT(sequence_number < network_setup.total_num_request_batches);
  auto& rounds_per_view = rounds_transient_state[sequence_number];
  if (!rounds_per_view.count(view_number)) {
    PbftRound::TransientState& new_round =
        *rounds_per_view.emplace(view_number, std::make_unique<PbftRound::TransientState>())
             .first->second;
    return new_round;
  } else {
    return *rounds_per_view.at(view_number);
  }
}

void PbftRoundManager::FreeAllRoundsBelowSequenceNumber(SequenceNumber sequence_number) {
  RELEASE_ASSERT(sequence_number < network_setup.total_num_request_batches);
  // Iterate through the ordered rounds_transient_state map, until we get to `sequence_number`.
  for (auto it = rounds_transient_state.begin(); it != rounds_transient_state.end();) {
    if (it->first >= sequence_number) {
      // We can stop.
      return;
    }

    it = rounds_transient_state.erase(it);
  }
}

bool PbftRoundManager::HasRound(ViewNumber view_number, SequenceNumber sequence_number) {
  RELEASE_ASSERT(sequence_number < network_setup.total_num_request_batches);
  return persistent_state.GetOrCreateSequenceState(sequence_number).rounds.count(view_number);
}

Optional<PbftRound&>
PbftRoundManager::GetHighestRoundWhere(SequenceNumber sequence_number,
                                       FunctionView<bool(const PbftRound&)> predicate) {
  RELEASE_ASSERT(sequence_number < network_setup.total_num_request_batches);
  // Choose the round in the highest view (so iterate backwards).
  const auto& rounds_per_view = persistent_state.GetOrCreateSequenceState(sequence_number).rounds;
  for (auto it = rounds_per_view.rbegin(); it != rounds_per_view.rend(); ++it) {
    auto& round = *it->second;
    if (predicate(round)) {
      return round;
    }
  }
  return std::nullopt;
}

bool PbftRoundManager::AllFutureSequenceNumbersHaveNoState(SequenceNumber sequence_number) const {
  RELEASE_ASSERT(sequence_number < network_setup.total_num_request_batches);
  // When we create the persistent state, we don't allow any gaps in the sequence numbers, so this
  // check suffices.
  return !persistent_state.HasSequenceState(sequence_number);
}

bool PbftRoundManager::CanSendPrePrepareMessage(const PbftRound& round) const {
  if (parameters.local_parameters.disable_signing) {
    // This node has been configured to not sign any messages.
    return false;
  }

  if (view_manager->ViewHasTimedOut(round.view_number)) {
    // The current view has timed out, so we should not propose anything.
    return false;
  }

  if (round.sequence_number == network_setup.total_num_request_batches) {
    // This network cannot propose any more request batches.
    return false;
  }

  if (current_time < network_setup.network_start_time +
          round.sequence_number * parameters.local_parameters.target_request_batch_interval) {
    // We cannot propose this sequence number yet, as it is too soon.
    kPbftProposalReasonTooSoon.Increment();
    return false;
  }

  if (round.sequence_number - checkpoint_manager->GetFirstNonCheckpointedSequenceNumber() >
      parameters.local_parameters.max_number_of_non_checkpointed_request_batches) {
    // We have too many request batches in flight.
    kPbftProposalReasonTooManyInFlight.Increment();
    return false;
  }

  if (!interface.GetSequenceCommitment(network_setup.network_descriptor, round.sequence_number)
           .has_value()) {
    // We do not locally have the sequence commitment for this sequence number, so we cannot
    // propose this sequence number yet.
    kPbftProposalReasonNoSequenceCommitment.Increment();
    return false;
  }

  kPbftProposalReasonProposed.Increment();
  return true;
}

void PbftRoundManager::ReceivedPrePrepareMessage(PrePrepareMessage message) {
  if (message.request_batch.sequence_number >= network_setup.total_num_request_batches) {
    // This sequence number is too high for this network. Drop the message.
    return;
  }

  if (message.request_batch.proposer_address !=
      epoch_data.ConsensusLeaderForView(message.view_number)) {
    // This request batch does not have the expected proposer address. Drop the message.
    return;
  }

  if (message.view_number < view_manager->GetCurrentViewNumber()) {
    // Drop proposals for old views.
    return;
  }

  PbftRound& round_data = GetRound(message.view_number, message.request_batch.sequence_number);
  if (round_data.request_batch) {
    // We already have a request batch for this round.
    return;
  }

  if (round_data.needs_noop_request_batch) {
    // This round is already set to be a no-op round.
    return;
  }

  Optional<Address> sender = message.ValidateAndGetSender();
  if (!sender) {
    // This is an invalid signature.
    return;
  }

  if (*sender != epoch_data.ConsensusLeaderForView(message.view_number)) {
    // This is not the leader of this view.
    return;
  }

  if (!message.request_batch.VerifyHashes()) {
    // The request had incorrect hashes.
    return;
  }

  RealClock::time_point request_batch_time = UnixMillisToTimePoint(message.request_batch.timestamp);
  if (request_batch_time < network_setup.network_start_time +
          message.request_batch.sequence_number *
              parameters.local_parameters.target_request_batch_interval) {
    // This request batch has a timestamp too soon, given it's sequence number. The leader is
    // proposing request batches too quickly.
    return;
  }

  // Store the preprepared request batch.
  round_data.request_batch = std::move(message.request_batch);
}

void PbftRoundManager::ReceivedPrepareMessage(PrepareMessage message) {
  if (message.request_batch_id.sequence_number >= network_setup.total_num_request_batches) {
    // This sequence number is too high for this network. Drop the message.
    spdlog::warn("Node {} received a PrepareMessage sequence number too high for the network.",
                 AddressToHexString(our_private_keys.GetAddress()));
    return;
  }

  if (!epoch_data.IsInCommittee(message.signature.signer)) {
    // This replica is not in the current epoch.
    spdlog::warn("Node {} received a PrepareMessage from a replica not in the current committee.",
                 AddressToHexString(our_private_keys.GetAddress()));
    return;
  }

  PbftRound& round_data =
      GetRound(message.request_batch_id.view_number, message.request_batch_id.sequence_number);
  PbftRound::TransientState& transient_state = GetRoundTransientState(
      message.request_batch_id.view_number, message.request_batch_id.sequence_number);
  round_data.ReceivedPrepareMessage(transient_state, std::move(message));
}

void PbftRoundManager::ReceivedCommitMessage(CommitMessage message) {
  if (message.request_batch_id.sequence_number >= network_setup.total_num_request_batches) {
    // This sequence number is too high for this network. Drop the message.
    return;
  }

  if (!epoch_data.IsInCommittee(message.signature.signer)) {
    // This replica is not in the current epoch.
    return;
  }

  PbftRound& round_data =
      GetRound(message.request_batch_id.view_number, message.request_batch_id.sequence_number);
  PbftRound::TransientState& transient_state = GetRoundTransientState(
      message.request_batch_id.view_number, message.request_batch_id.sequence_number);
  round_data.ReceivedCommitMessage(transient_state, std::move(message));
}

bool PbftRoundManager::TryBroadcastPrePrepareMessage(PbftRound& round) {
  if (our_private_keys.GetAddress() != epoch_data.ConsensusLeaderForView(round.view_number)) {
    // We are not currently the leader, so we should not propose anything.
    return false;
  }

  if (network_setup.network_descriptor.pbft_network_id <
      parameters.local_parameters.minimum_network_id_to_propose) {
    // We have been configured not to propose in this network ID.
    return false;
  }

  if (!CanSendPrePrepareMessage(round)) {
    // We may not have enough data to propose on this sequence number yet.
    return false;
  }

  // Fill the current round with a request batch to propose.
  FillRequestBatchForRound(round);

  // The round request batch must now filled.
  RELEASE_ASSERT(round.request_batch);

  // And broadcast a PrePrepareMessage containing the new request batch.
  PrePrepareMessage pre_prepare_message;
  pre_prepare_message.request_batch = *round.request_batch;
  pre_prepare_message.view_number = round.view_number;
  pre_prepare_message.signature = ecdsa::CreateSignature(pre_prepare_message.GetMessageHash(),
                                                         our_private_keys.GetECDSAPrivateKey());

  // And broadcast this new message to all peers.
  message_sender.SendMessageToAllPeers(pre_prepare_message);

  kPbftNumProposedRounds.Increment();
  kPbftNumProposedRequests.Increment(round.request_batch->request_payloads.size());

  return true;
}

bool PbftRoundManager::TryBroadcastPrepareMessage(PbftRound& round) {
  if (!epoch_data.IsInCommittee(our_private_keys.GetAddress())) {
    // We are not in this epoch, so we should never send any consensus messages.
    return false;
  }

  if (!CanSendPrepareMessage(round)) {
    // This round either failed validation, or we do not have sufficient data to validate it just
    // yet. We must not sign a prepare message this round.
    return false;
  }

  if (round.needs_noop_request_batch) {
    RELEASE_ASSERT(!round.request_batch);
    // This request batch needs to locally be filled with the no-op request batch. Add the sequence
    // commitment, which we must have as `CanSendPrepareMessage` is true.
    Optional<Hash> commitment =
        interface.GetSequenceCommitment(network_setup.network_descriptor, round.sequence_number);
    RELEASE_ASSERT(commitment.has_value() &&
                   "Sequence commitment should exist, checked by "
                   "PbftRoundManager::CanSendPrepareMessage.");
    round.request_batch = RequestBatch::NoopRequestBatch(network_setup.network_descriptor,
                                                         round.sequence_number, *commitment);
    round.needs_noop_request_batch = false;
  }

  PrepareMessage prepare_message;
  RELEASE_ASSERT(round.request_batch);
  prepare_message.request_batch_id = *round.GetRequestBatchId();
  prepare_message.signature =
      PartialSignature::CreatePartialSignature(prepare_message.GetMessageHash(), our_private_keys);

  // Broadcast the prepare message to all peers.
  message_sender.SendMessageToAllPeers(prepare_message);

  return true;
}

bool PbftRoundManager::TryBroadcastCommitMessage(PbftRound& round) {
  if (!epoch_data.IsInCommittee(our_private_keys.GetAddress())) {
    // We are not in this epoch, so we should never send any consensus messages.
    return false;
  }

  if (!CanSendCommitMessage(round)) {
    // This round either failed validation, or we do not have sufficient data to commit to it just
    // yet. We must not sign a commit message this round.
    return false;
  }

  // Generate the signed commit message to send.
  CommitMessage commit_message;
  commit_message.request_batch_id = *round.GetRequestBatchId();
  commit_message.signature =
      PartialSignature::CreatePartialSignature(commit_message.GetMessageHash(), our_private_keys);

  // Broadcast this message to all peers.
  message_sender.SendMessageToAllPeers(commit_message);

  return true;
}

}  // namespace pbft
}  // namespace somnia