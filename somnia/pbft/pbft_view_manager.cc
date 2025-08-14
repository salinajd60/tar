#include "somnia/pbft/pbft_view_manager.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_committed_request_batch_manager.h"
#include "somnia/pbft/pbft_timeout_manager.h"
#include "somnia/pbft/pbft_types.h"

namespace somnia {
namespace pbft {

inline static GaugeMetric<std::uint64_t> kPbftCurrentView{"pbft_current_view"};
inline static GaugeMetric<std::uint64_t> kPbftHasTimedOutCurrentView{
    "pbft_has_timed_out_current_view"};
inline static GaugeMetric<std::uint64_t> kPbftViewChangeVotesSum{"pbft_view_change_vote_sum"};
inline static GaugeMetric<std::uint64_t> kPbftLeaderViewChangeVotesSum{
    "pbft_leader_view_change_vote_sum"};
inline static GaugeMetric<std::uint64_t> kPbftTimeoutMutinyVotesSum{"pbft_timeout_mutiny_vote_sum"};
inline static GaugeMetric<std::uint64_t> kPbftNewViewExpiryTimeMillis{
    "pbft_new_view_expiry_time_millis"};

PbftViewManager::PbftViewManager(PbftNodeContext& context)
: parameters{context.parameters}
, network_setup{context.network_setup}
, our_private_keys{context.our_private_keys}
, interface{context.interface}
, message_sender{context.message_sender}
, persistent_state{context.persistent_state}
, epoch_data{context.epoch_data}
, current_time{context.current_time} {}

void PbftViewManager::Initialise(
    struct PbftRoundManager& in_round_manager, struct PbftCheckpointManager& in_checkpoint_manager,
    struct PbftReceivedRequestManager& in_received_request_manager,
    struct PbftTimeoutManager& in_timeout_manager,
    struct PbftCommittedRequestBatchManager& in_committed_request_batch_manager) {
  DEBUG_ASSERT(!is_initialised);
  is_initialised = true;
  round_manager = &in_round_manager;
  checkpoint_manager = &in_checkpoint_manager;
  received_request_manager = &in_received_request_manager;
  timeout_manager = &in_timeout_manager;
  committed_request_batch_manager = &in_committed_request_batch_manager;

  // Start the timeout for the first sequence number.
  next_sequence_number_expiry_time =
      current_time + timeout_manager->CurrentNewSequenceNumberTimeout();
}

void PbftViewManager::ForcedViewTimeout() {
  // The PbftNode has requested the current view to timeout. Timeout the current view.
  TimeoutCurrentView("force_timeout");
}

void PbftViewManager::RequestTimeoutHasExpired() {
  // The PbftReceivedRequestManager has received a request which the leader has not proposed in
  // time. Timeout the current view.
  TimeoutCurrentView("expired_request");
}

void PbftViewManager::ReceivedInvalidRequestBatch(const PbftRound& round,
                                                  const std::string& reason) {
  // We have received an invalid request batch, and so we will never vote for this round. Timeout
  // the current view.
  RELEASE_ASSERT(round.view_number == current_view_number);
  TimeoutCurrentView("invalid_request_batch_" + reason);
}

void PbftViewManager::ReceivedBroadcastViewChangeMessage(BroadcastViewChangeMessage message) {
  if (message.old_view_number >
      current_view_number + parameters.local_parameters.max_views_in_future) {
    // View number is too far in the future, so we ignore it.
    return;
  }

  Optional<Address> sender = message.ValidateAndGetSender();
  if (!sender) {
    // This is an invalid signature.
    return;
  }

  if (message.old_view_number < current_view_number) {
    // We've already successfully left the view the sender is proposing to change from.
    // Help them to catch up.
    if (!message.reply_if_already_entered_view) {
      // Just drop the message.
      return;
    }

    if (next_permitted_helper_message_times[*sender] > current_time) {
      // We sent a helper message to this address recently.
      // Do nothing this time to avoid the risk of DDOS-ing them.
      return;
    }
    next_permitted_helper_message_times[*sender] =
        current_time + parameters.local_parameters.new_view_helper_message_interval;

    // Otherwise respond with messages which allow the caller to enter this view.
    PbftPersistentState::ViewState& latest_view = GetPersistentView(current_view_number);

    if (latest_view.new_view_message_used_to_enter_view) {
      // We have a new view message for our current view. Forward it to the sender.
      message_sender.SendMessageToPeer(*sender, *latest_view.new_view_message_used_to_enter_view);
    }

    if (epoch_data.IsInCommittee(our_private_keys.GetAddress()) &&
        !parameters.local_parameters.disable_signing) {
      // And then send them back the view change message which we will have sent when we timed out
      // their view, so they can gain enough `BroadcastViewChangeMessage`s to start a new view
      // timeout.
      BroadcastViewChangeMessage our_view_change_message;
      our_view_change_message.network_descriptor = network_setup.network_descriptor;
      our_view_change_message.old_view_number = message.old_view_number;
      our_view_change_message.signature = ecdsa::CreateSignature(
          our_view_change_message.GetMessageHash(), our_private_keys.GetECDSAPrivateKey());
      our_view_change_message.reply_if_already_entered_view = false;
      message_sender.SendMessageToPeer(*sender, our_view_change_message);
    }
    return;
  }

  if (!epoch_data.IsInCommittee(*sender)) {
    // This replica is not in the current epoch, so we do not need to store their view change
    // message.
    return;
  }

  TransientViewData& view_data = GetTransientView(message.old_view_number);
  if (view_data.received_broadcast_view_change_messages.count(*sender)) {
    // We have already received a view change message from this replica.
    return;
  }

  // Add this message into our received view change messages for this view.
  view_data.received_broadcast_view_change_messages[*sender] = message;
}

void PbftViewManager::ReceivedLeaderViewChangeMessage(LeaderViewChangeMessage message) {
  if (message.old_view_number >
      current_view_number + parameters.local_parameters.max_views_in_future) {
    // View number is too far in the future, so we ignore it.
    return;
  }

  if (our_private_keys.GetAddress() !=
      epoch_data.ConsensusLeaderForView(message.old_view_number + 1)) {
    // We are not the leader of the view this peer is trying to enter.
    spdlog::warn(
        "Received LeaderViewChangeMessage even though we are not the leader of the "
        "new view {}.",
        message.old_view_number + 1);
    return;
  }

  Optional<Address> sender = message.ValidateAndGetSender();
  if (!sender) {
    // This is an invalid signature.
    return;
  }

  if (!epoch_data.IsInCommittee(*sender)) {
    // This replica is not in the current epoch.
    spdlog::warn("Received LeaderViewChangeMessage from node {} who is not in epoch {}",
                 AddressToHexString(*sender), epoch_data.epoch_number);
    return;
  }

  if (message.old_view_number < current_view_number) {
    // This is for a view which we have already entered.
    return;
  }

  TransientViewData& view_data = GetTransientView(message.old_view_number);
  if (view_data.received_leader_view_change_messages.count(*sender)) {
    // We have already received a view change message from this replica.
    return;
  }

  // Add this message into our received view change messages for this view.
  view_data.received_leader_view_change_messages[*sender] = message;
}

void PbftViewManager::ReceivedNewViewMessage(NewViewMessage message) {
  if (message.old_view_number < current_view_number ||
      message.old_view_number >
          current_view_number + parameters.local_parameters.max_views_in_future) {
    // We have already successfully entered this view.
    return;
  }

  PbftPersistentState::ViewState& new_view = GetPersistentView(message.old_view_number + 1);
  if (new_view.new_view_message_used_to_enter_view) {
    // We already have a new view message for this view.
    return;
  }

  Optional<Address> sender = message.ValidateAndGetSender();
  if (!sender) {
    // This is an invalid signature.
    return;
  }

  if (epoch_data.ConsensusLeaderForView(message.old_view_number + 1) != *sender) {
    // This is not from the leader of the new view.
    return;
  }

  // Deserialise the view changes used to enter this view.
  Optional<std::vector<LeaderViewChangeMessage>> view_changes_used_to_enter_view =
      message.GetViewChangesUsedToEnterView();
  if (!view_changes_used_to_enter_view) {
    // This message contained invalid view change messages.
    return;
  }

  std::uint64_t sum_of_view_change_sender_votes = 0;
  UnorderedSet<HashableAddress> peers_with_view_change_messages;
  for (const auto& view_change_message : *view_changes_used_to_enter_view) {
    Optional<Address> view_change_sender = view_change_message.ValidateAndGetSender();
    if (!view_change_sender) {
      // This is an invalid signature.
      return;
    }

    if (view_change_message.old_view_number != message.old_view_number) {
      // This view change message is for the wrong view.
      return;
    }

    if (view_change_message.network_descriptor != message.network_descriptor) {
      // This view change message is for the wrong network.
      return;
    }

    if (peers_with_view_change_messages.count(*view_change_sender)) {
      // We already have a view change message from this sender.
      return;
    }

    if (!epoch_data.IsInCommittee(*view_change_sender)) {
      // This sender is not in the committee.
      return;
    }

    // This is a valid and unique view change message.
    peers_with_view_change_messages.emplace(*view_change_sender);

    sum_of_view_change_sender_votes += epoch_data.GetNumVotes(*view_change_sender);
  }

  if (sum_of_view_change_sender_votes < kTwoFPlusOneVotes) {
    // This message doesn't contain enough view change messages.
    return;
  }

  // Set the message in the new view.
  new_view.new_view_message_used_to_enter_view.emplace(std::move(message));
}

void PbftViewManager::SequenceNumberCommitted(SequenceNumber sequence_number) {
  timeout_manager->OnNewSequenceNumberCommitted();

  // Reset the timer for the next sequence number to be committed.
  next_sequence_number_expiry_time =
      current_time + timeout_manager->CurrentNewSequenceNumberTimeout();
  last_committed_sequence_number = sequence_number;
}

void PbftViewManager::Tick(RealClock::time_point now) {
  // The View Manager must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  // Update the current time.
  current_time = now;

  // See if the next sequence number timeout has expired.
  TryExpireNextSequenceNumberTimer();

  // See if we should send a leader view change message for this view.
  TrySendLeaderViewChangeMessage();

  // See if we should broadcast a view change message.
  TryBroadcastViewChangeMessage();

  // See if we should start a timer to wait for a new view message.
  TryStartNewViewTimer();

  // See if we should timeout this view due to not receiving a new view message from the new leader
  // in time.
  TryTimeoutNewView();

  // See if we should, as the new leader, create a new view message from received view change
  // messages.
  TryCreateNewViewMessage();

  // See if we should timeout our view due to receiving other view timeouts representing f + 1
  // votes.
  TryJoinTimeoutMutiny();

  // See if we can enter any new views. Check from our highest view data downwards.
  std::vector<ViewNumber> all_views;
  for (ViewNumber view_number = current_view_number;; view_number++) {
    if (persistent_state.HasViewState(view_number)) {
      all_views.emplace_back(view_number);
    } else {
      break;
    }
  }
  std::reverse(all_views.begin(), all_views.end());
  for (ViewNumber view_number : all_views) {
    TryEnterNewView(view_number);
  }

  // Update view metrics only if this network has not finished.
  if (!committed_request_batch_manager->HasFinishedNetworkInInterface()) {
    kPbftCurrentView.Set(current_view_number);
    kPbftHasTimedOutCurrentView.Set(ViewHasTimedOut(current_view_number) ? 1 : 0);

    TransientViewData& current_view = GetTransientView(current_view_number);
    kPbftNewViewExpiryTimeMillis.Set(DurationToUnixMillis(
        current_view.new_view_expiry_duration.value_or(UnixMillisToDuration(0))));

  } else {
    // This network has finished. Delete our view timeout metrics to ensure that we are no longer
    // updating timeout metrics asynchronously.
    view_timeout_metrics.clear();
  }
}

ViewNumber PbftViewManager::GetCurrentViewNumber() const {
  return current_view_number;
}

bool PbftViewManager::ViewHasTimedOut(ViewNumber view_number) {
  if (view_number < current_view_number) {
    // This is an old view, so it has definitely timed out.
    return true;
  }

  // Otherwise load the persistent view state.
  return GetPersistentView(view_number).has_timed_out;
}

void PbftViewManager::TimeoutCurrentView(const std::string_view& reason) {
  PbftPersistentState::ViewState& current_view = GetPersistentView(current_view_number);
  current_view.has_timed_out = true;
  spdlog::info("Replica {} has timed out view {} due to {}",
               AddressToHexString(our_private_keys.GetAddress()), current_view_number, reason);

  if (!view_timeout_metrics.count(reason)) {
    view_timeout_metrics[reason] = std::make_unique<ThreadUnsafeCounterMetric<std::uint64_t>>(
        "pbft_view_timeouts", MetricLabels{{"reason", fmt::format("{}", reason)}});
  }
  view_timeout_metrics[reason]->Increment();
}

void PbftViewManager::TryExpireNextSequenceNumberTimer() {
  if (current_time < next_sequence_number_expiry_time) {
    // The next sequence number timer has not expired.
    return;
  }

  if (ViewHasTimedOut(current_view_number)) {
    // We have already timed out this view.
    return;
  }

  if (last_committed_sequence_number &&
      *last_committed_sequence_number + 1 == network_setup.total_num_request_batches) {
    // We have fully finished this network, so are not expecting to commit any more sequence
    // numbers.
    return;
  }

  if (!interface.GetSequenceCommitment(network_setup.network_descriptor,
                                       last_committed_sequence_number.value_or(0) + 1)) {
    // We don't locally have the next sequence commitment yet, so we can't expect the leader to have
    // proposed this sequence number.
    //
    // We also reset the next sequence timer, to give the proposer a chance after they locally
    // execute this block.
    next_sequence_number_expiry_time =
        current_time + timeout_manager->CurrentNewSequenceNumberTimeout();
    return;
  }

  // Enough time has elapsed between the last committed sequence number and now. Timeout the view.
  TimeoutCurrentView("next_sequence_number_timeout");
}

void PbftViewManager::TryJoinTimeoutMutiny() {
  // The timeout mutiny is a liveness optimisation that can allow our node to more quickly catch up
  // to a higher view if enough peers have timed out a view greater than ours.

  // Collect all broadcasted view changes from views >= the current view.
  OrderedMap<ViewNumber, UnorderedSet<Address>> view_changes_from_peers;

  // Iterate through each view data in the transient map, updating view changes received from peers.
  // This will set the values to the highest received view change message.
  for (auto& [view_number, transient_view] : transient_views) {
    if (view_number < current_view_number) {
      // We have already completed this view, there is no need to process view changes.
      continue;
    }

    // We have not completed this view, collect view change messages received from peers.
    for (const auto& [sender, _] : transient_view->received_broadcast_view_change_messages) {
      view_changes_from_peers[view_number].insert(sender);
    }
  }

  // We can safely assume that any peer which has timed out a certain view has also timed out all
  // previous views.
  for (auto& [view_number, peers] : view_changes_from_peers) {
    for (auto& [higher_view_number, other_peers] : view_changes_from_peers) {
      if (view_number < higher_view_number) {
        // This is a more recent view, therefore we should consider that all peers which have timed
        // out this view have also timed out the prior one.
        peers.insert(other_peers.begin(), other_peers.end());
      }
    }
  }

  // PBFT allows us to join a timeout mutiny on the smallest view v from a set of peers' view
  // change messages for which f + 1 votes have been collected. This allows us to potentially skip
  // a number of views that are guaranteed to time out, and take part in the latest possible view
  // change.
  //
  // In order to maximise v, this logic finds the highest view which is guaratneed to have been
  // timed out by nodes representing f + 1 votes.
  //
  // We iterate in reverse to prioritise higher views
  Optional<ViewNumber> highest_view_number_with_timeout_mutiny;
  std::uint64_t voting_share_used_for_mutiny = 0;
  for (auto it = view_changes_from_peers.rbegin(); it != view_changes_from_peers.rend(); it++) {
    const auto& [view_number, peers] = *it;
    // Sum up the votes of every peer who's sent a `BroadcastViewChangeMessage` for this or a higher
    // view.
    voting_share_used_for_mutiny = 0;
    for (const auto& sender : peers) {
      voting_share_used_for_mutiny += epoch_data.GetNumVotes(sender);
    }

    if (voting_share_used_for_mutiny >= kFPlusOneVotes) {
      // We have enough view change messages from peers to join the "timeout mutiny" at this view.
      highest_view_number_with_timeout_mutiny = view_number;
      break;
    }
  }

  if (!committed_request_batch_manager->HasFinishedNetworkInInterface()) {
    // Update our metrics with the latest voting share among nodes for the view which we attempt
    // to join timeout mutiny on.
    kPbftTimeoutMutinyVotesSum.Set(voting_share_used_for_mutiny);
  }

  if (!highest_view_number_with_timeout_mutiny) {
    // We have not collected f + 1 votes for any view. There is no mutiny to join.
    return;
  }

  // We have received view timeout messages representing f + 1 votes for a view >= our current view.
  // This means that at least one non-Byzantine node has timed out said view. We should timeout the
  // same view to catch up.
  RELEASE_ASSERT(*highest_view_number_with_timeout_mutiny >= current_view_number);
  if (ViewHasTimedOut(*highest_view_number_with_timeout_mutiny)) {
    // We have already locally timed out this view.
    return;
  }

  // Skip to the timeout mutiny view. (May be a no-op.)
  current_view_number = *highest_view_number_with_timeout_mutiny;

  // And immediately time out this view.
  TimeoutCurrentView("timeout_mutiny");

  spdlog::info("Replica {} joining timeout mutiny at view {}",
               AddressToHexString(our_private_keys.GetAddress()), current_view_number);
}

void PbftViewManager::TrySendLeaderViewChangeMessage() {
  if (!ViewHasTimedOut(current_view_number)) {
    // This view has not timed out yet.
    return;
  }

  if (parameters.local_parameters.disable_signing) {
    // This node has been configured not to sign any new messages.
    return;
  }

  PbftPersistentState::ViewState& current_view = GetPersistentView(current_view_number);

  if (current_view.has_sent_leader_view_change_message) {
    // We have already sent the view change messages for this view.
    return;
  }

  if (!epoch_data.IsInCommittee(our_private_keys.GetAddress())) {
    // We are not in this epoch, so should not send view change messages.
    return;
  }

  LeaderViewChangeMessage leader_view_change_message;
  leader_view_change_message.network_descriptor = network_setup.network_descriptor;
  leader_view_change_message.old_view_number = current_view_number;

  // Find the latest locally checkpointed request batch.
  leader_view_change_message.latest_observed_checkpoint =
      checkpoint_manager->GetLatestCheckpointCertificate();

  // Then include information about any request batch greater than the last checkpointed round. We
  // choose the round with the most "powerful" certificate, and also include any pre-prepared rounds
  // for higher views if present.
  for (SequenceNumber sequence_number = checkpoint_manager->GetFirstNonCheckpointedSequenceNumber();
       sequence_number < network_setup.total_num_request_batches; sequence_number++) {
    if (round_manager->AllFutureSequenceNumbersHaveNoState(sequence_number)) {
      // No more sequence numbers have any rounds, so stop searching.
      break;
    }

    // Find the round with the most powerful certificate.
    Optional<ViewChangeRoundCertificateData> round_certificate_data;

    // First try any rounds with commit certificates.
    Optional<PbftRound&> committed_round = round_manager->GetHighestRoundWhere(
        sequence_number, [](const PbftRound& round) { return round.HasCommitted(); });
    if (committed_round) {
      // Use this round.
      RELEASE_ASSERT(committed_round->request_batch);
      round_certificate_data.emplace();
      round_certificate_data->view_number = committed_round->view_number;
      round_certificate_data->request_batch = *committed_round->request_batch;
      RELEASE_ASSERT(committed_round->full_prepare_quorum_certificate ||
                     committed_round->commit_quorum_certificate);
      if (committed_round->commit_quorum_certificate) {
        round_certificate_data->commit_quorum_certificate =
            committed_round->commit_quorum_certificate;
      } else {
        round_certificate_data->full_prepare_quorum_certificate =
            committed_round->full_prepare_quorum_certificate;
      }
    } else {
      // There was no committed round. Try find a round with a prepare certificate.
      Optional<PbftRound&> prepared_round =
          round_manager->GetHighestRoundWhere(sequence_number, [](const PbftRound& round) {
            return round.partial_prepare_quorum_certificate.has_value();
          });
      if (prepared_round) {
        // Use this round.
        RELEASE_ASSERT(prepared_round->request_batch);
        round_certificate_data.emplace();
        round_certificate_data->view_number = prepared_round->view_number;
        round_certificate_data->request_batch = *prepared_round->request_batch;
        round_certificate_data->partial_prepare_quorum_certificate =
            prepared_round->partial_prepare_quorum_certificate;
      }
    }

    // Find the highest round where we have a pre-prepared request batch.
    Optional<PbftRound&> proposed_round =
        round_manager->GetHighestRoundWhere(sequence_number, [](const PbftRound& round) {
          return round.request_batch.has_value() && round.has_sent_prepare_message;
        });

    if (proposed_round) {
      DEBUG_ASSERT(proposed_round->sequence_number == sequence_number);

      // We have a proposed round. See if it is higher than our certificate round.
      if (!round_certificate_data ||
          proposed_round->view_number > round_certificate_data->view_number) {
        // This proposed round is higher than the included certificate round. Include it in the view
        // change message.
        leader_view_change_message.preprepared_rounds_above_checkpointed.emplace(
            sequence_number,
            LeaderViewChangeMessage::PrepreparedRound{proposed_round->view_number,
                                                      *proposed_round->request_batch});
      }
    }

    if (round_certificate_data) {
      // We locally have a round with a certificate at this sequence number. Include it in the view
      // change message.
      leader_view_change_message.certificate_rounds_above_checkpointed.emplace(
          sequence_number, std::move(*round_certificate_data));
    }
  }

  // And sign this leader view change message.
  leader_view_change_message.signature = ecdsa::CreateSignature(
      leader_view_change_message.GetMessageHash(), our_private_keys.GetECDSAPrivateKey());

  // And send this message to the leader of the next view.
  message_sender.SendMessageToPeer(epoch_data.ConsensusLeaderForView(current_view_number + 1),
                                   std::move(leader_view_change_message));

  // And mark that we have sent the view change message.
  current_view.has_sent_leader_view_change_message = true;
}

void PbftViewManager::TryBroadcastViewChangeMessage() {
  if (!ViewHasTimedOut(current_view_number)) {
    // This view has not timed out yet.
    return;
  }

  if (parameters.local_parameters.disable_signing) {
    // This node has been configured not to sign any new messages.
    return;
  }

  TransientViewData& current_view = GetTransientView(current_view_number);
  if (current_time < current_view.view_change_rebroadcast_time) {
    // We've already broadcast, and no need to rebroadcast yet.
    return;
  }

  // Broadcast a BroadcastViewChangeMessage. Although only validator nodes need to do this for
  // PBFT, a non-validator node also broadcasts this message in order to be told if others have
  // already entered this view.
  BroadcastViewChangeMessage broadcast_view_change_message;
  broadcast_view_change_message.network_descriptor = network_setup.network_descriptor;
  broadcast_view_change_message.old_view_number = current_view_number;
  broadcast_view_change_message.signature = ecdsa::CreateSignature(
      broadcast_view_change_message.GetMessageHash(), our_private_keys.GetECDSAPrivateKey());
  broadcast_view_change_message.reply_if_already_entered_view = true;
  message_sender.SendMessageToAllPeers(broadcast_view_change_message);

  spdlog::info("Replica {} broadcasting view timeout for timed out view {}   {}",
               AddressToHexString(our_private_keys.GetAddress()), current_view_number,
               network_setup.network_descriptor);

  // Set the rebroadcast timer.
  current_view.view_change_rebroadcast_time =
      current_time + current_view.next_view_change_rebroadcast_interval;

  // And update the interval with an exponentially increasing timeout.
  current_view.next_view_change_rebroadcast_interval *= 2;
  current_view.next_view_change_rebroadcast_interval = std::min<RealClock::duration>(
      current_view.next_view_change_rebroadcast_interval,
      parameters.local_parameters.view_change_max_rebroadcast_interval);
}

void PbftViewManager::TryStartNewViewTimer() {
  TransientViewData& current_view = GetTransientView(current_view_number);
  if (current_view.new_view_expiry_time) {
    // We have already started the new view timer.
    return;
  }

  // Count the votes among signatories that have sent a view change message.
  std::uint64_t sum_of_sender_votes = 0;
  for (const auto& [sender, _] : current_view.received_broadcast_view_change_messages) {
    sum_of_sender_votes += epoch_data.GetNumVotes(sender);
  }

  if (!committed_request_batch_manager->HasFinishedNetworkInInterface()) {
    // Update our metrics with the latest voting share among nodes which have sent a view change
    // message.
    kPbftViewChangeVotesSum.Set(sum_of_sender_votes);
  }

  if (sum_of_sender_votes < kTwoFPlusOneVotes) {
    // We have not received enough broadcast view change messages to start the timer.
    return;
  }

  // Start a timer for the new leader to send a new view message. This is an exponential timeout
  // based on the number of consecutive views which have timed out due to the new view message
  // failing to be received.
  current_view.new_view_expiry_time = current_time + next_new_view_expiry_duration;
  current_view.new_view_expiry_duration = next_new_view_expiry_duration;
  next_new_view_expiry_duration =
      std::min(next_new_view_expiry_duration * 2, parameters.local_parameters.new_view_max_timeout);
}

void PbftViewManager::TryTimeoutNewView() {
  TransientViewData& current_view = GetTransientView(current_view_number);
  if (!current_view.new_view_expiry_time) {
    // We have not started the new view timer yet.
    return;
  }

  if (current_time < *current_view.new_view_expiry_time) {
    // The new view timeout has not expired yet.
    return;
  }

  // The leader has spent too long broadcasting the new view message (otherwise we would have
  // entered the next view). We should automatically go to the next view, and immediately expire it.
  spdlog::info("Replica {} timing out view {} due to lack of new view message for view {}.",
               AddressToHexString(our_private_keys.GetAddress()), current_view.view_number,
               current_view.view_number + 1);
  ChangeToView(current_view_number + 1);
  TimeoutCurrentView("no_new_view_message");
}

void PbftViewManager::TryCreateNewViewMessage() {
  TransientViewData& old_view = GetTransientView(current_view_number);
  PbftPersistentState::ViewState& new_view = GetPersistentView(current_view_number + 1);

  if (new_view.new_view_message_used_to_enter_view) {
    // We already have the new view message.
    return;
  }

  if (parameters.local_parameters.disable_signing) {
    // This node has been configured not to sign any new messages.
    return;
  }

  std::uint64_t sum_of_sender_votes = 0;
  for (const auto& [sender, _] : old_view.received_leader_view_change_messages) {
    sum_of_sender_votes += epoch_data.GetNumVotes(sender);
  }

  if (!committed_request_batch_manager->HasFinishedNetworkInInterface()) {
    // Update our metrics with the latest voting share among nodes which have sent leader view
    // change messages.
    kPbftLeaderViewChangeVotesSum.Set(sum_of_sender_votes);
  }

  if (sum_of_sender_votes < kTwoFPlusOneVotes) {
    // We do not have enough view change messages to create the new view message.
    return;
  }

  // We can only collect leader view change messages for view X if we're the leader for view X+1.
  RELEASE_ASSERT(our_private_keys.GetAddress() ==
                 epoch_data.ConsensusLeaderForView(current_view_number + 1));

  // We have enough view change messages. Create a new view message.
  NewViewMessage new_view_message;
  new_view_message.network_descriptor = network_setup.network_descriptor;
  new_view_message.old_view_number = old_view.view_number;

  // Add signatories till we reach the vote threshold.
  std::vector<LeaderViewChangeMessage> view_changes_used_to_enter_view;
  std::uint64_t votes_added = 0;
  for (const auto& [sender, message] : old_view.received_leader_view_change_messages) {
    if (votes_added >= kTwoFPlusOneVotes) {
      break;
    }

    view_changes_used_to_enter_view.emplace_back(message);
    votes_added += epoch_data.GetNumVotes(sender);
  }
  new_view_message.SetViewChangesUsedToEnterView(view_changes_used_to_enter_view);

  // And sign the message.
  new_view_message.signature = ecdsa::CreateSignature(new_view_message.GetMessageHash(),
                                                      our_private_keys.GetECDSAPrivateKey());

  // Broadcast this message to all peers, including ourselves.
  message_sender.SendMessageToAllPeers(new_view_message);

  spdlog::info("Replica {} broadcasting new view message to enter view {}",
               AddressToHexString(our_private_keys.GetAddress()),
               new_view_message.old_view_number + 1);

  // This should have set it in the view.
  RELEASE_ASSERT(new_view.new_view_message_used_to_enter_view);
}

void PbftViewManager::TryEnterNewView(ViewNumber new_view_number) {
  PbftPersistentState::ViewState& new_view = GetPersistentView(new_view_number);

  if (new_view.view_number <= current_view_number) {
    // We have already entered this view.
    return;
  }

  if (!new_view.new_view_message_used_to_enter_view) {
    // We haven't received our new view message yet.
    return;
  }

  // We have a new view message for the next view. Use this to enter the new view.
  std::vector<LeaderViewChangeMessage> view_changes_used_to_enter_view =
      new_view.new_view_message_used_to_enter_view->GetViewChangesUsedToEnterView().value_checked();

  // First use any of the included checkpointed quorum certificates to checkpoint any request
  // batches we have not yet checkpointed locally. The checkpoint manager will validate these
  // certificates.
  for (const auto& view_change_message : view_changes_used_to_enter_view) {
    if (view_change_message.latest_observed_checkpoint) {
      checkpoint_manager->ObserveCheckpointQuorumCertificate(
          *view_change_message.latest_observed_checkpoint);
    }
  }

  // Then enter the new view.
  ChangeToView(new_view.view_number);
  next_new_view_expiry_duration = parameters.local_parameters.new_view_initial_timeout;

  // Garbage collect the views.
  GarbageCollectViews();

  // Calculate the rounds which need to be committed or prepared in the new view.
  std::vector<ViewChangeRoundCertificateData> rounds_to_commit;
  std::vector<std::pair<SequenceNumber, Optional<RequestBatch>>> rounds_to_prepare_in_new_view;
  GetLockedRequestBatchesForNewView(network_setup, epoch_data, interface,
                                    view_changes_used_to_enter_view, rounds_to_commit,
                                    rounds_to_prepare_in_new_view);
  spdlog::info("Applying new view for {} with {} committed rounds and {} rounds to prepare.",
               new_view.view_number, rounds_to_commit.size(), rounds_to_prepare_in_new_view.size());

  // Reset the timeout for the next sequence number, now we are in a new view.
  next_sequence_number_expiry_time =
      current_time + timeout_manager->CurrentNewSequenceNumberTimeout();

  // Locally commit the rounds to commit, if haven't already.
  for (const ViewChangeRoundCertificateData& round_to_commit : rounds_to_commit) {
    // This round has been committed in a previous view. Ensure it is committed locally, at the
    // previous view.
    PbftRound& round_in_committed_view = round_manager->GetRound(
        round_to_commit.view_number, round_to_commit.request_batch.sequence_number);
    if (!round_in_committed_view.HasCommitted()) {
      // Use the included certificate to commit this round.
      round_in_committed_view.request_batch = round_to_commit.request_batch;
      round_in_committed_view.partial_prepare_quorum_certificate =
          round_to_commit.partial_prepare_quorum_certificate;
      round_in_committed_view.full_prepare_quorum_certificate =
          round_to_commit.full_prepare_quorum_certificate;
      round_in_committed_view.commit_quorum_certificate = round_to_commit.commit_quorum_certificate;

      if (!round_in_committed_view.partial_prepare_quorum_certificate &&
          round_in_committed_view.full_prepare_quorum_certificate) {
        // If we have a full prepare quorum certificate, we should also set the partial prepare
        // quorum certificate if it is missing.
        round_in_committed_view.partial_prepare_quorum_certificate.emplace(
            round_in_committed_view.full_prepare_quorum_certificate->request_batch_id,
            round_in_committed_view.full_prepare_quorum_certificate->quorum_signature);
      }
      RELEASE_ASSERT(round_in_committed_view.HasCommitted());
    }

    // And then lock the round in the new view, by setting the request batch. This prevents the
    // leader of the new view proposing an alternative request batch which overwrites the committed
    // one.
    PbftRound& round_in_new_view =
        round_manager->GetRound(current_view_number, round_to_commit.request_batch.sequence_number);
    RELEASE_ASSERT(!round_in_new_view.request_batch ||
                   round_in_new_view.request_batch->request_batch_hash ==
                       round_to_commit.request_batch.request_batch_hash);
    round_in_new_view.request_batch = round_to_commit.request_batch;

    // Avoid any new messages being sent in the new round.
    round_in_new_view.has_sent_prepare_message = true;
    round_in_new_view.has_sent_commit_message = true;
  }

  // Then apply the prepared rounds in the new view, by setting the included request batch. The
  // round will be moved to the PREPARE phase in the next round manager tick.
  for (std::size_t i = 0; i < rounds_to_prepare_in_new_view.size(); i++) {
    const auto& [sequence_number, request_batch] = rounds_to_prepare_in_new_view[i];

    // Create the round in the new view.
    PbftRound& round_in_new_view = round_manager->GetRound(current_view_number, sequence_number);

    // If we already have a request batch for this round, the hashes must already match.
    RELEASE_ASSERT(!round_in_new_view.request_batch || !request_batch ||
                   round_in_new_view.request_batch->request_batch_hash ==
                       request_batch->request_batch_hash);

    if (request_batch) {
      // This round should be prepared with this request batch. Set the request batch locally.
      round_in_new_view.request_batch = *request_batch;
    } else {
      // This round should be filled with a no-op request batch.
      round_in_new_view.needs_noop_request_batch = true;
    }

    // Then skip the timestamp validation when deciding whether to vote on this round or not. This
    // is safe, as the round will only be re-prepared if it was voted on in its original view by 2f
    // + 1 validators, so its timestamp must have been correct at the time.
    round_in_new_view.skip_timestamp_validation = true;
  }
}

void PbftViewManager::ChangeToView(ViewNumber view_number) {
  RELEASE_ASSERT(view_number > current_view_number);
  spdlog::info("Replica {} entering new view {} with leader {}",
               AddressToHexString(our_private_keys.GetAddress()), view_number,
               AddressToHexString(epoch_data.ConsensusLeaderForView(view_number)));
  current_view_number = view_number;
  timeout_manager->OnViewChanged();
  received_request_manager->OnViewChanged();
}

PbftViewManager::TransientViewData& PbftViewManager::GetTransientView(ViewNumber view_number) {
  if (!transient_views.count(view_number)) {
    // Create the transient view.
    TransientViewData& new_view =
        *transient_views
             .emplace(view_number, std::make_unique<TransientViewData>(view_number, parameters))
             .first->second;

    // Ensure the persistent view is created.
    GetPersistentView(view_number);
    return new_view;
  } else {
    return *transient_views[view_number];
  }
}

PbftPersistentState::ViewState& PbftViewManager::GetPersistentView(ViewNumber view_number) {
  // Ensure the transient view is created.
  GetTransientView(view_number);
  return persistent_state.GetOrCreateViewState(view_number);
}

void PbftViewManager::GarbageCollectViews() {
  if (current_view_number == 0) {
    return;
  }

  // Iterate from older views towards newer views.
  UnorderedSet<ViewNumber> views_to_remove;
  for (const auto& [view_number, view_data] : transient_views) {
    if (view_number >= current_view_number - 1) {
      // Keep all views after the previous view, so we can tell peers how we entered our current
      // view.
      break;
    }

    // This is an old view number. See if we have any committed rounds which are not locally
    // checkpointed.
    bool has_committed_round = false;
    for (SequenceNumber sequence_number =
             checkpoint_manager->GetFirstNonCheckpointedSequenceNumber();
         sequence_number < network_setup.total_num_request_batches; sequence_number++) {
      if (round_manager->AllFutureSequenceNumbersHaveNoState(sequence_number)) {
        // No more sequence numbers have any rounds, so stop searching.
        break;
      }

      if (round_manager->HasRound(view_number, sequence_number) &&
          round_manager->GetRound(view_number, sequence_number).HasCommitted()) {
        // We have a committed round, at this view number, which is after our locally
        // checkpointed sequence number. We need to keep this view until we have checkpointed this
        // round.
        has_committed_round = true;
        break;
      }
    }

    if (!has_committed_round) {
      // We can garbage collect this view.
      views_to_remove.insert(view_number);
    }
  }

  for (ViewNumber view_number : views_to_remove) {
    transient_views.erase(view_number);
  }
}

void PbftViewManager::GetLockedRequestBatchesForNewView(
    const PbftNetworkSetup& network_setup, const EpochData& epoch_data,
    const PbftInterface& interface,
    const std::vector<LeaderViewChangeMessage>& view_change_messages,
    std::vector<ViewChangeRoundCertificateData>& rounds_to_commit,
    std::vector<std::pair<SequenceNumber, Optional<RequestBatch>>>& rounds_to_prepare) {
  rounds_to_commit.clear();
  rounds_to_prepare.clear();

  // Find the maximum valid checkpoint certificate contained in the view change messages.
  Optional<SequenceNumber> maximum_checkpoint_sequence_number;
  for (const auto& view_change_message : view_change_messages) {
    if (!view_change_message.latest_observed_checkpoint) {
      // This view change message does not contain a checkpoint.
      continue;
    }

    if (maximum_checkpoint_sequence_number &&
        view_change_message.latest_observed_checkpoint->sequence_number <=
            *maximum_checkpoint_sequence_number) {
      // This is not a later checkpoint.
      continue;
    }

    if (!view_change_message.latest_observed_checkpoint->Verify(epoch_data)) {
      // This is not a valid checkpoint.
      continue;
    }

    // This is a valid checkpoint.
    maximum_checkpoint_sequence_number =
        view_change_message.latest_observed_checkpoint->sequence_number;
  }

  // We should never have a valid checkpoint greater than the maximum number of request batches.
  RELEASE_ASSERT(!maximum_checkpoint_sequence_number ||
                 *maximum_checkpoint_sequence_number < network_setup.total_num_request_batches);

  // The requirement when changing view is that any round which _could_ have been committed by any
  // non-Byzantine node in any previous view, must have the exact same request batch be proposed in
  // the new view (we call this "locking" the request batch in the new view).
  //
  // There are two ways a node will commit a request batch, the fast path and the slow path.
  //
  // ## Fast path
  //
  // In the fast path, the node commits the request batch when it receives PrepareMessages
  // representing 3f + 1 votes, i.e. all the votes. This means every non-Byzantine node has received
  // this request batch proposal.
  //
  // If we then have 2f + 1 view change message votes, that's f + 1 non-Byzantine votes.
  // As each view change message includes all received request batch proposals, then if a request
  // batch is committed via the fast path on any non-Byzantine node, we can expect to see this
  // request batch in view change messages representing f + 1 votes. This is a majority which we are
  // able to check for.
  //
  // ## Slow path
  //
  // For any request batch to be committed via the slow path on a non-Byzantine node, non-Byzantine
  // nodes representing f + 1 votes must have observed a `PartialPrepareQuorumCertificate` for that
  // request batch (as a `CommitMessage` requires 2f + 1 votes, and f may have created them without
  // observing a `PartialPrepareQuorumCertificate`).
  //
  // Further, we can only enter the new view if nodes representing 2f + 1 votes sent a
  // ViewChangeMessage, meaning non-Byzantine nodes representing f + 1 votes sent a valid
  // ViewChangeMessage.
  //
  // This means we can expect that at least 1 non-Byzantine node sent us a ViewChangeMessage
  // including the `PartialPrepareQuorumCertificate` of any request batch which could have been
  // committed. (This follows because: 2f + 1 votes observed the `PartialPrepareQuorumCertificate`,
  // 2f + 1 votes sent the ViewChangeMessage, and there are 3f + 1 votes in total. So we can expect
  // a minimum overlap of f + 1 votes from nodes that did both.)
  //
  // For each `PartialPrepareQuorumCertificate` present in any view change, we must therefore lock
  // each round in the new view to the given request batch. We do this by immediately entering the
  // prepare phase with the included request batch.
  //
  // If there are multiple `PartialPrepareQuorumCertificate`s for the same sequence number, we
  // choose the highest view. We never expect to get multiple `PartialPrepareQuorumCertificate`s for
  // the same sequence number in the same view, as that would require inconsistent behaviour from
  // nodes representing f + 1 votes. (As above, that's the minimum overlap between two 2f + 1
  // votes).
  //
  // ## Conflicts
  //
  // Once a request batch at sequence number S could have potentially been committed by any
  // non-Byzantine node (i.e. it gets locked under the above rules), then this request batch will
  // always get reproposed in all future views.
  //
  // We can therefore choose the "locked" request batch from the highest available view, from our
  // set of view change messages.
  //
  // We don't expect to have a `PartialPrepareQuorumCertificate` and an f + 1 proposal majority
  // for different request batches in the same view (as it would require a non-Byzantine node
  // to voted for different request batches).

  // First find the most powerful valid certificate rounds for each sequence number.
  OrderedMap<SequenceNumber, ViewChangeRoundCertificateData> certificate_rounds_for_new_view;
  Optional<SequenceNumber> maximum_sequence_number;
  for (const auto& view_change_message : view_change_messages) {
    for (const auto& [sequence_number, round_certificate_data] :
         view_change_message.certificate_rounds_above_checkpointed) {
      if (maximum_checkpoint_sequence_number &&
          sequence_number <= *maximum_checkpoint_sequence_number) {
        // This prepared round is below the maximum checkpointed sequence number.
        continue;
      }

      if (certificate_rounds_for_new_view.count(sequence_number)) {
        const ViewChangeRoundCertificateData& existing_certificate_data =
            certificate_rounds_for_new_view.at(sequence_number);
        if (existing_certificate_data.HasCommitted()) {
          // We already have a round which has committed. If a higher view also has a commit
          // certificate, it must be for the same request batch anyway.
          continue;
        }

        if (!round_certificate_data.HasCommitted() &&
            round_certificate_data.view_number <= existing_certificate_data.view_number) {
          // This round has not committed, and we already have a round which has not committed for
          // at least this view number. Skip.
          continue;
        }
      }

      // This round is more powerful than the round we already have. Verify it.
      if (!round_certificate_data.Verify(epoch_data)) {
        continue;
      }

      // Replace the existing round.
      certificate_rounds_for_new_view[sequence_number] = round_certificate_data;
      if (!maximum_sequence_number || sequence_number > *maximum_sequence_number) {
        maximum_sequence_number = sequence_number;
      }
    }
  }

  // Then find any proposed request batches that have an f + 1 vote.
  OrderedMap<SequenceNumber, LeaderViewChangeMessage::PrepreparedRound>
      proposal_majority_rounds_for_new_view;
  {
    using ProposalKey = std::tuple<SequenceNumber, ViewNumber, Hash>;
    UnorderedMap<ProposalKey, std::uint64_t> votes_per_proposal;

    for (const auto& view_change_message : view_change_messages) {
      const Optional<Address> view_change_sender = view_change_message.ValidateAndGetSender();
      if (!view_change_sender) {
        // This is an invalid signature.
        continue;
      }

      for (const auto& [sequence_number, proposed_round] :
           view_change_message.preprepared_rounds_above_checkpointed) {
        RELEASE_ASSERT(sequence_number == proposed_round.request_batch.sequence_number);

        if (maximum_checkpoint_sequence_number &&
            sequence_number <= *maximum_checkpoint_sequence_number) {
          // This proposed round is below the maximum checkpointed sequence number.
          continue;
        }

        // Count this proposal.
        auto& votes =
            votes_per_proposal[std::make_tuple(sequence_number, proposed_round.view_number,
                                               proposed_round.request_batch.request_batch_hash)];
        votes += epoch_data.GetNumVotes(*view_change_sender);

        if (votes >= kFPlusOneVotes) {
          // We have proposals for this request batch representing f + 1 votes. That's enough to
          // lock this request batch in the new view, if this is for the highest view.
          if (proposal_majority_rounds_for_new_view.count(sequence_number) &&
              proposal_majority_rounds_for_new_view.at(sequence_number).view_number >=
                  proposed_round.view_number) {
            // We already have a request batch proposal at a higher view than this.
            continue;
          }

          if (certificate_rounds_for_new_view.count(sequence_number) &&
              certificate_rounds_for_new_view.at(sequence_number).view_number >=
                  proposed_round.view_number) {
            // We already have a certificate round at a view >= this one.
            continue;
          }

          // Add this as a majority view.
          proposal_majority_rounds_for_new_view[sequence_number] = proposed_round;
          if (!maximum_sequence_number || sequence_number > *maximum_sequence_number) {
            maximum_sequence_number = sequence_number;
          }
        }
      }
    }
  }

  // We should never have a valid prepare certificate, or f + 1 proposals, for a sequence number
  // outside the bounds of the network, as it would require a non-Byzantine node accepting an
  // invalid proposal.
  RELEASE_ASSERT(!maximum_sequence_number ||
                 *maximum_sequence_number < network_setup.total_num_request_batches);

  // We then get the request batches that we need to commit or immediately prepare from either the
  // certificate or proposed rounds we have just calculated, filling in any gaps with no-op
  // request batches.
  for (SequenceNumber sequence_number =
           (maximum_checkpoint_sequence_number ? *maximum_checkpoint_sequence_number + 1 : 0);
       sequence_number < (maximum_sequence_number ? *maximum_sequence_number + 1 : 0);
       sequence_number++) {
    if (certificate_rounds_for_new_view.count(sequence_number)) {
      const ViewChangeRoundCertificateData& round_certificate_data =
          certificate_rounds_for_new_view.at(sequence_number);
      if (round_certificate_data.HasCommitted()) {
        // This round has a commit certificate. Use this to locally commit this round.
        rounds_to_commit.emplace_back(round_certificate_data);
        continue;
      } else {
        // This round has a prepare certificate. Prepare this round in the new view.
        rounds_to_prepare.emplace_back(sequence_number, round_certificate_data.request_batch);
      }
    } else if (proposal_majority_rounds_for_new_view.count(sequence_number)) {
      // This round does not have any certificates, but does have a proposal majority. Prepare this
      // round in the new view.
      rounds_to_prepare.emplace_back(
          sequence_number, proposal_majority_rounds_for_new_view.at(sequence_number).request_batch);
    } else {
      // This round does not have a certificate or a proposal majority. Add a nullopt, which the
      // caller will fill with a no-op request.
      rounds_to_prepare.emplace_back(sequence_number, std::nullopt);
    }
  }

  // All of the requests must be valid, as they have either been prepared on some non-Byzantine
  // node, or are no-ops.
  for (const auto& [_, round] : rounds_to_prepare) {
    if (round) {
      for (const auto& payload : round->request_payloads) {
        RELEASE_ASSERT(interface.ValidateRequest(network_setup.network_descriptor, payload));
      }
    }
  }
}

}  // namespace pbft
}  // namespace somnia