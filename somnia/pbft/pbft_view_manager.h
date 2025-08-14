#pragma once

#include "pbft_checkpoint_manager.h"
#include "pbft_persistent_state.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_checkpoint_manager.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_round.h"
#include "somnia/pbft/pbft_round_manager.h"

namespace somnia {
namespace pbft {

// PBFT proceeds in a sequence of "views". Each view has a single leader, which is responsible for
// accepting requests, assigning each one a batch and a sequence number, and starting each PBFT
// round.
//
// When that leader stops responding, or the rounds stop progressing, each node will "timout" their
// current view, broadcasting a message to say they have done so. At this point, they stop accepting
// any more request batches.
//
// Once a node receives view timeouts representing 2f + 1 votes from the other nodes, it advances to
// the next view, where there is a different leader.
//
// The `PbftViewManager` manages this process of timing out views, and moving to the next view.
struct PbftViewManager {
  PbftViewManager(PbftNodeContext& context);
  void Initialise(struct PbftRoundManager& round_manager,
                  struct PbftCheckpointManager& checkpoint_manager,
                  struct PbftReceivedRequestManager& received_request_manager,
                  struct PbftTimeoutManager& timeout_manager,
                  struct PbftCommittedRequestBatchManager& committed_request_batch_manager);

  virtual ~PbftViewManager() = default;

  NON_COPYABLE_OR_MOVABLE(PbftViewManager)

  void ForcedViewTimeout();
  void RequestTimeoutHasExpired();
  void ReceivedInvalidRequestBatch(const PbftRound& round, const std::string& reason);
  void ReceivedBroadcastViewChangeMessage(BroadcastViewChangeMessage message);
  void ReceivedLeaderViewChangeMessage(LeaderViewChangeMessage message);
  void ReceivedNewViewMessage(NewViewMessage message);
  void SequenceNumberCommitted(SequenceNumber sequence_number);
  void Tick(RealClock::time_point now);
  ViewNumber GetCurrentViewNumber() const;
  bool ViewHasTimedOut(ViewNumber view_number);

protected:
  virtual void TryBroadcastViewChangeMessage();
  virtual void TrySendLeaderViewChangeMessage();
  virtual void TryCreateNewViewMessage();

  struct TransientViewData {
    ViewNumber view_number;
    // These messages have their sending signature validated, but the included certificates have not
    // been validated.
    OrderedMap<Address, BroadcastViewChangeMessage> received_broadcast_view_change_messages;
    OrderedMap<Address, LeaderViewChangeMessage> received_leader_view_change_messages;
    // Once we receive `BroadcastViewChangeMessage` messages representing 2f + 1 votes, we start a
    // timer for the new leader to send the new view message.
    Optional<RealClock::time_point> new_view_expiry_time;
    Optional<RealClock::duration> new_view_expiry_duration;
    // We have an exponentially increasing timer to rebroadcast our view change message.
    RealClock::time_point view_change_rebroadcast_time{};
    RealClock::duration next_view_change_rebroadcast_interval;

    TransientViewData(ViewNumber view_number, const PbftParameters& parameters)
    : view_number{view_number}
    , next_view_change_rebroadcast_interval{
          parameters.local_parameters.view_change_initial_rebroadcast_interval} {}
  };

  PbftParameters parameters;
  PbftNetworkSetup network_setup;
  crypto::PrivateKeys our_private_keys;
  PbftInterface& interface;
  PbftMessageSender& message_sender;
  struct PbftRoundManager* round_manager = nullptr;
  struct PbftCheckpointManager* checkpoint_manager = nullptr;
  struct PbftReceivedRequestManager* received_request_manager = nullptr;
  struct PbftTimeoutManager* timeout_manager = nullptr;
  struct PbftCommittedRequestBatchManager* committed_request_batch_manager = nullptr;
  PbftPersistentState& persistent_state;
  EpochData epoch_data;
  RealClock::time_point current_time;
  OrderedMap<ViewNumber, std::unique_ptr<TransientViewData>> transient_views;
  RealClock::time_point next_sequence_number_expiry_time{};
  Optional<SequenceNumber> last_committed_sequence_number;
  ViewNumber current_view_number = 0;
  RealClock::duration next_new_view_expiry_duration =
      parameters.local_parameters.new_view_initial_timeout;
  UnorderedMap<Address, RealClock::time_point> next_permitted_helper_message_times;
  UnorderedMap<std::string, std::unique_ptr<ThreadUnsafeCounterMetric<std::uint64_t>>>
      view_timeout_metrics;
  bool is_initialised = false;

  void TimeoutCurrentView(const std::string_view& reason);
  void TryExpireNextSequenceNumberTimer();
  void TryJoinTimeoutMutiny();
  void TryStartNewViewTimer();
  void TryTimeoutNewView();
  void TryEnterNewView(ViewNumber new_view_number);
  void ChangeToView(ViewNumber view_number);
  TransientViewData& GetTransientView(ViewNumber view_number);
  PbftPersistentState::ViewState& GetPersistentView(ViewNumber view_number);
  void GarbageCollectViews();
  // When we change view, each node gets the same set of `LeaderViewChangeMessage` messages,
  // containing round data from nodes representing 2f + 1 votes.
  //
  // We use this to either locally commit or immediately prepare any round which could have been
  // committed by any other node.
  static void GetLockedRequestBatchesForNewView(
      const PbftNetworkSetup& network_setup, const EpochData& epoch_data,
      const PbftInterface& interface,
      const std::vector<LeaderViewChangeMessage>& view_change_messages,
      std::vector<ViewChangeRoundCertificateData>& rounds_to_commit,
      std::vector<std::pair<SequenceNumber, Optional<RequestBatch>>>& rounds_to_prepare);
};

}  // namespace pbft
}  // namespace somnia