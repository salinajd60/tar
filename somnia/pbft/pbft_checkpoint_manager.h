#pragma once

#include "pbft_committed_request_batch_manager.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_round_manager.h"

namespace somnia {
namespace pbft {

// Once a request batch gets committed, and all previous request batches have also been committed,
// the request batch's sequence number is ready to be "checkpointed".
//
// A checkpoint contains a `cumulative_request_batch_hash`, which is the recursive hash of all
// request batches, in order, since genesis. This means that given a single checkpoint certificate
// (a signature of a particular `cumulative_request_batch_hash` that represents 2f + 1 votes),
// anybody can verify the exact sequence of request batches that have been committed since genesis.
//
// The `PbftCheckpointManager` is responsible for:
// * Calculating the `cumulative_request_batch_hash` when new request batches are committed.
// * Signing and broadcasting their own `CheckpointMessage` when they have committed a new
//   `cumulative_request_batch_hash`.
// * Collecting `CheckpointMessage`s from other replicas, and building
//   `CheckpointQuorumCertificate`s which are an aggregate signature representing 2f + 1 votes for a
//   particular checkpoint.
// * Observing `CheckpointQuorumCertificate`s from other peers, and if they are valid using them to
//   update to a later checkpoint than we locally have.
// * Notifying the `PbftInterface` when new request batches are committed, and ensuring that the
//   interface is called in the correct order, with the correct `cumulative_request_batch_hash`.
// * Notifying the `PbftInterface` when we need to "skip" some request batches due to checkpointing
//   a sequence number later than we have locally committed.
struct PbftCheckpointManager {
  PbftCheckpointManager(PbftNodeContext& context);
  void Initialise(struct PbftRoundManager& round_manager, struct PbftViewManager& view_manager,
                  struct PbftCommittedRequestBatchManager& committed_request_batch_manager);

  virtual ~PbftCheckpointManager() = default;

  NON_COPYABLE_OR_MOVABLE(PbftCheckpointManager);

  void
  ObserveCheckpointQuorumCertificate(const CheckpointQuorumCertificate& checkpoint_certificate);
  void ReceivedCheckpointMessage(CheckpointMessage message);
  SequenceNumber GetFirstNonCheckpointedSequenceNumber() const;
  Optional<CheckpointQuorumCertificate> GetLatestCheckpointCertificate();
  void Tick(RealClock::time_point now);

protected:
  virtual void TrySendCheckpointMessage(PbftPersistentState::CheckpointState& checkpoint);

  PbftParameters parameters;
  PbftNetworkSetup network_setup;
  crypto::PrivateKeys our_private_keys;
  struct PbftRoundManager* round_manager = nullptr;
  struct PbftViewManager* view_manager = nullptr;
  struct PbftCommittedRequestBatchManager* committed_request_batch_manager = nullptr;
  PbftPersistentState& persistent_state;
  PbftMessageSender& message_sender;
  EpochData epoch_data;
  RealClock::time_point current_time{};
  Optional<SequenceNumber> last_checkpointed_sequence_number;
  SequenceNumber next_sequence_number_to_commit_to_commit_manager = 0;
  RealClock::time_point next_checkpoint_broadcast_time = {};
  bool is_initialised = false;

  void TryFillCumulativeRequestBatchHash(PbftPersistentState::CheckpointState& checkpoint);
  bool TryBuildCheckpointQuorumCertificate(PbftPersistentState::CheckpointState& checkpoint);
  void RequestBatchCheckpointed(PbftPersistentState::CheckpointState& checkpoint);
  void TryBroadcastLatestCheckpointCertificate();
  PbftPersistentState::CheckpointState& GetCheckpointData(SequenceNumber sequence_number);
  bool ShouldCheckpointSequenceNumber(SequenceNumber sequence_number) const;
};

}  // namespace pbft
}  // namespace somnia