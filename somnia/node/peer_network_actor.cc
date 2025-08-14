#include "somnia/node/peer_network_actor.h"
#include "node_actor_manager.h"
namespace somnia {

inline GaugeMetric<std::uint64_t> kNumConnectedPeers{"num_connected_peers"};
inline GaugeMetric<std::uint64_t> kNumConnectedPublicPeers{"num_connected_public_peers"};
inline GaugeMetric<std::uint64_t> kNumConnectedCommitteePeers{"num_connected_committee_peers"};

PeerNetworkActor::PeerNetworkActor(NodeActorManager& node_actor_manager,
                                   const ChainParameters& chain_parameters,
                                   StorageDatabase& storage_database,
                                   const EpochManager& epoch_manager, const Address& our_address)
: Actor("peer_network",
        chain_parameters.local_parameters.actor_queue_parameters.max_in_peer_network_input_queue)
, chain_parameters{chain_parameters}
, storage_database{storage_database}
, epoch_manager{epoch_manager}
, our_address{our_address}
, protocol_transport{node_actor_manager.protocol_network.GetAsyncProtocolNetwork()}
, data_transport{node_actor_manager.data_network.GetAsyncDataNetwork()} {
  if (chain_parameters.local_parameters.advertised_hostname) {
    // Create our public peer details.
    our_public_peer_details.emplace();
    our_public_peer_details->peer_address = our_address;
    our_public_peer_details->hostname = *chain_parameters.local_parameters.advertised_hostname;
    our_public_peer_details->protocol_port =
        chain_parameters.local_parameters.protocol_advertised_port == 0
        ? chain_parameters.local_parameters.protocol_listen_port
        : chain_parameters.local_parameters.protocol_advertised_port;
    our_public_peer_details->data_port = chain_parameters.local_parameters.data_advertised_port == 0
        ? chain_parameters.local_parameters.data_listen_port
        : chain_parameters.local_parameters.data_advertised_port;

    spdlog::info("Node is configured to be publicly accessible with {}", *our_public_peer_details);
  } else {
    spdlog::info("Node is not configured to be publicly accessible.");
  }

  SetTickInterval(std::chrono::milliseconds(1));

  protocol_outgoing_router =
      std::make_unique<ProtocolOutgoingRouter>(our_address, protocol_transport);

  // Connect to the seed peer.
  EnsureConnectedToSeedPeer();

  // Connect to the nodes we were connected to on our previous run.
  TryRecoverKnownPeers();

  // Start a timer to broadcast who we are connected to.
  broadcast_peers_timer = event_loop::Timer::CreateOneOffTimer(event_loop, std::chrono::seconds(1),
                                                               [&]() { BroadcastKnownPeers(); });

  // Start a timer to save our connected peers to the storage database.
  event_loop.SetRepeatedTimer(std::chrono::seconds(5), [&]() { StoreKnownPeers(); });

  // Start a timer to print statistics.
  event_loop.SetRepeatedTimer(std::chrono::seconds(10), [&]() { OutputStats(); });

  // Start a timer to reconnect to our seed peer, in case we get disconnected.
  event_loop.SetRepeatedTimer(std::chrono::seconds(20), [this] { EnsureConnectedToSeedPeer(); });

  // Start a timer to reconnect to the epoch nodes, in case we get disconnected.
  event_loop.SetRepeatedTimer(std::chrono::milliseconds(100), [this] { EnsureConnectedToEpoch(); });

  if (!chain_parameters.local_parameters.seed_peer.peer_address &&
      chain_parameters.local_parameters.connect_to_peers) {
    spdlog::fatal(
        "The seed peer has not been set, meaning the node cannot join the network. Please set the "
        "seed peer via --local-parameters.seed-peer.peer-address and "
        "--local-parameters.seed-peer.hostname.");
  }
}

void PeerNetworkActor::ProcessInput(PeerNetworkActorInput&& input) {
  Match(
      std::move(input),
      [&](EpochStartedMessage&& message) { current_epoch_number = message.epoch_number; },
      [&](ShareConnectedPeerMessage&& message) {
        if (message.our_public_peer_details &&
            message.our_public_peer_details->peer_address != message.sender_address) {
          // This node sent us the details for a different address than it was sent over. Drop the
          // message.
          return;
        }

        // Update the connected peer details for this node.
        connected_peers[message.sender_address] = message.our_public_peer_details;

        // Request any peers that we are not currently connected to.
        std::vector<Address> peers_to_request;
        for (const Address& address : message.connected_public_peers) {
          if (!connected_peers.count(address)) {
            peers_to_request.emplace_back(address);
          }
        }
        RequestDetailsFromPeer(message.sender_address, peers_to_request);
      },
      [&](RequestPeerDetailsMessage&& message) {
        // Reply with any peers that we are connected to.
        ReplyDetailsToPeer(message.sender_address, message.requested_peers);
      },
      [&](ReplyPeerDetailsMessage&& message) {
        // Connect to any peers received in the reply. The PeerNetworkTransport will skip the
        // connection if it is already connected.
        for (const auto& peer : message.peers) {
          ConnectToPeer(peer);
        }
      },
      [&](ExplicitConnectToPeerMessage&& message) { ConnectToPeer(message.peer_details); });
}

void PeerNetworkActor::OnStart() {
  if (our_public_peer_details) {
    // This node has advertised a publically accessible hostname. Do a best effort check to make
    // sure both the protocol and data ports are successfully open. Note that this doesn't guarantee
    // the hostname is publically accessible, as this could be an internal IP or even localhost and
    // still succeed, but it is a best effort check to make sure the correct ports are open.
    //
    // Note that the servers that this node is running that we are connecting to here are being ran
    // on a separate thread and event loop, so they are able to respond despite these calls
    // blocking.
    if (chain_parameters.local_parameters.skip_advertised_connection_check) {
      spdlog::warn(
          "Skipping advertised connection check due to skip_advertised_connection_check flag.");
      return;
    }

    if (!CheckTCPConnection(our_public_peer_details->hostname,
                            our_public_peer_details->protocol_port) ||
        !CheckTCPConnection(our_public_peer_details->hostname,
                            our_public_peer_details->data_port)) {
      spdlog::fatal(
          "Failed to connect to advertised hostname {} on port {} and {}. Please ensure these "
          "ports are publicly accessible. You can pass "
          "--local-parameters.skip-advertised-connection-check if you have verified this is the "
          "case by other means.",
          our_public_peer_details->hostname, our_public_peer_details->protocol_port,
          our_public_peer_details->data_port);
    }
    spdlog::info("Successfully connected to advertised hostname {} on ports {} and {}.",
                 our_public_peer_details->hostname, our_public_peer_details->protocol_port,
                 our_public_peer_details->data_port);
  }
}

void PeerNetworkActor::OnStop() {
  // Always save our connected peers before we stop.
  StoreKnownPeers();
}

void PeerNetworkActor::Tick() {
  protocol_outgoing_router->FlushMessages();
}

void PeerNetworkActor::BroadcastKnownPeers() {
  // Collect all connected peers on both protocol and data network.
  auto protocol_connected_peers = protocol_transport.GetConnectedPeers();
  auto data_connected_peers = data_transport.GetConnectedPeers();

  // Remove any peers from connected_peers which are not connected to both transports anymore.
  std::vector<Address> disconnected_peers;
  for (const auto& [address, _] : connected_peers) {
    if (!protocol_connected_peers.count(address) || !data_connected_peers.count(address)) {
      disconnected_peers.emplace_back(address.address);
    }
  }
  for (const Address& address : disconnected_peers) {
    connected_peers.erase(address);
  }

  // Share all of our currently connected public peers.
  ShareConnectedPeerMessage share_connected_peer_message;
  for (const auto& [address, public_peer_details] : connected_peers) {
    if (public_peer_details) {
      share_connected_peer_message.connected_public_peers.emplace_back(address.address);
    }
  }

  // Add our public peer details.
  share_connected_peer_message.our_public_peer_details = our_public_peer_details;

  // Broadcast this message on the protocol network to all connected peers, including ourselves (so
  // we store our own public details).
  spdlog::debug("Broadcasting {} known public peers.",
                share_connected_peer_message.connected_public_peers.size());
  protocol_outgoing_router->BroadcastMessageToAllPeers(share_connected_peer_message, true);

  // Then reset the timer to go again, with a random jitter.
  broadcast_peers_timer->Start(
      std::chrono::seconds(
          RandomInteger(chain_parameters.local_parameters.peer_discovery_min_interval_seconds,
                        chain_parameters.local_parameters.peer_discovery_max_interval_seconds)),
      std::nullopt);
}

void PeerNetworkActor::RequestDetailsFromPeer(const Address& address,
                                              const std::vector<Address>& peers_requested) {
  if (peers_requested.empty()) {
    // Empty peer request, nothing to do.
    return;
  }

  RequestPeerDetailsMessage request_peer_details_message{peers_requested};
  protocol_outgoing_router->SendMessageToPeer(address, request_peer_details_message);
}

void PeerNetworkActor::ReplyDetailsToPeer(const Address& address,
                                          const std::vector<Address>& peers_requested) {
  if (peers_requested.empty()) {
    // Empty peer request, nothing to do.
    return;
  }

  // Reply with each requested peer that we have public peer details for.
  ReplyPeerDetailsMessage request_peer_details_message;
  for (const Address& replica_address : peers_requested) {
    if (!connected_peers.count(replica_address)) {
      // We are no longer connected to this peer.
      continue;
    }

    if (!connected_peers.at(replica_address)) {
      // We do not have local public peer details for this peer.
      continue;
    }

    const PublicPeerDetails& public_peer_details = *connected_peers.at(replica_address);
    request_peer_details_message.peers.emplace_back(public_peer_details);
  }

  protocol_outgoing_router->SendMessageToPeer(address, request_peer_details_message);
}

void PeerNetworkActor::StoreKnownPeers() {
  // Load the peers we already have saved, or leave as empty if we have none saved.
  StoredKnownPeers stored_known_peers;
  ALLOW_UNUSED(storage_database.GetSmashData(StorageKey::SingletonKey(StorageKeyType::KNOWN_PEERS),
                                             stored_known_peers));

  // Then add all publicly accessible peers we are currently connected to to our known set.
  for (const auto& [address, public_peer_details] : connected_peers) {
    if (public_peer_details) {
      stored_known_peers.peers[address] = *public_peer_details;
    }
  }

  // And re-save the known peers to the database.
  storage_database.SetSmashData(StorageKey::SingletonKey(StorageKeyType::KNOWN_PEERS),
                                stored_known_peers);
}

void PeerNetworkActor::TryRecoverKnownPeers() {
  StoredKnownPeers stored_known_peers;
  if (!storage_database.GetSmashData(StorageKey::SingletonKey(StorageKeyType::KNOWN_PEERS),
                                     stored_known_peers)) {
    // No known peers stored.
    return;
  }

  // Connect to all known peers.
  for (const auto& [address, public_peer_details] : stored_known_peers.peers) {
    ConnectToPeer(public_peer_details);
  }
}

void PeerNetworkActor::OutputStats() {
  // Count the number of public peers.
  std::size_t num_public_peers = 0;
  for (const auto& [address, public_peer_details] : connected_peers) {
    if (public_peer_details) {
      num_public_peers++;
    }
  }

  kNumConnectedPeers.Set(connected_peers.size());
  kNumConnectedPublicPeers.Set(num_public_peers);

  spdlog::info("Node is connected to {} peers, {} of which are public", connected_peers.size(),
               num_public_peers);
}

void PeerNetworkActor::ConnectToPeer(const PublicPeerDetails& peer_details) {
  if (!chain_parameters.local_parameters.connect_to_peers) {
    spdlog::info("Refusing to connect to peer {} as connecting to peers is disabled.",
                 peer_details.peer_address);
    return;
  }

  protocol_transport.ConnectToPeer(peer_details.peer_address, peer_details.hostname,
                                   peer_details.protocol_port);
  data_transport.ConnectToPeer(peer_details.peer_address, peer_details.hostname,
                               peer_details.data_port);
}

void PeerNetworkActor::EnsureConnectedToSeedPeer() {
  const auto& seed_peer = chain_parameters.local_parameters.seed_peer;
  if (!seed_peer.peer_address) {
    // No seed peer was configured.
    return;
  }

  // Connect to the seed peer. This is a no-op if we are already connected.
  PublicPeerDetails seed_peer_details;
  seed_peer_details.peer_address = *seed_peer.peer_address;
  seed_peer_details.hostname = seed_peer.hostname;
  seed_peer_details.protocol_port = seed_peer.protocol_port;
  seed_peer_details.data_port = seed_peer.data_port;
  ConnectToPeer(seed_peer_details);

  // Make sure we are connected to ourselves, so that we are included in our own broadcasts.
  PublicPeerDetails our_peer_details;
  our_peer_details.peer_address = our_address;
  our_peer_details.hostname = "127.0.0.1";
  our_peer_details.protocol_port = chain_parameters.local_parameters.protocol_listen_port;
  our_peer_details.data_port = chain_parameters.local_parameters.data_listen_port;
  ConnectToPeer(our_peer_details);

  REACHABLE("PeerNetworkActor::EnsureConnectedToSeedPeer");
}

void PeerNetworkActor::EnsureConnectedToEpoch() {
  if (!current_epoch_number) {
    // We have not started any epochs yet.
    return;
  }

  if (!epoch_manager.HasEpoch(*current_epoch_number)) {
    // We have not locally loaded who is in the epoch yet.
    return;
  }

  // Update the metrics for the number of connected committee peers in the current epoch.
  const auto& epoch = epoch_manager.GetEpoch(*current_epoch_number);
  std::size_t num_connected_committee_peers = 0;
  for (const auto& committee : epoch.committee_node_addresses) {
    if (connected_peers.contains(committee)) {
      num_connected_committee_peers++;
    }
  }
  kNumConnectedCommitteePeers.Set(num_connected_committee_peers);

  // Load our stored known peers, or leave as empty if we have none saved.
  StoredKnownPeers known_peers;
  ALLOW_UNUSED(storage_database.GetSmashData(StorageKey::SingletonKey(StorageKeyType::KNOWN_PEERS),
                                             known_peers));

  // Connect to any node in the epoch which we have saved connection data for. If we are already
  // connected to the peer the PeerNetworkTransport will not reconnect.
  for (std::size_t node_index = 0; node_index < epoch.GetCommitteeSize(); node_index++) {
    const Address& node_address = epoch.GetValidator(node_index).address;
    if (known_peers.peers.count(node_address)) {
      // Connect to this peer.
      ConnectToPeer(known_peers.peers.at(node_address));
    }
  }
}

bool PeerNetworkActor::CheckTCPConnection(const std::string& hostname, std::uint16_t port,
                                          MonotonicClock::duration timeout) {
  // Create an event loop for the connection check, without adding the idle metric as this is a
  // short-lived event loop.
  event_loop::EventLoop event_loop{"conn_check", false};

  // Create an empty interface to give the TCP client.
  event_loop::TcpClient<>::Interface interface;

  // And create a TCP client to test the connection.
  event_loop::TcpClient<> connection_check_tcp_client{event_loop, interface, hostname, port};

  // Then run the event loop until we have either timed out or stopped connecting.
  event_loop.BlockingRunEventLoopUntilTrueWithTimeout(timeout, [&] {
    return connection_check_tcp_client.GetConnectionStatus() !=
        event_loop::TcpConnectionStatus::CONNECTING;
  });

  // Then see if we connected successfully.
  return connection_check_tcp_client.GetConnectionStatus() ==
      event_loop::TcpConnectionStatus::CONNECTED;
}

}  // namespace somnia