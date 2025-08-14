#include "somnia/node/protocol_network.h"

#include "node_actor_manager.h"

namespace somnia {

// Implement the protocol message serialiser now we have the protocol message varint.
template <typename T>
void ProtocolMessageSerialiser<T>::EncodeProtocolMessage(smash::SmashEncoder& encoder,
                                                         const T& message) {
  encoder.WriteVariantElement<ProtocolMessage, T>(message);
}

// And create implementations of that serialiser for all of the needed types in the protocol
// message. This let's the rest of the codebase encode their message types without needing to know
// the full ProtocolMessage type.
template struct ProtocolMessageSerialiser<ConsensusManagerMessage>;
template struct ProtocolMessageSerialiser<ShareConnectedPeerMessage>;
template struct ProtocolMessageSerialiser<RequestPeerDetailsMessage>;
template struct ProtocolMessageSerialiser<ReplyPeerDetailsMessage>;
template struct ProtocolMessageSerialiser<DataChain::DataChainHeartbeat>;
template struct ProtocolMessageSerialiser<DataChain::ProofOfHeadCommitment>;
template struct ProtocolMessageSerialiser<DataChain::DataChainBlockRequest>;
template struct ProtocolMessageSerialiser<BootstrapStatusMessage>;
template struct ProtocolMessageSerialiser<mempool::MempoolMessage>;
template struct ProtocolMessageSerialiser<StorageDatabaseProtocolSharingMessage>;

static PerTaggedVariantMetric<ProtocolMessage, ThreadUnsafeCounterMetric<std::uint64_t>>
    kIngressMessagesMetric{"protocol_ingress_messages"};
static PerTaggedVariantMetric<ProtocolMessage, ThreadUnsafeCounterMetric<std::uint64_t>>
    kIngressBytesMetric{"protocol_ingress_bytes"};

ProtocolNetwork::ProtocolNetwork(NodeActorManager& node_actor_manager,
                                 const ChainParameters& chain_parameters,
                                 const crypto::PrivateKeys& our_private_keys)
: server_connection_tracker{chain_parameters.local_parameters
                                .protocol_connection_tracker_parameters}
, node_actor_manager{node_actor_manager}
, protocol_network{chain_parameters.local_parameters.peer_network_parameters,
                   our_private_keys,
                   chain_parameters.protocol_parameters.network_id,
                   event_loop,
                   server_connection_tracker,
                   *this,
                   chain_parameters.local_parameters.peer_listen_address,
                   chain_parameters.local_parameters.protocol_listen_port} {
  // Create each of the throttlers for each protocol message variant instances.
  request_count_throttlers.resize(std::variant_size_v<ProtocolMessage>);
  request_size_throttlers.resize(std::variant_size_v<ProtocolMessage>);
  const auto& throttler_parameters = chain_parameters.local_parameters.throttler_parameters;
  auto add_throttler = [&]<typename MessageType>(const std::string& throttler_name,
                                                 std::uint64_t max_messages,
                                                 std::uint64_t max_bytes) {
    request_count_throttlers[VariantIndex<ProtocolMessage, MessageType>()] =
        std::make_unique<Throttler<NumberOfRequestsPerPeriodPolicy>>(
            throttler_name + "_per_request", max_messages,
            throttler_parameters.messages_period_length);
    request_size_throttlers[VariantIndex<ProtocolMessage, MessageType>()] =
        std::make_unique<Throttler<NumberOfBytesPerPeriodPolicy>>(
            throttler_name + "_per_size", max_bytes, throttler_parameters.bytes_period_length);
  };

  // We drop all unknown message types.
  add_throttler.operator()<TaggedVariantUnknownValue>("ingress_unknown_messages", 0, 0);

  // Then add the throttlers for each protocol message.
  add_throttler.operator()<ShareConnectedPeerMessage>(
      "ingress_shared_connected_peer_message",
      throttler_parameters.max_share_connected_peer_messages_per_period,
      throttler_parameters.max_share_connected_peer_message_bytes_per_period);
  add_throttler.operator()<RequestPeerDetailsMessage>(
      "ingress_request_peer_details_message",
      throttler_parameters.max_request_peer_details_messages_per_period,
      throttler_parameters.max_request_peer_details_message_bytes_per_period);
  add_throttler.operator()<ReplyPeerDetailsMessage>(
      "ingress_reply_peer_details_message",
      throttler_parameters.max_reply_peer_details_messages_per_period,
      throttler_parameters.max_reply_peer_details_message_bytes_per_period);
  add_throttler.operator()<DataChain::DataChainHeartbeat>(
      "ingress_data_chain_heartbeats",
      throttler_parameters.max_data_chain_heartbeat_requests_per_period,
      throttler_parameters.max_data_chain_heartbeat_request_bytes_per_period);
  add_throttler.operator()<DataChain::ProofOfHeadCommitment>(
      "ingress_data_chain_proof_of_head_commitments",
      throttler_parameters.max_data_chain_proof_of_head_commitments_per_period,
      throttler_parameters.max_data_chain_proof_of_head_commitment_bytes_per_period);
  add_throttler.operator()<DataChain::DataChainBlockRequest>(
      "ingress_data_chain_block_requests",
      throttler_parameters.max_data_chain_block_requests_per_period,
      throttler_parameters.max_data_chain_block_request_bytes_per_period);
  add_throttler.operator()<BootstrapStatusMessage>(
      "ingress_bootstrap_status_message",
      throttler_parameters.max_boostrap_status_messages_per_period,
      throttler_parameters.max_boostrap_status_message_bytes_per_period);
  add_throttler.operator()<ConsensusManagerMessage>(
      "ingress_consensus_manager_messages",
      throttler_parameters.max_consensus_manager_messages_per_period,
      throttler_parameters.max_consensus_manager_message_bytes_per_period);
  add_throttler.operator()<mempool::MempoolMessage>(
      "ingress_mempool_messages", throttler_parameters.max_mempool_messages_per_period,
      throttler_parameters.max_mempool_message_bytes_per_period);
  add_throttler.operator()<StorageDatabaseProtocolSharingMessage>(
      "ingress_storage_database_protocol_sharing",
      throttler_parameters.max_storage_database_protocol_sharing_requests_per_period,
      throttler_parameters.max_storage_database_protocol_sharing_request_bytes_per_period);

  // We must have a throttler for all message types.
  for (const auto& throttler : request_count_throttlers) {
    RELEASE_ASSERT(throttler);
  }
}

PeerNetworkTransport& ProtocolNetwork::GetAsyncProtocolNetwork() {
  return protocol_network;
}

void ProtocolNetwork::Start() {
  // Start the event loop on a background thread.

  event_loop_thread =
      std::make_unique<BackgroundThread>("protocol_net", [this](const IsRunningFlag& running) {
        event_loop.SetRepeatedTimer(std::chrono::seconds(1),
                                    [this]() { server_connection_tracker.UpdateMetrics(); });
        event_loop.BlockingRunEventLoop(running);
      });
}

void ProtocolNetwork::Stop() {
  // This will stop running the event pool.
  event_loop_thread.reset();
}

std::uint64_t ProtocolNetwork::TryReceiveDataFromPeer(Hash ip_hash, const Address& sender,
                                                      ByteSpanConst data) {
  smash::SmashDecoder decoder{data};
  while (true) {
    // Try and read another protocol message.
    std::uint64_t bytes_read_before_decoding = decoder.BytesRead();
    ProtocolMessage protocol_message;
    if (!decoder.TryRead(protocol_message)) {
      // We could not deserialise another protocol message. Return what we could succeessfully read.
      return bytes_read_before_decoding;
    }

    // Increment the metric for this type.
    std::uint64_t bytes_read = decoder.BytesRead() - bytes_read_before_decoding;
    kIngressMessagesMetric.Get(protocol_message).Increment();
    kIngressBytesMetric.Get(protocol_message).Increment(bytes_read);

    RELEASE_ASSERT(request_count_throttlers[protocol_message.index()]);
    if (request_count_throttlers[protocol_message.index()]->ShouldDrop(ip_hash)) {
      // The throttler is dropping this message. Skip to the next one.
      continue;
    }

    RELEASE_ASSERT(request_size_throttlers[protocol_message.index()]);
    if (request_size_throttlers[protocol_message.index()]->ShouldDrop(ip_hash, bytes_read)) {
      // The throttler is dropping this message. Skip to the next one.
      continue;
    }

    // And dispatch the message.
    Match(
        std::move(protocol_message),
        [&](ConsensusManagerMessage&& message) {
          node_actor_manager.consensus_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](ShareConnectedPeerMessage&& message) {
          // Override sender to prevent spoofing.
          message.sender_address = sender;
          node_actor_manager.peer_network_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](RequestPeerDetailsMessage&& message) {
          // Override sender to prevent spoofing.
          message.sender_address = sender;
          node_actor_manager.peer_network_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](ReplyPeerDetailsMessage&& message) {
          node_actor_manager.peer_network_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](DataChain::DataChainHeartbeat&& message) {
          node_actor_manager.peer_data_chain_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](DataChain::ProofOfHeadCommitment&& message) {
          node_actor_manager.data_chain_proposer_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](DataChain::DataChainBlockRequest&& message) {
          node_actor_manager.peer_data_chain_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](BootstrapStatusMessage&& message) {
          node_actor_manager.boostrap_actor.ForceNonBlockingSend(std::move(message));
        },
        [&](StorageDatabaseProtocolSharingMessage&& message) {
          node_actor_manager.storage_database.ReceivedProtocolSharingMessage(std::move(message));
        },
        [&](mempool::MempoolMessage&& message) {
          node_actor_manager.data_chain_proposer_actor.ForceNonBlockingSend(
              DataChainProposerMempoolMessage{sender, std::move(message)});
        },
        [](TaggedVariantUnknownValue&&) {
          // Drop unknown messages.
        });
  }
}

}  // namespace somnia