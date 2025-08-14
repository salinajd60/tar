#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/compression.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_parameters.h"
#include "somnia/protocol/protocol_outgoing_router.h"
#include "somnia/protocol/resource_system.h"

namespace somnia {
namespace pbft {

// PBFT operates in views, where there is a single leader per view. When the leader stops
// responding, there is a view change to a different leader.
using ViewNumber = std::uint64_t;

inline Hash UpdateCumulativeRequestBatchHash(const Hash& cumulative_request_batch_hash,
                                             const Hash& request_batch_hash) {
  return smash::HashCombine(cumulative_request_batch_hash, request_batch_hash);
}

// This is the request data which a node submits for consensus. It contains an opaque string of
// bytes.
struct RequestPayload {
  Hash payload_hash;
  std::vector<std::uint8_t> data;

  auto CollectProperties() const {
    return smash::Properties(payload_hash, data);
  }

  Hash CalculatePayloadHash() const {
    return BLAKE3::HashData(data);
  }
};

// `RequestPayload`s are sent to the leader of the current view, who collects them into a batch,
// assigns them a sequence number, at which point it becomes a `RequestBatch` object. This is the
// object which nodes then run the PBFT rounds on. The leader also includes a timestamp for the
// request batch, and other replicas will only approve this request batch if it is close enough to
// their local time.
struct RequestBatch {
  Hash request_batch_hash;
  PbftNetworkDescriptor network_descriptor;
  SequenceNumber sequence_number;
  // This is an arbitrary commitment that nodes make via calls to `AddSequenceCommitment`. A node
  // voting for this request batch means they are also voting for this commitment.
  Hash sequence_commitment;
  UnixTimestampMillis timestamp;
  std::vector<RequestPayload> request_payloads;
  Address proposer_address;

  auto CollectProperties() const {
    return smash::Properties(request_batch_hash, network_descriptor, sequence_number,
                             sequence_commitment, timestamp, request_payloads, proposer_address);
  }

  static RequestBatch NoopRequestBatch(PbftNetworkDescriptor network_descriptor,
                                       SequenceNumber sequence_number, Hash sequence_commitment) {
    RequestBatch request_batch;
    request_batch.network_descriptor = network_descriptor;
    request_batch.sequence_number = sequence_number;
    request_batch.sequence_commitment = sequence_commitment;
    request_batch.timestamp = 0;
    request_batch.proposer_address = ZeroAddress();
    request_batch.request_batch_hash = request_batch.CalculateHash();
    return request_batch;
  }

  bool VerifyHashes() const {
    // Verify the batch hash itself.
    if (request_batch_hash != CalculateHash()) {
      return false;
    }

    // Verify each of the payload hashes.
    for (const auto& payload : request_payloads) {
      if (payload.payload_hash != payload.CalculatePayloadHash()) {
        return false;
      }
    }

    return true;
  }

  Hash CalculateHash() const {
    // Collect the hashes of all request payloads.
    std::vector<Hash> payload_hashes;
    for (const auto& payload : request_payloads) {
      payload_hashes.emplace_back(payload.payload_hash);
    }

    // Then hash these along with the header.
    return smash::HashMessage<"request_batch">(
        network_descriptor, sequence_number, sequence_commitment, timestamp, proposer_address,
        static_cast<std::uint64_t>(request_payloads.size()), payload_hashes);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "RequestBatch(request_batch_hash {} network_descriptor {} sequence_number {} "
        "sequence_commitment {} timestamp {} request_payloads {} proposer_address {})",
        request_batch_hash, network_descriptor, sequence_number, sequence_commitment, timestamp,
        request_payloads.size(), proposer_address);
  }
};

// This identifies a request batch in a particular view. It only includes the hash of the
// `RequestBatch` object instead of the full request batch data.
struct RequestBatchId {
  PbftNetworkDescriptor network_descriptor;
  ViewNumber view_number;
  SequenceNumber sequence_number;
  Hash request_batch_hash;

  auto CollectFixedProperties() const {
    return smash::FixedProperties(network_descriptor, view_number, sequence_number,
                                  request_batch_hash);
  }

  bool operator==(const RequestBatchId& other) const {
    return network_descriptor == other.network_descriptor && view_number == other.view_number &&
        sequence_number == other.sequence_number && request_batch_hash == other.request_batch_hash;
  }

  static RequestBatchId FromRequestBatch(const RequestBatch& request_batch,
                                         ViewNumber view_number) {
    RequestBatchId id;
    id.network_descriptor = request_batch.network_descriptor;
    id.view_number = view_number;
    id.sequence_number = request_batch.sequence_number;
    id.request_batch_hash = request_batch.request_batch_hash;
    return id;
  }
};

// When a node wants to submit a new request, it sends a `RequestMessage` to the leader of the
// current view, who will assign it a batch with a sequence number and start a PBFT round for it.
//
// If the request is not then executed within some timeout, the sending node will broadcast this
// message to all nodes in the network.
//
// Upon receipt of a `RequestMessage`, a node will then store the request, and if it has not been
// executed within some timeout, that node will timeout it's current view (as the leader is being
// unresponsive).
struct RequestMessage {
  PbftNetworkDescriptor network_descriptor;
  RequestPayload request;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, request);
  }
};

// When the leader has received a `RequestPayload`, assigned it a sequence number and made a
// `RequestBatch`, it then starts the PBFT round by broadcasting a `PrePrepareMessage`.
struct PrePrepareMessage {
  ViewNumber view_number;
  RequestBatch request_batch;
  ecdsa::Signature signature;

  auto CollectProperties() const {
    return smash::Properties(view_number, request_batch, signature);
  }

  Hash GetMessageHash() const {
    RequestBatchId request_batch_id;
    request_batch_id.network_descriptor = request_batch.network_descriptor;
    request_batch_id.view_number = view_number;
    request_batch_id.sequence_number = request_batch.sequence_number;
    request_batch_id.request_batch_hash = request_batch.request_batch_hash;
    return smash::HashMessage<"pre_prepare">(view_number, request_batch_id);
  }

  Optional<Address> ValidateAndGetSender() const {
    return ecdsa::RecoverAddressFromSignature(GetMessageHash(), signature);
  }
};

// When a node recevies a `PrePrepareMessage`, it validates the transaction, and if it approves will
// broadcast a `PrepareMessage` to all peers. The node will then lock this sequence number, in the
// given view, to the given request batch.
struct PrepareMessage {
  RequestBatchId request_batch_id;
  PartialSignature signature;

  auto CollectProperties() const {
    return smash::Properties(request_batch_id, signature);
  }

  Hash GetMessageHash() const {
    return smash::HashMessage<"prepare">(request_batch_id);
  }
};

// This proves that nodes representing 2f + 1 votes have signed a `PrepareMessage`
// (i.e. voted) for a round. i.e. They've agreed, in the given view, to placing
// the given request batch at the given sequence number.
struct PartialPrepareQuorumCertificate {
  RequestBatchId request_batch_id;
  QuorumSignature quorum_signature;

  auto CollectProperties() const {
    return smash::Properties(request_batch_id, quorum_signature);
  }

  bool Verify(const EpochData& epoch_data) const {
    return quorum_signature.Verify(epoch_data, GetMessageHash());
  }

  Hash GetMessageHash() const {
    PrepareMessage message;
    message.request_batch_id = request_batch_id;
    return message.GetMessageHash();
  }
};

// This proves that nodes representing 3f + 1 votes, i.e. every single node, have signed
// a `PrepareMessage` (i.e. voted) for a round. This is enough to commit the request
// batch to a sequence number, without requiring `CommitMessage`s.
struct FullPrepareQuorumCertificate {
  RequestBatchId request_batch_id;
  QuorumSignature quorum_signature;

  auto CollectProperties() const {
    return smash::Properties(request_batch_id, quorum_signature);
  }

  bool Verify(const EpochData& epoch_data) const {
    return quorum_signature.Verify(epoch_data, GetMessageHash(), kTotalCommitteeVotes);
  }

  Hash GetMessageHash() const {
    PrepareMessage message;
    message.request_batch_id = request_batch_id;
    return message.GetMessageHash();
  }
};

// Once a node receives `PrepareMessage`s representing 2f + 1 votes (and can therefore
// generate a `PartialPrepareQuorumCertificate`), it announces it by broadcasting a
// `CommitMessage`.
struct CommitMessage {
  RequestBatchId request_batch_id;
  PartialSignature signature;

  auto CollectProperties() const {
    return smash::Properties(request_batch_id, signature);
  }

  Hash GetMessageHash() const {
    return smash::HashMessage<"commit">(request_batch_id);
  }
};

// This proves that nodes representing 2f + 1 votes have signed a `CommitMessage` for a
// round. i.e. They've claimed to see a valid `PartialPrepareQuorumCertificate` for it.
// This is enough to commit the request batch to a sequence number.
struct CommitQuorumCertificate {
  RequestBatchId request_batch_id;
  QuorumSignature quorum_signature;

  auto CollectProperties() const {
    return smash::Properties(request_batch_id, quorum_signature);
  }

  Hash GetMessageHash() const {
    CommitMessage message;
    message.request_batch_id = request_batch_id;
    return message.GetMessageHash();
  }

  bool Verify(const EpochData& epoch_data) const {
    return quorum_signature.Verify(epoch_data, GetMessageHash());
  }
};

// When a node has committed a request batch, as well as committed all request batches with a lower
// sequence number, it broadcasts a `CheckpointMessage`, including the
// `cumulative_request_batch_hash` which is the recursive hash of all request batches since genesis,
// in order. This uniquely checkpoints every request batch ever made up to this sequence number.
struct CheckpointMessage {
  PbftNetworkDescriptor network_descriptor;
  SequenceNumber sequence_number;
  Hash cumulative_request_batch_hash;
  PartialSignature signature;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, sequence_number, cumulative_request_batch_hash,
                             signature);
  }

  Hash GetMessageHash() const {
    RequestBatchId request_batch_id;
    request_batch_id.network_descriptor = network_descriptor;
    request_batch_id.view_number = 0;
    request_batch_id.sequence_number = sequence_number;
    request_batch_id.request_batch_hash = cumulative_request_batch_hash;
    return smash::HashMessage<"checkpoint">(request_batch_id);
  }
};

// This proves that nodes representing 2f + 1 votes have locally committed up to and including this
// sequence number (and have therefore checkpointed this sequence number).
struct CheckpointQuorumCertificate {
  PbftNetworkDescriptor network_descriptor;
  SequenceNumber sequence_number;
  Hash cumulative_request_batch_hash;
  QuorumSignature quorum_signature;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, sequence_number, cumulative_request_batch_hash,
                             quorum_signature);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output,
                          "CheckpointQuorumCertificate(network_descriptor: {}, sequence_number: "
                          "{}, cumulative_request_batch_hash: {}, quorum_signature: {})",
                          network_descriptor, sequence_number, cumulative_request_batch_hash,
                          quorum_signature);
  }

  Hash GetMessageHash() const {
    CheckpointMessage message;
    message.network_descriptor = network_descriptor;
    message.sequence_number = sequence_number;
    message.cumulative_request_batch_hash = cumulative_request_batch_hash;
    return message.GetMessageHash();
  }

  bool Verify(const EpochData& epoch_data) const {
    return quorum_signature.Verify(epoch_data, GetMessageHash());
  }
};

// When a node decides to timeout its current view, it broadcasts a `BroadcastViewChangeMessage`
// to all peers, as well as sending a `LeaderViewChangeMessage` to the leader of the new view. When
// a node receives 2f + 1 `BroadcastViewChangeMessage` votes for the current view, it sets a timer
// until it receives a `NewViewMessage` from the leader of the next view.
struct BroadcastViewChangeMessage {
  PbftNetworkDescriptor network_descriptor;

  // This is the view number of the view which has timed out.
  ViewNumber old_view_number;

  // And a signature that says which node this message comes from.
  ecdsa::Signature signature;

  // If true, when a node receives this message and it has already entered this view, it should
  // respond with its `BroadcastViewChangeMessage`, so the sending node can gain enough of these
  // messages to start a new view timer.
  bool reply_if_already_entered_view;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, old_view_number, signature,
                             reply_if_already_entered_view);
  }

  Hash GetMessageHash() const {
    return smash::HashMessage<"broadcast_view">(network_descriptor, old_view_number);
  }

  Optional<Address> ValidateAndGetSender() const {
    return ecdsa::RecoverAddressFromSignature(GetMessageHash(), signature);
  }
};

// When a node times out their view, they share any certificates they have for local rounds, for all
// sequence numbers after their locally checkpointed sequence number.
//
// For each sequence number, they include the most "powerful" round they locally have, choosing the
// highest view number in a tie.
//
// The order of "powerfulness" of a round, from most to least, is:
// * A committed round, which has a `CommitQuorumCertificate` or a `FullPrepareQuorumCertificate`.
// * A prepared round, which has a `PartialPrepareQuorumCertificate`.
struct ViewChangeRoundCertificateData {
  ViewNumber view_number;
  RequestBatch request_batch;
  // Exactly one of these certificates must be set.
  Optional<PartialPrepareQuorumCertificate> partial_prepare_quorum_certificate;
  Optional<FullPrepareQuorumCertificate> full_prepare_quorum_certificate;
  Optional<CommitQuorumCertificate> commit_quorum_certificate;

  auto CollectProperties() const {
    return smash::Properties(view_number, request_batch, partial_prepare_quorum_certificate,
                             full_prepare_quorum_certificate, commit_quorum_certificate);
  }

  RequestBatchId GetRequestBatchId() const {
    RequestBatchId request_batch_id;
    request_batch_id.network_descriptor = request_batch.network_descriptor;
    request_batch_id.view_number = view_number;
    request_batch_id.sequence_number = request_batch.sequence_number;
    request_batch_id.request_batch_hash = request_batch.request_batch_hash;
    return request_batch_id;
  }

  bool HasCommitted() const {
    return full_prepare_quorum_certificate || commit_quorum_certificate;
  }

  Hash GetMessageHash() const {
    return smash::HashMessage<"view_change_round_data">(
        GetRequestBatchId(), partial_prepare_quorum_certificate.has_value(),
        full_prepare_quorum_certificate.has_value(), commit_quorum_certificate.has_value());
  }

  bool Verify(const EpochData& epoch_data) const {
    if (!request_batch.VerifyHashes()) {
      return false;
    }

    if (commit_quorum_certificate &&
        commit_quorum_certificate->request_batch_id != GetRequestBatchId()) {
      return false;
    }

    if (full_prepare_quorum_certificate &&
        full_prepare_quorum_certificate->request_batch_id != GetRequestBatchId()) {
      return false;
    }

    if (partial_prepare_quorum_certificate &&
        partial_prepare_quorum_certificate->request_batch_id != GetRequestBatchId()) {
      return false;
    }

    // We only expect one certificates.
    std::size_t num_certificates = (commit_quorum_certificate ? 1 : 0) +
        (full_prepare_quorum_certificate ? 1 : 0) + (partial_prepare_quorum_certificate ? 1 : 0);
    if (num_certificates != 1) {
      return false;
    }

    if (commit_quorum_certificate && !commit_quorum_certificate->Verify(epoch_data)) {
      return false;
    }

    if (full_prepare_quorum_certificate && !full_prepare_quorum_certificate->Verify(epoch_data)) {
      return false;
    }

    if (partial_prepare_quorum_certificate &&
        !partial_prepare_quorum_certificate->Verify(epoch_data)) {
      return false;
    }

    return true;
  }
};

// When a node decides to timeout their current view, they also send a `LeaderViewChangeMessage` to
// the leader of the next view, including information about their latest observed state. This state
// is required to know how to start the new view (see PBFT paper section 4.4).
struct LeaderViewChangeMessage {
  PbftNetworkDescriptor network_descriptor;

  // This is the view number of the view which has timed out.
  ViewNumber old_view_number;

  // This is the latest checkpoint which this node has observed, if any. Another node can use
  // the included certificate to directly checkpoint up to this request batch.
  Optional<CheckpointQuorumCertificate> latest_observed_checkpoint;

  // We then include a ViewChangeRoundCertificateData for each round with a certificate that we have
  // observed locally, above the latest observed checkpoint. For each sequence number, we choose the
  // view with the most "powerful" local round, described in ViewChangeRoundCertificateData.
  OrderedMap<SequenceNumber, ViewChangeRoundCertificateData> certificate_rounds_above_checkpointed;

  // If any sequence number above the latest observed checkpoint has been pre-prepared in a view
  // higher than that in certificate_rounds_above_checkpointed, we include it here.
  struct PrepreparedRound {
    ViewNumber view_number;
    RequestBatch request_batch;

    auto CollectProperties() const {
      return smash::Properties(view_number, request_batch);
    }
  };
  OrderedMap<SequenceNumber, PrepreparedRound> preprepared_rounds_above_checkpointed;

  // And a signature that says which node this message comes from.
  ecdsa::Signature signature;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, old_view_number, latest_observed_checkpoint,
                             certificate_rounds_above_checkpointed,
                             preprepared_rounds_above_checkpointed, signature);
  }

  Hash GetMessageHash() const {
    // Include the hash of the checkpoint we are including.
    Optional<Hash> latest_observed_checkpoint_hash;
    if (latest_observed_checkpoint) {
      latest_observed_checkpoint_hash = latest_observed_checkpoint->GetMessageHash();
    }

    // Include the hash of any included certificate round.
    std::vector<Hash> certificate_hashes;
    for (const auto& [sequence_number, round] : certificate_rounds_above_checkpointed) {
      certificate_hashes.emplace_back(round.GetMessageHash());
    }

    // Include the hash of any included preprepared round.
    std::vector<RequestBatchId> preprepared_rounds;
    for (const auto& [sequence_number, round] : preprepared_rounds_above_checkpointed) {
      RequestBatchId request_batch_id;
      request_batch_id.view_number = round.view_number;
      request_batch_id.network_descriptor = round.request_batch.network_descriptor;
      request_batch_id.sequence_number = round.request_batch.sequence_number;
      request_batch_id.request_batch_hash = round.request_batch.request_batch_hash;
      preprepared_rounds.emplace_back(request_batch_id);
    }

    return smash::HashMessage<"leader_view_change">(network_descriptor, old_view_number,
                                                    latest_observed_checkpoint_hash,
                                                    certificate_hashes, preprepared_rounds);
  }

  Optional<Address> ValidateAndGetSender() const {
    return ecdsa::RecoverAddressFromSignature(GetMessageHash(), signature);
  }
};

// When the leader of the new view receives view change messages representing 2f + 1 votes,
// it multicasts a NewViewMessage, which other nodes will use to enter the new view.
struct NewViewMessage {
  PbftNetworkDescriptor network_descriptor;
  ViewNumber old_view_number;
  // This is a serialised and compressed std::vector<LeaderViewChangeMessage>. We keep it serialised
  // so that we can avoid the heavy deserialisation if we don't need the message. The data is also
  // very compressable as most view messages are using the same data.
  std::vector<std::uint8_t> compressed_view_changes_used_to_enter_view;
  ecdsa::Signature signature;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, old_view_number,
                             compressed_view_changes_used_to_enter_view, signature);
  }

  void SetViewChangesUsedToEnterView(const std::vector<LeaderViewChangeMessage>& view_changes) {
    // Serialise the view changes.
    ByteSpanConst serialised_view_changes = smash::SerialiseToBuffer(view_changes);

    // And then compress them using a stateless Zstd compressor.
    ZstdCompression compressor{ZstdCompression::Mode::kStateless, {}};
    compressed_view_changes_used_to_enter_view.clear();
    compressor.Compress(serialised_view_changes, compressed_view_changes_used_to_enter_view);
  }

  Optional<std::vector<LeaderViewChangeMessage>> GetViewChangesUsedToEnterView() const {
    // Decompress the view change data.
    ZstdCompression compressor{ZstdCompression::Mode::kStateless, {}};
    std::vector<std::uint8_t> serialised_view_changes;
    compressor.Decompress(compressed_view_changes_used_to_enter_view, serialised_view_changes,
                          100 * 1024 * 1024);
    spdlog::info("NewViewMessage view changes were decompressed from {} bytes to {} bytes.",
                 serialised_view_changes.size(), compressed_view_changes_used_to_enter_view.size());

    // And then deserialise them.
    std::vector<LeaderViewChangeMessage> messages;
    if (!smash::DeserialiseFromBuffer(serialised_view_changes, messages)) {
      return std::nullopt;
    }
    return messages;
  }

  Hash GetMessageHash() const {
    return smash::HashMessage<"new_view">(network_descriptor, old_view_number,
                                          compressed_view_changes_used_to_enter_view);
  }

  Optional<Address> ValidateAndGetSender() const {
    return ecdsa::RecoverAddressFromSignature(GetMessageHash(), signature);
  }
};

// When a PBFT network completes, the node can be asked for a `FinalisedNetworkReceipt`, which is
// able to prove the exact sequence of all request batches that were committed in the network.
//
// Another node can verify and then use this receipt to replay an entire network without any other
// data.
struct FinalisedNetworkReceipt {
  CheckpointQuorumCertificate final_checkpoint_certificate;
  std::vector<RequestBatch> all_request_batches;

  auto CollectProperties() const {
    return smash::Properties(final_checkpoint_certificate, all_request_batches);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "FinalisedNetworkReceipt(final_checkpoint_certificate: {}, all_request_batches: {})",
        final_checkpoint_certificate, all_request_batches);
  }

  bool Verify(const PbftNetworkSetup& network_setup, const EpochData& epoch_data) const {
    // Verify that we have the correct number of request batches.
    if (all_request_batches.size() != network_setup.total_num_request_batches) {
      return false;
    }

    // Verify each request batch.
    for (SequenceNumber sequence_number = 0;
         sequence_number < network_setup.total_num_request_batches; sequence_number++) {
      if (all_request_batches[sequence_number].sequence_number != sequence_number) {
        return false;
      }

      if (!all_request_batches[sequence_number].VerifyHashes()) {
        return false;
      }

      if (all_request_batches[sequence_number].network_descriptor !=
          network_setup.network_descriptor) {
        return false;
      }
    }

    if (final_checkpoint_certificate.network_descriptor != network_setup.network_descriptor) {
      return false;
    }

    // Verify the checkpoint certificate.
    if (!final_checkpoint_certificate.Verify(epoch_data)) {
      return false;
    }

    // Calculate the cumulative request batch hash.
    Hash cumulative_request_batch_hash = ZeroHash();
    for (const auto& request_batch : all_request_batches) {
      cumulative_request_batch_hash = UpdateCumulativeRequestBatchHash(
          cumulative_request_batch_hash, request_batch.request_batch_hash);
    }

    // Verify that the checkpoint certificate is for the last request batch.
    if (final_checkpoint_certificate.cumulative_request_batch_hash !=
        cumulative_request_batch_hash) {
      return false;
    }
    if (final_checkpoint_certificate.sequence_number + 1 !=
        network_setup.total_num_request_batches) {
      return false;
    }

    return true;
  }
};

struct FetchMissingRequestsRequest {
  // These are inclusive.
  SequenceNumber from;
  SequenceNumber to;

  auto CollectProperties() const {
    return smash::Properties(from, to);
  }
};

struct FetchMissingRequestsResponse {
  std::vector<RequestBatch> request_batches;

  auto CollectProperties() const {
    return smash::Properties(request_batches);
  }
};

struct FetchMissingRequestsResourceSystemMessage {
  PbftNetworkDescriptor network_descriptor;
  ResourceSystemBase::ResourceSystemMessage message;

  auto CollectProperties() const {
    return smash::Properties(network_descriptor, message);
  }
};

using FetchMissingRequestsResourceSystem =
    ResourceSystem<FetchMissingRequestsRequest, FetchMissingRequestsResponse>;

using PbftMessage =
    TaggedVariant<TaggedElement<RequestMessage, 1>, TaggedElement<PrePrepareMessage, 2>,
                  TaggedElement<PrepareMessage, 3>, TaggedElement<CommitMessage, 4>,
                  TaggedElement<CheckpointMessage, 5>, TaggedElement<BroadcastViewChangeMessage, 6>,
                  TaggedElement<LeaderViewChangeMessage, 7>, TaggedElement<NewViewMessage, 8>,
                  TaggedElement<CheckpointQuorumCertificate, 9>,
                  TaggedElement<FetchMissingRequestsResourceSystemMessage, 10>>;

inline PbftNetworkDescriptor GetPbftMessageNetworkDescriptor(const PbftMessage& m) {
  return Match(
      m, [](const RequestMessage& message) { return message.network_descriptor; },
      [](const PrePrepareMessage& message) { return message.request_batch.network_descriptor; },
      [](const PrepareMessage& message) { return message.request_batch_id.network_descriptor; },
      [](const CommitMessage& message) { return message.request_batch_id.network_descriptor; },
      [](const CheckpointMessage& message) { return message.network_descriptor; },
      [](const BroadcastViewChangeMessage& message) { return message.network_descriptor; },
      [](const LeaderViewChangeMessage& message) { return message.network_descriptor; },
      [](const NewViewMessage& message) { return message.network_descriptor; },
      [](const CheckpointQuorumCertificate& message) { return message.network_descriptor; },
      [](const FetchMissingRequestsResourceSystemMessage& message) {
        return message.network_descriptor;
      },
      [](const TaggedVariantUnknownValue&) {
        // For unknown messages just return 0.
        return PbftNetworkDescriptor(0);
      });
}

// This is an interface used by PBFT components to send PBFT messages.
struct PbftMessageSender {
  virtual ~PbftMessageSender() = default;

  virtual void SendMessageToPeer(const Address& peer, const PbftMessage& message) = 0;

  // Sends to all connected peers (including ourselves).
  virtual void SendMessageToAllPeers(const PbftMessage& message) = 0;
};

}  // namespace pbft
}  // namespace somnia