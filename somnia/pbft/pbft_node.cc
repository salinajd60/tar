#include "somnia/pbft/pbft_node.h"
#include "somnia/lib/address.h"
#include "somnia/pbft/pbft_node_manager_factory.h"

namespace somnia {
namespace pbft {

PbftNode::PbftNode(const PbftParameters& parameters, const PbftNetworkSetup& network_setup,
                   StorageDatabase& storage_database, const crypto::PrivateKeys& our_private_keys,
                   const EpochData& epoch_data, PbftInterface& interface, RealClock::time_point now,
                   PbftManagerFactory in_manager_factory)
: parameters{parameters}
, network_setup{network_setup}
, storage_database{storage_database}
, our_private_keys{our_private_keys}
, epoch_data{epoch_data}
, interface{interface}
, current_time{now}
, manager_factory{std::move(in_manager_factory)} {
  // Initialise the state manager factory with some context of this PbftNode.
  manager_factory.InitialiseForNode(PbftNodeContext{parameters, network_setup, our_private_keys,
                                                    epoch_data, interface, *this, persistent_state,
                                                    current_time});

  // Create individual state managers from the factory.
  round_manager = manager_factory.CreateRoundManager();
  view_manager = manager_factory.CreateViewManager();
  checkpoint_manager = manager_factory.CreateCheckpointManager();
  request_sender = manager_factory.CreateRequestSender();
  timeout_manager = std::make_unique<PbftTimeoutManager>(parameters);

  // And initialise each state manager with its respective dependencies.
  round_manager->Initialise(*view_manager, *checkpoint_manager);
  view_manager->Initialise(*round_manager, *checkpoint_manager, received_request_manager,
                           *timeout_manager, committed_request_batch_manager);
  checkpoint_manager->Initialise(*round_manager, *view_manager, committed_request_batch_manager);
  committed_request_batch_manager.Initialise(*request_sender, *timeout_manager);
  received_request_manager.Initialise(*round_manager, *view_manager,
                                      committed_request_batch_manager, *timeout_manager);
  request_sender->Initialise(*view_manager);

  for (std::size_t i = 0; i < std::variant_size_v<PbftMessage>; i++) {
    sent_messages_metrics.emplace_back(std::make_unique<ThreadUnsafeCounterMetric<std::uint64_t>>(
        "pbft_sent_messages", MetricLabels{{"type", std::to_string(i)}}));
    received_messages_metrics.emplace_back(
        std::make_unique<ThreadUnsafeCounterMetric<std::uint64_t>>(
            "pbft_received_messages", MetricLabels{{"type", std::to_string(i)}}));
  }
}

void PbftNode::SendRequest(std::vector<std::uint8_t> request) {
  // Build a request payload.
  RequestPayload request_payload;
  request_payload.data = std::move(request);
  request_payload.payload_hash = request_payload.CalculatePayloadHash();
  request_sender->SendRequest(request_payload);
}

void PbftNode::ReceivedMessage(PbftMessage message) {
  if (network_setup.network_descriptor != GetPbftMessageNetworkDescriptor(message)) {
    // This message is for the wrong network ID. Drop the message.
    spdlog::warn("Dropping PBFT message due to incorrect network ID: {} vs {}",
                 network_setup.network_descriptor, GetPbftMessageNetworkDescriptor(message));
    return;
  }

  received_messages_metrics[message.index()]->Increment();
  Match(
      std::move(message), [&](auto&& m) { ReceivedMessage(std::move(m)); },
      [](const TaggedVariantUnknownValue&&) {
        // Drop unknown messages.
      });
}

void PbftNode::Tick(RealClock::time_point now) {
  // Update the current time.
  current_time = now;

  // Tick all components.
  {
    TIMED_BLOCK(pbft_request_sender)
    request_sender->Tick(now);
  }
  {
    TIMED_BLOCK(pbft_view_manager)
    view_manager->Tick(now);
  }
  {
    TIMED_BLOCK(pbft_round_manager)
    round_manager->Tick(now);
  }
  {
    TIMED_BLOCK(pbft_checkpoint_manager)
    checkpoint_manager->Tick(now);
  }
  {
    TIMED_BLOCK(pbft_committed_request_batch_manager)
    committed_request_batch_manager.Tick(now);
  }
  {
    TIMED_BLOCK(pbft_received_request_manager)
    received_request_manager.Tick(now);
  }

  // See if we should propose a new request batch.
  {
    TIMED_BLOCK(pbft_proposing)
    TryProposeRequestBatch();
  }

  // And commit any changes made during the tick. We can evict the in-memory data, as we now have no
  // held references to the persistent state.
  {
    TIMED_BLOCK(pbft_committing)
    ViewNumber minimum_view_number = view_manager->GetCurrentViewNumber();
    SequenceNumber minimum_sequence_number =
        checkpoint_manager->GetFirstNonCheckpointedSequenceNumber();
    persistent_state.CommitData(minimum_view_number, minimum_sequence_number);
  }

  // And only after doing that, flush any messages. This is so that we do not broadcast any
  // commitments before we have committed them to disk.
  {
    TIMED_BLOCK(pbft_flushing)
    interface.FlushMessages();
  }
}

void PbftNode::ApplyFinalisedNetworkReceipt(const FinalisedNetworkReceipt& network_receipt) {
  if (committed_request_batch_manager.HasFinishedNetworkInInterface()) {
    // We have already finished this network.
    return;
  }

  if (committed_request_batch_manager.HasAppliedFinalisedNetworkReceipt()) {
    // We have already applied a finalised network receipt (but the committed request batch manager
    // is still waiting to send all request batches to the interface).
    return;
  }

  // Validate the finalised network receipt.
  if (!network_receipt.Verify(network_setup, epoch_data)) {
    return;
  }

  // Apply the finalised network receipt to be committed to the interface.
  committed_request_batch_manager.ApplyFinalisedNetworkReceipt(network_receipt);

  // Observe the final checkpoint certificate, so that this node can itself create finalised network
  // receipts.
  checkpoint_manager->ObserveCheckpointQuorumCertificate(
      network_receipt.final_checkpoint_certificate);

  // This must succeed.
  RELEASE_ASSERT(checkpoint_manager->GetFirstNonCheckpointedSequenceNumber() ==
                 network_setup.total_num_request_batches);
  RELEASE_ASSERT(committed_request_batch_manager.HasAppliedFinalisedNetworkReceipt());

  spdlog::info("PBFT network {} successfully applied finalised network receipt.",
               network_setup.network_descriptor.pbft_network_id);
}

bool PbftNode::HasAppliedFinalisedNetworkReceipt() const {
  return committed_request_batch_manager.HasAppliedFinalisedNetworkReceipt();
}

void PbftNode::TryProposeRequestBatch() {
  if (current_time < next_proposal_time) {
    // We have locally proposed a round too recently.
    return;
  }

  // Try propose a request batch.
  round_manager->TryProposeRequestBatch();

  next_proposal_time = current_time + parameters.local_parameters.target_request_batch_interval;
}

void PbftNode::ReceivedMessage(RequestMessage message) {
  received_request_manager.ReceivedRequest(message.request);
}

void PbftNode::ReceivedMessage(PrePrepareMessage message) {
  round_manager->ReceivedPrePrepareMessage(std::move(message));
}

void PbftNode::ReceivedMessage(PrepareMessage message) {
  round_manager->ReceivedPrepareMessage(std::move(message));
}

void PbftNode::ReceivedMessage(CommitMessage message) {
  round_manager->ReceivedCommitMessage(std::move(message));
}

void PbftNode::ReceivedMessage(CheckpointMessage message) {
  checkpoint_manager->ReceivedCheckpointMessage(std::move(message));
}

void PbftNode::ReceivedMessage(BroadcastViewChangeMessage message) {
  view_manager->ReceivedBroadcastViewChangeMessage(std::move(message));
}

void PbftNode::ReceivedMessage(LeaderViewChangeMessage message) {
  view_manager->ReceivedLeaderViewChangeMessage(std::move(message));
}

void PbftNode::ReceivedMessage(NewViewMessage message) {
  view_manager->ReceivedNewViewMessage(std::move(message));
}

void PbftNode::ReceivedMessage(CheckpointQuorumCertificate message) {
  checkpoint_manager->ObserveCheckpointQuorumCertificate(std::move(message));
}

void PbftNode::ReceivedMessage(FetchMissingRequestsResourceSystemMessage message) {
  committed_request_batch_manager.ReceivedResourceSystemMessage(std::move(message));
}

void PbftNode::SendMessageToPeer(const Address& peer, const PbftMessage& message) {
  interface.SendMessageToPeer(peer, message);
  sent_messages_metrics[message.index()]->Increment();
}

void PbftNode::SendMessageToAllPeers(const PbftMessage& message) {
  // Broadcast the message using the interface.
  interface.SendMessageToAllPeers(message);

  // And then process the message ourselves.
  ReceivedMessage(message);
  sent_messages_metrics[message.index()]->Increment(epoch_data.GetCommitteeSize());
}

void PbftNode::ForcePbftViewTimeout() {
  view_manager->ForcedViewTimeout();
}

}  // namespace pbft
}  // namespace somnia