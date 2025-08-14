#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_types.h"
#include "somnia/protocol/protocol_outgoing_router.h"

namespace somnia {
namespace pbft {

// During normal operation of PBFT (i.e. not during a view change), each request batch is assigned a
// sequence number by the leader of the current view. The leader then initiates a `PbftRound` by
// sending a `PrePrepareMessage`.
//
// The round then continues through a series of phases, following the algorithm in the PBFT paper.
//
// The `PbftRound` class tracks the information on a replica for a particular round, including all
// received messages, request batches, etc.
struct PbftRound {
  // This is state which is kept in memory and not persisted across node restarts. This is because
  // the state changes frequently and is not required to restart the PBFT node.
  struct TransientState {
    // These messages have not been validated.
    OrderedMap<Address, PrepareMessage> received_prepare_messages;
    OrderedMap<Address, CommitMessage> received_commit_messages;
  };

  PbftNetworkDescriptor network_descriptor;
  ViewNumber view_number;
  SequenceNumber sequence_number;
  // This is the request batch that has been received for this round.
  Optional<RequestBatch> request_batch;
  // If true, the round manager should locally set `request_batch` to the no-op request batch, as
  // soon as it has the sequence commitment.
  bool needs_noop_request_batch = false;
  // If true, the round manager will not ensure the timestamp is reasonable when choosing whether to
  // vote or not. This is the case when re-preparing rounds during a view change, as the rounds may
  // be from some time ago. This is safe, as the round will only be re-prepared if it was voted on
  // in its original view by 2f + 1 votes, so its timestamp must have been correct at the time.
  bool skip_timestamp_validation = false;
  // These are the certificates that may or may not have been received for each round.
  Optional<PartialPrepareQuorumCertificate> partial_prepare_quorum_certificate;
  Optional<FullPrepareQuorumCertificate> full_prepare_quorum_certificate;
  // We can commit if this is ever present, even if our view has timed out.
  Optional<CommitQuorumCertificate> commit_quorum_certificate;
  bool has_sent_prepare_message = false;
  bool has_sent_commit_message = false;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, view_number, sequence_number, request_batch,
                             needs_noop_request_batch, skip_timestamp_validation,
                             partial_prepare_quorum_certificate, full_prepare_quorum_certificate,
                             commit_quorum_certificate, has_sent_prepare_message,
                             has_sent_commit_message);
  }

public:
  // We need the default constructor so that we can smash deserialise the struct (and smash can
  // default initialise missing fields).
  PbftRound() = default;
  PbftRound(PbftNetworkDescriptor network_descriptor, ViewNumber view_number,
            SequenceNumber sequence_number);

  Optional<RequestBatchId> GetRequestBatchId() const;
  bool HasCommitted() const;
  void ReceivedPrepareMessage(TransientState& transient_state, PrepareMessage message);
  void ReceivedCommitMessage(TransientState& transient_state, CommitMessage message);
  void TryBuildPrepareQuorumCertificates(TransientState& transient_state,
                                         const EpochData& epoch_data);
  void TryBuildCommitQuorumCertificate(TransientState& transient_state,
                                       const EpochData& epoch_data);
};

}  // namespace pbft
}  // namespace somnia