#pragma once

#include "somnia/epoch/certificate.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_types.h"
#include "somnia/pbft/pbft_view_manager.h"

namespace somnia {
namespace pbft {
namespace byzantine_test {

// A PbftViewManager that does not send any message.
struct PbftViewManagerSilent : public PbftViewManager {
  struct TestParameters {};

  PbftViewManagerSilent(PbftNodeContext& context, TestParameters test_parameters)
  : PbftViewManager(context) {}
  virtual void TrySendLeaderViewChangeMessage() override {}
  virtual void TryBroadcastViewChangeMessage() override {}
  virtual void TryCreateNewViewMessage() override {}
};

// A PbftViewManager with a custom private key.
struct PbftViewManagerCustomKey : public PbftViewManager {
  struct TestParameters {
    crypto::PrivateKeys private_key;
  };

  PbftViewManagerCustomKey(PbftNodeContext& context, TestParameters test_parameters)
  : PbftViewManager(context) {
    our_private_keys = std::move(test_parameters.private_key);
  }
};

struct PbftViewManagerRandom : public PbftViewManager {
  struct TestParameters {
    std::size_t seed;
  };

  PbftViewManagerRandom(PbftNodeContext& context, TestParameters test_parameters)
  : PbftViewManager(context), seed{test_parameters.seed}, generator{test_parameters.seed} {}

  virtual void TrySendLeaderViewChangeMessage() override {
    if (!ViewHasTimedOut(current_view_number)) {
      // This view has not timed out yet.
      return;
    }

    if (GetPersistentView(current_view_number).has_sent_leader_view_change_message) {
      // We have already sent the view change messages for this view.
      return;
    }

    LeaderViewChangeMessage leader_view_change_message;
    leader_view_change_message.network_descriptor = {
        RandomInteger<std::uint64_t>(0, 256, generator), NonRandomHash(seed)};
    leader_view_change_message.old_view_number = RandomInteger<ViewNumber>(0, 256, generator);

    leader_view_change_message.latest_observed_checkpoint.emplace();
    leader_view_change_message.latest_observed_checkpoint->network_descriptor =
        leader_view_change_message.network_descriptor;
    leader_view_change_message.latest_observed_checkpoint->sequence_number =
        RandomInteger<SequenceNumber>(0, 256, generator);
    leader_view_change_message.latest_observed_checkpoint->cumulative_request_batch_hash =
        NonRandomHash(seed);
    leader_view_change_message.latest_observed_checkpoint->quorum_signature = QuorumSignature{};

    leader_view_change_message.preprepared_rounds_above_checkpointed.emplace(
        0, LeaderViewChangeMessage::PrepreparedRound{0, {}});

    leader_view_change_message.certificate_rounds_above_checkpointed.emplace(
        0, ViewChangeRoundCertificateData{});

    // And sign this leader view change message.
    leader_view_change_message.signature = ecdsa::CreateSignature(
        leader_view_change_message.GetMessageHash(), our_private_keys.GetECDSAPrivateKey());

    // And send this message to the leader of the next view.
    message_sender.SendMessageToPeer(
        epoch_data.ConsensusLeaderForView(leader_view_change_message.old_view_number + 1),
        std::move(leader_view_change_message));

    // And mark that we have sent the view change message.
    GetPersistentView(current_view_number).has_sent_leader_view_change_message = true;
  }

  virtual void TryBroadcastViewChangeMessage() override {
    TransientViewData& current_view = GetTransientView(current_view_number);
    if (current_time < current_view.view_change_rebroadcast_time) {
      // No need to rebroadcast yet.
      return;
    }

    // Rebroadcast a BroadcastViewChangeMessage.
    BroadcastViewChangeMessage broadcast_view_change_message;
    broadcast_view_change_message.network_descriptor = network_setup.network_descriptor;
    broadcast_view_change_message.old_view_number = current_view_number;
    broadcast_view_change_message.signature = ecdsa::CreateSignature(
        broadcast_view_change_message.GetMessageHash(), our_private_keys.GetECDSAPrivateKey());
    broadcast_view_change_message.reply_if_already_entered_view = true;
    message_sender.SendMessageToAllPeers(broadcast_view_change_message);

    // Set the next rebroadcast timer.
    current_view.view_change_rebroadcast_time =
        current_time + current_view.next_view_change_rebroadcast_interval;

    // And update the interval with an exponentially increasing timeout.
    current_view.next_view_change_rebroadcast_interval *= 2;
    current_view.next_view_change_rebroadcast_interval = std::min<RealClock::duration>(
        current_view.next_view_change_rebroadcast_interval,
        parameters.local_parameters.view_change_max_rebroadcast_interval);
  }

  virtual void TryCreateNewViewMessage() override {
    // We have enough view change messages. Create a new view message.
    NewViewMessage new_view_message;
    new_view_message.network_descriptor = {RandomInteger<std::uint64_t>(0, 256, generator),
                                           NonRandomHash(seed)};
    ;
    new_view_message.old_view_number = RandomInteger<ViewNumber>(0, 256, generator);

    std::vector<std::uint8_t> random_bytes(1024);
    GenerateRandomBytes(random_bytes);
    new_view_message.compressed_view_changes_used_to_enter_view = random_bytes;

    // And sign the message.
    new_view_message.signature = ecdsa::CreateSignature(new_view_message.GetMessageHash(),
                                                        our_private_keys.GetECDSAPrivateKey());

    // Broadcast this to all peers.
    message_sender.SendMessageToAllPeers(new_view_message);
  }

private:
  std::size_t seed;
  std::mt19937 generator;
};

}  // namespace byzantine_test
}  // namespace pbft
}  // namespace somnia
