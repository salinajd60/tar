#include "somnia/pbft/pbft_checkpoint_manager.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_view_manager.h"

namespace somnia {
namespace pbft {

inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftNumCommittedRounds{
    "pbft_num_committed_rounds"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftNumCommittedRequests{
    "pbft_num_committed_requests"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kPbftNumCommittedWithFastPath{
    "pbft_num_committed_with_fast_path"};

PbftCheckpointManager::PbftCheckpointManager(PbftNodeContext& context)
: parameters{context.parameters}
, network_setup{context.network_setup}
, our_private_keys{context.our_private_keys}
, persistent_state{context.persistent_state}
, message_sender{context.message_sender}
, epoch_data{context.epoch_data} {}

void PbftCheckpointManager::Initialise(
    PbftRoundManager& in_round_manager, PbftViewManager& in_view_manager,
    PbftCommittedRequestBatchManager& in_committed_request_batch_manager) {
  DEBUG_ASSERT(!is_initialised);
  is_initialised = true;
  round_manager = &in_round_manager;
  view_manager = &in_view_manager;
  committed_request_batch_manager = &in_committed_request_batch_manager;
}

void PbftCheckpointManager::ObserveCheckpointQuorumCertificate(
    const CheckpointQuorumCertificate& checkpoint_certificate) {
  if (checkpoint_certificate.sequence_number >= network_setup.total_num_request_batches) {
    // This sequence number is too high for this network. Drop the message.
    return;
  }

  if (last_checkpointed_sequence_number &&
      *last_checkpointed_sequence_number >= checkpoint_certificate.sequence_number) {
    // We have already checkpointed this checkpoint locally.
    return;
  }

  if (!ShouldCheckpointSequenceNumber(checkpoint_certificate.sequence_number)) {
    // We should not be checkpointing this sequence number.
    return;
  }

  // Validate this certificate.
  if (!checkpoint_certificate.Verify(epoch_data)) {
    return;
  }

  // Use this checkpoint certificate to checkpoint up to this sequence number.
  PbftPersistentState::CheckpointState& checkpoint =
      GetCheckpointData(checkpoint_certificate.sequence_number);
  checkpoint.cumulative_request_batch_hash = checkpoint_certificate.cumulative_request_batch_hash;
  checkpoint.checkpoint_quorum_certificate = checkpoint_certificate;
  RequestBatchCheckpointed(checkpoint);
}

void PbftCheckpointManager::ReceivedCheckpointMessage(CheckpointMessage message) {
  if (message.sequence_number >= network_setup.total_num_request_batches) {
    // This sequence number is too high for this network. Drop the message.
    return;
  }

  if (!ShouldCheckpointSequenceNumber(message.sequence_number)) {
    // We should not be checkpointing this sequence number.
    return;
  }

  PbftPersistentState::CheckpointState& checkpoint = GetCheckpointData(message.sequence_number);

  if (!epoch_data.IsInCommittee(message.signature.signer)) {
    // This replica is not in the current epoch.
    return;
  }

  if (checkpoint.received_checkpoint_messages.count(message.signature.signer)) {
    // We have already received a signature from this node, but these have not been validated, so we
    // must only store a correct signature.
    const CheckpointMessage& existing_message =
        checkpoint.received_checkpoint_messages.at(message.signature.signer);
    if (existing_message.signature.signature == message.signature.signature) {
      // We already have this identical signature.
      return;
    }

    // This is a different signature to the one we have stored from the same sender, and we must
    // choose the correct one (if any). Validate this new signature.
    if (!bls::pop::VerifySignature(
            epoch_data.GetValidator(message.signature.signer).public_keys.GetBLSPublicKey(),
            message.GetMessageHash(), message.signature.signature)) {
      // This new signature is invalid. Drop it.
      return;
    }

    // This new signature is valid. Replace the one we have below.
  }

  checkpoint.received_checkpoint_messages.emplace(message.signature.signer, message);
}

SequenceNumber PbftCheckpointManager::GetFirstNonCheckpointedSequenceNumber() const {
  if (last_checkpointed_sequence_number) {
    return *last_checkpointed_sequence_number + 1;
  } else {
    return 0;
  }
}

Optional<CheckpointQuorumCertificate> PbftCheckpointManager::GetLatestCheckpointCertificate() {
  if (!last_checkpointed_sequence_number) {
    // We have not checkpointed any sequence number yet.
    return std::nullopt;
  }

  const PbftPersistentState::CheckpointState& checkpoint =
      GetCheckpointData(*last_checkpointed_sequence_number);
  RELEASE_ASSERT(checkpoint.checkpoint_quorum_certificate);
  return *checkpoint.checkpoint_quorum_certificate;
}

void PbftCheckpointManager::Tick(RealClock::time_point now) {
  // The Checkpoint Manager must be initialised before use.
  DEBUG_ASSERT(is_initialised);

  current_time = now;

  // Tick every checkpoint, since our last checkpointed request batch.
  for (SequenceNumber sequence_number = GetFirstNonCheckpointedSequenceNumber();;
       sequence_number++) {
    if (!ShouldCheckpointSequenceNumber(sequence_number)) {
      // We should not be checkpointing this sequence number.
      continue;
    }

    if (!persistent_state.HasSequenceState(sequence_number)) {
      // This sequence has no state yet.
      break;
    }

    auto& checkpoint = GetCheckpointData(sequence_number);

    // Try and send a checkpoint message for this checkpoint.
    TrySendCheckpointMessage(checkpoint);

    if (checkpoint.checkpoint_quorum_certificate) {
      // This persistent checkpoint already has a checkpoint certificate. Observe it to load it
      // locally.
      ObserveCheckpointQuorumCertificate(*checkpoint.checkpoint_quorum_certificate);
    } else {
      // We do not have a checkpoint certificate. Try and build one.
      TryBuildCheckpointQuorumCertificate(checkpoint);
    }
  }

  // See if we can notify the committed request batch manager of any more committed request batches.
  while (next_sequence_number_to_commit_to_commit_manager <
         network_setup.total_num_request_batches) {
    Optional<PbftRound&> committed_round = round_manager->GetHighestRoundWhere(
        next_sequence_number_to_commit_to_commit_manager,
        [](const PbftRound& round) { return round.HasCommitted(); });
    if (!committed_round) {
      // This sequence number has not committed yet.
      break;
    }

    PbftPersistentState::CheckpointState& checkpoint =
        GetCheckpointData(next_sequence_number_to_commit_to_commit_manager);
    // Create the cumulative request batch hash.
    TryFillCumulativeRequestBatchHash(checkpoint);
    // This must succeed, as we have committed or checkpointed all previous request batches.
    RELEASE_ASSERT(checkpoint.cumulative_request_batch_hash);

    // Notify the committed request batch manager that this request batch has committed.
    RELEASE_ASSERT(committed_round->request_batch);
    committed_request_batch_manager->RequestBatchCommitted(
        *committed_round->request_batch, *checkpoint.cumulative_request_batch_hash);

    // Notify the view manager that this sequence number was committed, so that it can stop the
    // timer for this round.
    view_manager->SequenceNumberCommitted(committed_round->request_batch->sequence_number);

    next_sequence_number_to_commit_to_commit_manager++;
    kPbftNumCommittedRounds.Increment();
    kPbftNumCommittedRequests.Increment(committed_round->request_batch->request_payloads.size());
    if (committed_round->full_prepare_quorum_certificate) {
      kPbftNumCommittedWithFastPath.Increment();
    }
  }

  // See if we should broadcast our latest checkpoint.
  TryBroadcastLatestCheckpointCertificate();
}

void PbftCheckpointManager::TryFillCumulativeRequestBatchHash(
    PbftPersistentState::CheckpointState& checkpoint) {
  if (checkpoint.cumulative_request_batch_hash) {
    // We already have the cumulative request batch hash.
    return;
  }

  Optional<PbftRound&> committed_round = round_manager->GetHighestRoundWhere(
      checkpoint.sequence_number, [](const PbftRound& round) { return round.HasCommitted(); });
  if (!committed_round) {
    // No round has committed at this sequence number.
    return;
  }

  Hash previous_round_cumulative_hash;
  if (checkpoint.sequence_number > 0) {
    // Load the previous cumulative hash from the previous sequence number.
    const PbftPersistentState::CheckpointState& previous_checkpoint =
        GetCheckpointData(checkpoint.sequence_number - 1);
    if (!previous_checkpoint.cumulative_request_batch_hash) {
      // The previous checkpoint does not have a cumulative request batch hash yet.
      return;
    }

    previous_round_cumulative_hash = *previous_checkpoint.cumulative_request_batch_hash;
  } else {
    // This is the first sequence number. Use the zero hash as the previous cumulative hash.
    previous_round_cumulative_hash = ZeroHash();
  }

  // We have committed this request batch, and all previous requests have committed too. Calculate
  // the updated cumulative request batch hash to include this request.
  RELEASE_ASSERT(committed_round->request_batch);
  checkpoint.cumulative_request_batch_hash = UpdateCumulativeRequestBatchHash(
      previous_round_cumulative_hash, committed_round->request_batch->request_batch_hash);
}

void PbftCheckpointManager::TrySendCheckpointMessage(
    PbftPersistentState::CheckpointState& checkpoint) {
  if (checkpoint.has_sent_checkpoint_message) {
    // We have already sent a checkpoint message.
    return;
  }

  if (!ShouldCheckpointSequenceNumber(checkpoint.sequence_number)) {
    // We should not be checkpointing this sequence number.
    return;
  }

  // Ensure we have a cumulative request batch hash.
  TryFillCumulativeRequestBatchHash(checkpoint);
  if (!checkpoint.cumulative_request_batch_hash) {
    // We could not create the cumulative request batch hash yet.
    return;
  }

  if (!epoch_data.IsInCommittee(our_private_keys.GetAddress())) {
    // We are not in this epoch, so should not send any consensus messages.
    return;
  }

  // Then build a checkpoint message for this sequence number.
  CheckpointMessage checkpoint_message;
  checkpoint_message.network_descriptor = network_setup.network_descriptor;
  checkpoint_message.sequence_number = checkpoint.sequence_number;
  checkpoint_message.cumulative_request_batch_hash = *checkpoint.cumulative_request_batch_hash;
  checkpoint_message.signature = PartialSignature::CreatePartialSignature(
      checkpoint_message.GetMessageHash(), our_private_keys);

  // Broadcast this message to all peers.
  message_sender.SendMessageToAllPeers(checkpoint_message);

  // And mark that we have sent this checkpoint message.
  checkpoint.has_sent_checkpoint_message = true;
}

bool PbftCheckpointManager::TryBuildCheckpointQuorumCertificate(
    PbftPersistentState::CheckpointState& checkpoint) {
  RELEASE_ASSERT(!checkpoint.checkpoint_quorum_certificate);

  if (!checkpoint.cumulative_request_batch_hash) {
    // We do not have a cumulative request batch hash for this sequence number yet.
    return false;
  }

  if (!ShouldCheckpointSequenceNumber(checkpoint.sequence_number)) {
    // We should not be checkpointing this sequence number.
    return false;
  }

  // Calculate the sum of the voting weights of everyone who's sent a checkpoint message.
  auto sum_sender_votes = [&]() {
    std::uint64_t sum_of_votes = 0;
    for (const auto& [sender, _] : checkpoint.received_checkpoint_messages) {
      sum_of_votes += epoch_data.GetNumVotes(sender);
    }
    return sum_of_votes;
  };

  // See if the checkpoint messages we've received have enough voting weight to checkpoint.
  if (sum_sender_votes() < kTwoFPlusOneVotes) {
    // We don't have enough messages yet.
    return false;
  }

  // Remove any messages which are for a different cumulative request batch.
  {
    std::vector<Address> messages_to_remove;
    for (const auto& [sender, message] : checkpoint.received_checkpoint_messages) {
      if (message.cumulative_request_batch_hash != *checkpoint.cumulative_request_batch_hash) {
        // This message is for a different cumulative request batch hash.
        messages_to_remove.emplace_back(sender);
      }
    }

    for (const Address& sender : messages_to_remove) {
      checkpoint.received_checkpoint_messages.erase(sender);
    }
  }

  // Then see if the remaining checkpoint messages still have enough voting weight.
  if (sum_sender_votes() < kTwoFPlusOneVotes) {
    // We don't have enough messages any more.
    return false;
  }

  // We have enough checkpoint messages. Validate them by creating a quorum certificate.
  std::vector<PartialSignature> signatures;
  for (const auto& [_, message] : checkpoint.received_checkpoint_messages) {
    signatures.emplace_back(message.signature);
  }
  std::vector<Address> invalid_signatures;
  Optional<QuorumSignature> quorum_signature =
      QuorumSignature::CreateQuorumSignatureFromUnvalidatedSignatures(
          epoch_data, checkpoint.received_checkpoint_messages.begin()->second.GetMessageHash(),
          signatures, invalid_signatures);
  if (invalid_signatures.size() > 0) {
    // At least one of the message signatures was invalid. Remove the invalid ones.
    for (const Address& invalid_signer : invalid_signatures) {
      checkpoint.received_checkpoint_messages.erase(invalid_signer);
    }
  }

  if (!quorum_signature) {
    // We don't have enough valid messages yet.
    return false;
  }

  // We now have a quorum signature which proves that 2f + 1 of the epoch's votes have observed a
  // `CommitQuorumCertificate` or a `FullPrepareQuorumCertificate` (and have therefore committed the
  // request batch). Use this to build a checkpoint certificate.
  checkpoint.checkpoint_quorum_certificate.emplace();
  checkpoint.checkpoint_quorum_certificate->network_descriptor = network_setup.network_descriptor;
  checkpoint.checkpoint_quorum_certificate->sequence_number = checkpoint.sequence_number;
  checkpoint.checkpoint_quorum_certificate->cumulative_request_batch_hash =
      *checkpoint.cumulative_request_batch_hash;
  checkpoint.checkpoint_quorum_certificate->quorum_signature = *quorum_signature;

  // And mark that this request batch has been checkpointed.
  RequestBatchCheckpointed(checkpoint);
  return true;
}

void PbftCheckpointManager::RequestBatchCheckpointed(
    PbftPersistentState::CheckpointState& checkpoint) {
  RELEASE_ASSERT(checkpoint.checkpoint_quorum_certificate);
  RELEASE_ASSERT(checkpoint.cumulative_request_batch_hash);
  RELEASE_ASSERT(!last_checkpointed_sequence_number ||
                 checkpoint.sequence_number > *last_checkpointed_sequence_number);
  last_checkpointed_sequence_number = checkpoint.sequence_number;

  if (checkpoint.sequence_number >= next_sequence_number_to_commit_to_commit_manager) {
    // We are checkpointing a request batch which we have not yet locally committed.
    //
    // Now that this request batch is checkpointed, we know that all request batches before it
    // have been committed. See if we locally have every request batch between our last committed
    // request batch, and this checkpointed request batch. If so, we should locally commit those
    // request batches instead of skipping them.
    bool must_skip_to_request_batch = false;
    Hash rolling_cumulative_request_hash;
    if (next_sequence_number_to_commit_to_commit_manager > 0) {
      // We have already committed some round to the commit manager, so start from the cumulative
      // hash of our last send round.
      const Optional<Hash>& cumulative_hash_for_last_committed_round =
          GetCheckpointData(next_sequence_number_to_commit_to_commit_manager - 1)
              .cumulative_request_batch_hash;

      RELEASE_ASSERT(cumulative_hash_for_last_committed_round);
      rolling_cumulative_request_hash = *cumulative_hash_for_last_committed_round;
    } else {
      // We have not committed any round to the commit manager yet, so the cumulative hash starts
      // from the zero hash.
      rolling_cumulative_request_hash = ZeroHash();
    }

    // Then see if we have a local request batch for every intermediate sequence number.
    UnorderedMap<SequenceNumber, Hash> cumulative_hashes_for_each_request_batch;
    for (SequenceNumber sequence_number = next_sequence_number_to_commit_to_commit_manager;
         sequence_number <= checkpoint.sequence_number; sequence_number++) {
      // Find the most recent round which has a request batch.
      Optional<PbftRound&> round_with_request_batch = round_manager->GetHighestRoundWhere(
          sequence_number, [](const PbftRound& round) { return round.request_batch.has_value(); });
      if (!round_with_request_batch) {
        // We have not received a proposal for this sequence number, and therefore we must skip to
        // the checkpointed request batch.
        must_skip_to_request_batch = true;
        break;
      }

      // Update our rolling cumulative request hash to include this request batch.
      RELEASE_ASSERT(round_with_request_batch->request_batch);
      rolling_cumulative_request_hash = UpdateCumulativeRequestBatchHash(
          rolling_cumulative_request_hash,
          round_with_request_batch->request_batch->request_batch_hash);
      cumulative_hashes_for_each_request_batch.emplace(sequence_number,
                                                       rolling_cumulative_request_hash);
    }

    // We must end up with the checkpointed cumulative request batch hash. If we haven't, we locally
    // have an incorrect request batch, and must therefore skip to this request batch instead of
    // committing them.
    if (!must_skip_to_request_batch &&
        rolling_cumulative_request_hash !=
            checkpoint.checkpoint_quorum_certificate->cumulative_request_batch_hash) {
      must_skip_to_request_batch = true;
    }

    if (must_skip_to_request_batch) {
      // Skip to the checkpointed request batch, as we don't have the right request batches between
      // our last committed request batch and this checkpoint.
      RELEASE_ASSERT(checkpoint.cumulative_request_batch_hash);
      committed_request_batch_manager->SkipToRequestBatch(
          checkpoint.sequence_number, *checkpoint.cumulative_request_batch_hash);

      // And only commit request batches from there.
      next_sequence_number_to_commit_to_commit_manager = checkpoint.sequence_number + 1;
    } else {
      // Locally commit all request batches between our last committed request batch and this
      // checkpoint.
      for (SequenceNumber sequence_number = next_sequence_number_to_commit_to_commit_manager;
           sequence_number <= checkpoint.sequence_number; sequence_number++) {
        Optional<PbftRound&> round_with_request_batch =
            round_manager->GetHighestRoundWhere(sequence_number, [](const PbftRound& round) {
              return round.request_batch.has_value();
            });
        RELEASE_ASSERT(round_with_request_batch);

        // Set the cumulative request batch hash on this checkpoint, which we calculated above.
        GetCheckpointData(sequence_number).cumulative_request_batch_hash =
            cumulative_hashes_for_each_request_batch.at(sequence_number);

        // Notify the committed request batch manager that we have committed this request batch.
        committed_request_batch_manager->RequestBatchCommitted(
            *round_with_request_batch->request_batch,
            *GetCheckpointData(sequence_number).cumulative_request_batch_hash);

        // Notify the view manager that this sequence number was committed, so that it can stop the
        // timer for this round.
        view_manager->SequenceNumberCommitted(
            round_with_request_batch->request_batch->sequence_number);

        next_sequence_number_to_commit_to_commit_manager++;
      }
      RELEASE_ASSERT(next_sequence_number_to_commit_to_commit_manager ==
                     checkpoint.sequence_number + 1);
    }
  }

  // Free all rounds up to but not including the checkpointed round.
  round_manager->FreeAllRoundsBelowSequenceNumber(checkpoint.sequence_number);

  if (checkpoint.sequence_number + 1 == network_setup.total_num_request_batches) {
    // This is the checkpoint for the last request batch.
    committed_request_batch_manager->ReceivedFinalCheckpointCertificate(
        *checkpoint.checkpoint_quorum_certificate);
  }

  spdlog::debug("Sequence number {} has been checkpointed on {}.", checkpoint.sequence_number,
                AddressToHexString(our_private_keys.GetAddress()));
}

void PbftCheckpointManager::TryBroadcastLatestCheckpointCertificate() {
  if (current_time < next_checkpoint_broadcast_time) {
    // No need to broadcast the latest checkpoint yet.
    return;
  }

  if (!epoch_data.IsInCommittee(our_private_keys.GetAddress())) {
    // We are not in this epoch, so should not send any consensus messages.
    return;
  }

  if (!last_checkpointed_sequence_number) {
    // We have not checkpointed any sequence number yet.
    return;
  }

  // Broadcast our latest checkpoint to all peers.
  PbftPersistentState::CheckpointState& latest_checkpoint =
      GetCheckpointData(*last_checkpointed_sequence_number);
  RELEASE_ASSERT(latest_checkpoint.checkpoint_quorum_certificate);
  message_sender.SendMessageToAllPeers(*latest_checkpoint.checkpoint_quorum_certificate);

  // And update the broadcast timer.
  next_checkpoint_broadcast_time =
      current_time + parameters.local_parameters.checkpoint_broadcast_interval;
  spdlog::debug("Broadcasting latest PBFT checkpoint for network {} sequence number {}",
                network_setup.network_descriptor.pbft_network_id,
                latest_checkpoint.sequence_number);
}

PbftPersistentState::CheckpointState&
PbftCheckpointManager::GetCheckpointData(SequenceNumber sequence_number) {
  return persistent_state.GetOrCreateSequenceState(sequence_number).checkpoint_state;
}

bool PbftCheckpointManager::ShouldCheckpointSequenceNumber(SequenceNumber sequence_number) const {
  if (sequence_number + 1 == network_setup.total_num_request_batches) {
    // We always checkpoint the last sequence number.
    return true;
  }

  return sequence_number % parameters.protocol_parameters.checkpoint_request_batch_interval == 0;
}

}  // namespace pbft
}  // namespace somnia