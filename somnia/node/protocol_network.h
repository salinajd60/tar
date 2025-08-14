#pragma once

#include "bootstrap_actor.h"
#include "peer_network_actor.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/event_loop/throttler.h"
#include "somnia/mempool/mempool.h"
#include "somnia/mempool/mempool_common.h"
#include "storage_database_actor.h"

namespace somnia {

// This is the protocol variant that is sent over the wire on the protocol network.
using ProtocolMessage = TaggedVariantWith<
    TaggedTombstones<1, 8, 9>, TaggedElement<ShareConnectedPeerMessage, 2>,
    TaggedElement<RequestPeerDetailsMessage, 3>, TaggedElement<ReplyPeerDetailsMessage, 4>,
    TaggedElement<DataChain::DataChainHeartbeat, 5>,
    TaggedElement<DataChain::ProofOfHeadCommitment, 6>,
    TaggedElement<DataChain::DataChainBlockRequest, 7>, TaggedElement<BootstrapStatusMessage, 10>,
    TaggedElement<ConsensusManagerMessage, 11>, TaggedElement<mempool::MempoolMessage, 12>,
    TaggedElement<StorageDatabaseProtocolSharingMessage, 13>>;

// The ProtocolNetworkActor is responsible for running the protocol peer network, accepting protocol
// messages from the network and sending them to the correct actors.
struct ProtocolNetwork : public PeerNetworkTransport::ReceiveInterface {
  ProtocolNetwork(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
                  const crypto::PrivateKeys& our_private_keys);

  // Only thread safe methods must be called on this transport.
  PeerNetworkTransport& GetAsyncProtocolNetwork();
  void Start();
  void Stop();

  virtual std::uint64_t TryReceiveDataFromPeer(Hash ip_hash, const Address& sender,
                                               ByteSpanConst data) override;

private:
  ServerConnectionTracker server_connection_tracker;
  NodeActorManager& node_actor_manager;
  event_loop::EventLoop event_loop{"protocol_network"};
  PeerNetworkTransport protocol_network;
  std::unique_ptr<BackgroundThread> event_loop_thread;
  std::vector<std::unique_ptr<Throttler<NumberOfRequestsPerPeriodPolicy>>> request_count_throttlers;
  std::vector<std::unique_ptr<Throttler<NumberOfBytesPerPeriodPolicy>>> request_size_throttlers;
};

}  // namespace somnia