#pragma once

#include "consensus_actor.h"
#include "somnia/lib/actor.h"
#include "somnia/parameters/parameters.h"
#include "somnia/storage/storage_database.h"

namespace somnia {

struct NodeActorManager;

// This describes the details required to connect to a publicly accessible peer.
struct PublicPeerDetails {
  Address peer_address;
  std::string hostname = "127.0.0.1";
  std::uint16_t protocol_port = 9000;
  std::uint16_t data_port = 9001;

  auto CollectProperties() const {
    return smash::Properties(peer_address, hostname, protocol_port, data_port);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output, "PublicPeerDetails(peer_address: {} hostname: {} protocol_port: {} data_port: {})",
        peer_address, hostname, protocol_port, data_port);
  }
};

// All nodes periodically broadcast `ShareConnectedPeerMessage` to its connected nodes, containing
// all known peers.
struct ShareConnectedPeerMessage {
  // These are the peers that this node is connected to which are publicly accessible.
  std::vector<Address> connected_public_peers;
  // If this node is publicly accessible, these are the details which can be used to connect to
  // it.
  Optional<PublicPeerDetails> our_public_peer_details;
  // This is filled in locally to be the unspoofed sender of the message.
  Address sender_address;

  auto CollectProperties() const {
    return smash::Properties(connected_public_peers, sender_address, our_public_peer_details);
  }
};

// `RequestPeerDetailsMessage` is sent as a response to `ShareConnectedPeerMessage` if the current
// node is missing any connections known by its peer node.
struct RequestPeerDetailsMessage {
  std::vector<Address> requested_peers;
  // The sender_address does not need to be sent over the network.
  // It's instead set by the receiver to prevent spoofing.
  Address sender_address;

  auto CollectProperties() const {
    return smash::Properties(requested_peers, sender_address);
  }
};

// `ReplyPeerDetailsMessage` is sent as a response to `RequestPeerDetailsMessage`, containing all
// connection details known by the current node amongst the node requested.
struct ReplyPeerDetailsMessage {
  std::vector<PublicPeerDetails> peers;

  auto CollectProperties() const {
    return smash::Properties(smash::Tombstone<std::vector<smash::TombstonedStruct>>(), peers);
  }
};

// This is stored in the StorageDatabase so that the node can remember who it was connected to if it
// restarts.
struct StoredKnownPeers {
  UnorderedMap<HashableAddress, PublicPeerDetails> peers;

  auto CollectProperties() const {
    return smash::Properties(
        smash::Tombstone<UnorderedMap<HashableAddress, smash::TombstonedStruct>>(),
        smash::Tombstone<UnorderedMap<HashableAddress, smash::TombstonedStruct>>(), peers);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    output = fmt::format_to(output, "{{");
    for (const auto& [address, peer_details] : peers) {
      output = fmt::format_to(output, "({}: {})", address.address, peer_details);
    }
    return fmt::format_to(output, "}}");
  }
};

// `ExplicitConnectToPeerMessage` can be used to trigger an explicit connection to a given peer.
// This may be used to connect a node it its first peer or to manually trigger a connection when a
// node becomes disconnected from its peer network.
struct ExplicitConnectToPeerMessage {
  PublicPeerDetails peer_details;
};

using PeerNetworkActorInput =
    std::variant<ShareConnectedPeerMessage, RequestPeerDetailsMessage, ReplyPeerDetailsMessage,
                 ExplicitConnectToPeerMessage, EpochStartedMessage>;

// The PeerNetworkActor is responsible for connecting to the full peer network on both the
// protocol and data chain peer networks.
struct PeerNetworkActor : public Actor<PeerNetworkActorInput> {
  PeerNetworkActor(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
                   StorageDatabase& storage_database, const EpochManager& epoch_manager,
                   const Address& our_address);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  const EpochManager& epoch_manager;
  Address our_address;
  PeerNetworkTransport& protocol_transport;
  PeerNetworkTransport& data_transport;
  std::unique_ptr<ProtocolOutgoingRouter> protocol_outgoing_router;
  Optional<PublicPeerDetails> our_public_peer_details;
  Optional<EpochNumber> current_epoch_number;
  UnorderedMap<HashableAddress, Optional<PublicPeerDetails>> connected_peers;
  std::unique_ptr<event_loop::Timer> broadcast_peers_timer;

  virtual void ProcessInput(PeerNetworkActorInput&& message) override;
  virtual void OnStart() override;
  virtual void OnStop() override;
  virtual void Tick() override;
  void BroadcastKnownPeers();
  void RequestDetailsFromPeer(const Address& address, const std::vector<Address>& peers_requested);
  void ReplyDetailsToPeer(const Address& address, const std::vector<Address>& peers_requested);
  void StoreKnownPeers();
  void TryRecoverKnownPeers();
  void OutputStats();
  void ConnectToPeer(const PublicPeerDetails& peer_details);
  void EnsureConnectedToSeedPeer();
  void EnsureConnectedToEpoch();
  static bool CheckTCPConnection(const std::string& hostname, std::uint16_t port,
                                 MonotonicClock::duration timeout = std::chrono::seconds(5));
};

}  // namespace somnia