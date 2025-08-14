#include "somnia/pbft/pbft_round.h"
#include "somnia/epoch/epoch_manager.h"

namespace somnia {
namespace pbft {

PbftRound::PbftRound(PbftNetworkDescriptor network_descriptor, ViewNumber view_number,
                     SequenceNumber sequence_number)
: network_descriptor{network_descriptor}
, view_number{view_number}
, sequence_number{sequence_number} {}

Optional<RequestBatchId> PbftRound::GetRequestBatchId() const {
  if (request_batch) {
    RequestBatchId request_batch_id;
    request_batch_id.network_descriptor = network_descriptor;
    request_batch_id.view_number = view_number;
    request_batch_id.sequence_number = sequence_number;
    request_batch_id.request_batch_hash = request_batch->request_batch_hash;
    return request_batch_id;
  } else {
    return std::nullopt;
  }
}

bool PbftRound::HasCommitted() const {
  // There are two situations where we can commit a round in our version of PBFT. There is a fast
  // path and a slow path.
  //
  // ## Fast path
  //
  // If nodes representing 3f + 1 votes, i.e. all votes, have sent us a `PrepareMessage`, then
  // we consider we've received a `PrepareMessage` from 2f + 1 non-Byzantine votes. If we then need
  // to change views, we will receive view change messages representing 2f + 1 votes, including f +
  // 1 non-Byzantine votes. As non-Byzantine nodes then include all proposed request batches that
  // they have received as part of their view change message, we expect to receive f + 1
  // pre-prepares votes for this request batch, from non-Byzantine nodes, during the view change.
  // This is enough to know there is a majority when entering the new view.
  //
  // We can therefore safely commit when we receive 3f + 1 `PrepareMessage` votes, as we know that
  // the same request batch will get reproposed in the new view.
  //
  // ## Slow path
  //
  // If we don't get 3f + 1 `PrepareMessage` votes, but instead get 2f + 1 `CommitMessage` votes, we
  // know that non-Byzantine nodes representing f + 1 votes have themselves observed a
  // `PartialPrepareQuorumCertificate`. These are included in view change messages, so if we receive
  // view change messages representing 2f + 1 votes, then at least one non-Byzantine node will be
  // part of that set, and will have observed a `PartialPrepareQuorumCertificate`. The same request
  // batch is therefore guaranteed to get reproposed in the new view, so it is safe to commit.
  return request_batch && (commit_quorum_certificate || full_prepare_quorum_certificate);
}

void PbftRound::ReceivedPrepareMessage(TransientState& transient_state, PrepareMessage message) {
  if (transient_state.received_prepare_messages.count(message.signature.signer)) {
    // We have already received a prepare message from this replica.
    return;
  }

  // Add this message into our received prepare messages for this round.
  transient_state.received_prepare_messages[message.signature.signer] = message;
}

void PbftRound::ReceivedCommitMessage(TransientState& transient_state, CommitMessage message) {
  if (transient_state.received_commit_messages.count(message.signature.signer)) {
    // We have already received a commit message from this replica.
    return;
  }

  // Add this message into our received commit messages for this round.
  transient_state.received_commit_messages[message.signature.signer] = message;
}

void PbftRound::TryBuildPrepareQuorumCertificates(TransientState& transient_state,
                                                  const EpochData& epoch_data) {
  RELEASE_ASSERT(!full_prepare_quorum_certificate);

  if (!request_batch) {
    // We have not received the request batch yet.
    return;
  }

  std::uint64_t sum_of_sender_votes = 0;
  for (const auto& [sender, _] : transient_state.received_prepare_messages) {
    sum_of_sender_votes += epoch_data.GetNumVotes(sender);
  }

  // See if the prepare messages we've received have enough voting weight for a new prepare
  // certificate.
  if (sum_of_sender_votes < kTwoFPlusOneVotes) {
    // We don't have enough messages for a partial or full certificate yet.
    return;
  }

  if (partial_prepare_quorum_certificate && sum_of_sender_votes < kTotalCommitteeVotes) {
    // We already have a partial certificate, and we don't have enough votes (3f + 1) for a full
    // certificate.
    return;
  }

  // Check for any messages which are for a different request batch then we have received.
  {
    std::vector<Address> messages_to_remove;
    for (const auto& [sender, message] : transient_state.received_prepare_messages) {
      DEBUG_ASSERT(GetRequestBatchId());
      if (message.request_batch_id.request_batch_hash != GetRequestBatchId()->request_batch_hash) {
        // This message is for a different request batch.
        messages_to_remove.emplace_back(sender);
      }
    }

    if (!messages_to_remove.empty()) {
      // We have to remove some of the messages. Remove them and then try again.
      for (const Address& sender : messages_to_remove) {
        transient_state.received_prepare_messages.erase(sender);
      }
      TryBuildPrepareQuorumCertificates(transient_state, epoch_data);
      return;
    }
  }

  // We have enough matching prepare messages for a new signature. Validate them by creating a
  // quorum certificate.
  std::vector<PartialSignature> signatures;
  for (const auto& [_, message] : transient_state.received_prepare_messages) {
    signatures.emplace_back(message.signature);
  }
  std::vector<Address> invalid_signatures;
  Optional<QuorumSignature> quorum_signature =
      QuorumSignature::CreateQuorumSignatureFromUnvalidatedSignatures(
          epoch_data, transient_state.received_prepare_messages.begin()->second.GetMessageHash(),
          signatures, invalid_signatures);
  if (invalid_signatures.size() > 0) {
    // One of the message signatures was invalid. Remove the invalid ones and try again.
    for (const Address& invalid_signer : invalid_signatures) {
      transient_state.received_prepare_messages.erase(invalid_signer);
    }
    TryBuildPrepareQuorumCertificates(transient_state, epoch_data);
    return;
  }
  RELEASE_ASSERT(quorum_signature);

  std::uint64_t sum_of_votes = 0;
  for (const PartialSignature& signature : signatures) {
    sum_of_votes += epoch_data.GetNumVotes(signature.signer);
  }
  RELEASE_ASSERT(sum_of_votes >= kTwoFPlusOneVotes);

  partial_prepare_quorum_certificate.emplace();
  partial_prepare_quorum_certificate->request_batch_id = *GetRequestBatchId();
  partial_prepare_quorum_certificate->quorum_signature = *quorum_signature;

  if (sum_of_votes == kTotalCommitteeVotes) {
    // This is 3f + 1 votes - enough for the full certificate.
    full_prepare_quorum_certificate.emplace();
    full_prepare_quorum_certificate->request_batch_id = *GetRequestBatchId();
    full_prepare_quorum_certificate->quorum_signature = *quorum_signature;
  }
}

void PbftRound::TryBuildCommitQuorumCertificate(TransientState& transient_state,
                                                const EpochData& epoch_data) {
  RELEASE_ASSERT(!commit_quorum_certificate);

  if (!request_batch) {
    // We have not received the request batch yet.
    return;
  }

  // Calculate the sum of the voting weights of everyone who's sent a commit message.
  auto sum_sender_votes = [&]() {
    std::uint64_t sum_of_votes = 0;
    for (const auto& [address, _] : transient_state.received_commit_messages) {
      sum_of_votes += epoch_data.GetNumVotes(address);
    }
    return sum_of_votes;
  };

  // See if the commit messages we've received have enough voting weight for a certificate.
  if (sum_sender_votes() < kTwoFPlusOneVotes) {
    // We don't have enough messages yet.
    return;
  }

  // Remove any messages which are for a different request batch than the one we've received.
  {
    std::vector<Address> messages_to_remove;
    for (const auto& [sender, message] : transient_state.received_commit_messages) {
      DEBUG_ASSERT(GetRequestBatchId());
      if (message.request_batch_id.request_batch_hash != GetRequestBatchId()->request_batch_hash) {
        messages_to_remove.emplace_back(sender);
      }
    }

    for (const Address& sender : messages_to_remove) {
      transient_state.received_commit_messages.erase(sender);
    }
  }

  // Then see if the remaining commit messages still have enough voting weight.
  if (sum_sender_votes() < kTwoFPlusOneVotes) {
    // We don't have enough messages any more.
    return;
  }

  // We have enough commit messages. Validate them by creating a quorum certificate.
  std::vector<PartialSignature> signatures;
  for (const auto& [_, message] : transient_state.received_commit_messages) {
    signatures.emplace_back(message.signature);
  }
  std::vector<Address> invalid_signatures;
  Optional<QuorumSignature> quorum_signature =
      QuorumSignature::CreateQuorumSignatureFromUnvalidatedSignatures(
          epoch_data, transient_state.received_commit_messages.begin()->second.GetMessageHash(),
          signatures, invalid_signatures);
  if (invalid_signatures.size() > 0) {
    // One of the message signatures was invalid. Remove the invalid ones.
    for (const Address& invalid_signer : invalid_signatures) {
      transient_state.received_commit_messages.erase(invalid_signer);
    }
  }

  if (!quorum_signature) {
    // We don't have enough valid messages yet.
    return;
  }

  // We now have a quorum signature which proves that nodes representing
  // 2f + 1 votes have signed a `CommitMessage` for this request batch ID.
  // (That lets us deduce that nodes representing f + 1 votes have a
  // `PartialPrepareQuorumCertificate` for this round.)
  // Use this to build a commitment certificate.
  commit_quorum_certificate.emplace();
  commit_quorum_certificate->request_batch_id = *GetRequestBatchId();
  commit_quorum_certificate->quorum_signature = *quorum_signature;
}

}  // namespace pbft
}  // namespace somnia