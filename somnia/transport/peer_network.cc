#include "somnia/transport/peer_network.h"

namespace somnia {

ExponentialBackoffPolicy::ExponentialBackoffPolicy(std::chrono::milliseconds tick_period,
                                                   std::chrono::milliseconds initial_backoff_period,
                                                   std::chrono::milliseconds max_backoff_period)
: tick_period{tick_period}
, initial_backoff_period{initial_backoff_period}
, max_backoff_period{max_backoff_period}
, ttl{max_backoff_period} {}

bool ExponentialBackoffPolicy::ShouldDrop(const Address& address,
                                          MonotonicClock::time_point current_time) {
  std::lock_guard<FastLock> lock{m};
  auto it = per_address.find(address);
  if (it == per_address.end()) {
    // If we don't have an entry for this address, create one with the current time and a
    // backoff period.
    per_address.emplace(address, std::make_pair(current_time, initial_backoff_period));
    // We return false because this is the first request, so we don't drop it.
    return false;
  }

  auto& [last_request_time, backoff_period] = it->second;
  if (current_time - last_request_time < backoff_period) {
    // If the last request was within the backoff period, drop the request.
    return true;
  }

  // Update the last request time and increase the backoff period.
  last_request_time = current_time;
  backoff_period = std::min(backoff_period * 2, max_backoff_period);
  return false;
}

void ExponentialBackoffPolicy::Erase(const Address& address) {
  std::lock_guard<FastLock> lock{m};
  per_address.erase(address);
}

std::size_t ExponentialBackoffPolicy::Size() const {
  std::lock_guard<FastLock> lock{m};
  return per_address.size();
}

void ExponentialBackoffPolicy::Tick(MonotonicClock::time_point now) {
  std::lock_guard<FastLock> lock{m};
  for (auto it = per_address.begin(); it != per_address.end();) {
    auto& [last_request_time, backoff_period] = it->second;
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_request_time);
    if (elapsed < ttl) {
      ++it;
      continue;
    }
    per_address.erase(it++);
  }
}

PeerNetworkTransport::PeerNetworkTransport(const PeerNetworkParameters& parameters,
                                           const crypto::PrivateKeys& our_private_keys,
                                           uint256 network_id, event_loop::EventLoop& event_loop,
                                           ServerConnectionTracker& connection_tracker,
                                           ReceiveInterface& receive_interface,
                                           const std::string& listen_hostname,
                                           std::uint16_t listen_port)

: peer_connection_throttler{"peer_connection_throttler", std::chrono::milliseconds(1000),
                            parameters.peer_connection_initial_backoff_period,
                            parameters.peer_connection_max_backoff_period}
, connection_tracker{connection_tracker}
, our_private_keys{our_private_keys}
, network_id{network_id}
, event_loop{event_loop}
, receive_interface{receive_interface} {
  // Create the TcpServer.
  server = std::make_unique<event_loop::TcpServer<ConnectionData>>(event_loop, socket_interface);

  // And start this server.
  RELEASE_ASSERT(server->StartServer(listen_hostname, listen_port) &&
                 "failed to start peer server");

  // Create a delegate used to flush messages sent from other threads.
  flush_messages_delegate = std::make_unique<event_loop::Delegate>(event_loop, [this]() {
    SendMessage message;
    while (send_message_queue.try_dequeue(message)) {
      approximate_bytes_in_send_queue -= static_cast<std::int64_t>(message.data.size());
      TrySendToPeerOnEventLoopThread(message.peer, std::move(message.data));
    }
  });

  // Create a delegate used to flush connection requests from other threads.
  flush_connection_requests_delegate = std::make_unique<event_loop::Delegate>(event_loop, [this]() {
    UnorderedSet<ConnectionRequest, ConnectionRequest::Hasher> connect_to_peer_queue_copy;
    {
      std::lock_guard guard{connect_to_peer_lock};
      connect_to_peer_queue_copy = std::exchange(connect_to_peer_queue, {});
    }

    for (const ConnectionRequest& request : connect_to_peer_queue_copy) {
      ConnectToPeerOnEventLoopThread(request);
    }
  });

  // Periodically count the number of bytes used by the connections in total.
  event_loop.SetRepeatedTimer(std::chrono::milliseconds(1),
                              [this] { UpdateNumBytesUsedByConnections(); });

  // Periodically check handshake timeouts
  event_loop.SetRepeatedTimer(
      std::chrono::seconds(1), [this, handshake_timeout = parameters.handshake_timeout] {
        // Collect timed out connections.
        std::vector<ConnectionData*> timed_out_connections;
        for (auto* connection_data : unverified_connections) {
          RealClock::duration elapsed = connection_data->GetStartTime() - RealClock::now();
          if (elapsed > handshake_timeout) {
            timed_out_connections.emplace_back(connection_data);
          }
        }

        // Close these connections in a separate loop to avoid invalidating the iterator, as the
        // close handlers may modify unverified_connections.
        for (auto* timed_out_connection : timed_out_connections) {
          timed_out_connection->Close();
        }
      });
}

PeerNetworkTransport::~PeerNetworkTransport() {
  // When we destroy one of our owned client sockets, it will call OnSocketClosed, which will then
  // remove it from the owned map. If we left the owned sockets in that map, it will attempt to
  // call the destructor again.
  //
  // We avoid this case by moving all owned client sockets out of that map, and then destroying
  // them independently.
  auto all_owned_sockets = std::move(owned_client_sockets);
  owned_client_sockets.clear();
}

UnorderedSet<HashableAddress> PeerNetworkTransport::GetConnectedPeers() {
  std::lock_guard guard{currently_connected_peers_lock};
  return currently_connected_peers;
}

void PeerNetworkTransport::ConnectToPeer(const Address& address, const std::string& hostname,
                                         std::uint16_t port) {
  {
    std::lock_guard guard{connect_to_peer_lock};
    connect_to_peer_queue.emplace(ConnectionRequest{address, hostname, port});
  }
  flush_connection_requests_delegate->FireDelegate();
}

void PeerNetworkTransport::ConnectToPeerOnEventLoopThread(
    const ConnectionRequest& connection_request) {
  if (IsConnectedToPeerOnEventLoopThread(connection_request.address)) {
    // We are already connected to this peer.
    return;
  }

  if (peer_connection_throttler.ShouldDrop(connection_request.address)) {
    return;
  }

  spdlog::warn("PeerNetworkTransport attempting connection to peer {}", connection_request.address);

  auto socket =
      std::make_unique<event_loop::TcpSocket<ConnectionData>>(event_loop, socket_interface);
  auto* socket_ptr = socket.get();

  // Create the connection data on the socket, requiring the address in this PeerDetails.
  socket->connection_data =
      std::make_unique<ConnectionData>(*this, *socket, connection_request.address);

  // Add to our owned client sockets map so that the socket stays alive.
  owned_client_sockets.emplace(socket_ptr, std::move(socket));

  // Then connect the socket. This will end up calling the socket receive_interface.
  socket_ptr->Connect(connection_request.hostname, connection_request.port);

  spdlog::info("PeerNetworkTransport explicitly connecting to {}:{} for peer {}",
               connection_request.hostname, connection_request.port, connection_request.address);
}

bool PeerNetworkTransport::IsConnectedToPeerOnEventLoopThread(const Address& peer) const {
  // Look up the peer.
  auto peer_it = peers.find(peer);
  if (peer_it == peers.end()) {
    // We have no verified connections for this peer.
    return false;
  }
  const PeerData& peer_data = peer_it->second;

  // See if any connection is connected.
  for (auto* connection : peer_data.verified_connections) {
    if (connection->IsConnected()) {
      peer_connection_throttler.policy.Erase(peer);
      return true;
    }
  }

  return false;
}

void PeerNetworkTransport::TrySendToPeerOnEventLoopThread(const Address& peer,
                                                          std::vector<std::uint8_t> message) {
  // Look up the peer.
  auto peer_it = peers.find(peer);
  if (peer_it == peers.end()) {
    // We have no verified connections for this peer.
    return;
  }
  PeerData& peer_data = peer_it->second;

  // Find the first connected connection.
  for (auto* connection : peer_data.verified_connections) {
    if (!connection->IsConnected()) {
      continue;
    }

    // Send the data to this connection.
    connection->SendData(std::move(message));
    return;
  }
}

void PeerNetworkTransport::TrySendToPeer(const Address& peer, std::vector<std::uint8_t> message) {
  approximate_bytes_in_send_queue += static_cast<std::int64_t>(message.size());
  SendMessage send_message;
  send_message.peer = peer;
  send_message.data = std::move(message);
  send_message_queue.enqueue(std::move(send_message));
}

void PeerNetworkTransport::FlushMessages() {
  flush_messages_delegate->FireDelegate();
}

std::uint64_t PeerNetworkTransport::GetApproximateBytesUsedByNetwork() const {
  return std::max<std::int64_t>(approximate_bytes_in_connections + approximate_bytes_in_send_queue,
                                0);
}

PeerNetworkTransport::ConnectionData::ConnectionData(PeerNetworkTransport& peer_network_transport,
                                                     event_loop::TcpSocket<ConnectionData>& socket,
                                                     Optional<Address> expected_peer_address)
: peer_network_transport{peer_network_transport}
, socket{socket}
, connection_start_time{RealClock::now()}
, expected_peer_address{expected_peer_address} {}

void PeerNetworkTransport::ConnectionData::OnConnected() {
  // Send the challenge which the other connection must sign.
  DEBUG_ASSERT(outgoing_handshake_state == OutgoingHandshakeState::WAITING_TO_SEND_CHALLENGE);
  DEBUG_ASSERT(!sent_challenge);
  // We use a random hash which the other side of the connection must sign with their private
  // key.
  sent_challenge = RandomHash();

  // And send this challenge, along with the network ID we are running on.
  HandshakeMessage message =
      SendChallengeHandshakeMessage{*sent_challenge, peer_network_transport.network_id};
  socket.Write(smash::SerialiseToVector<HandshakeMessage>(message));
  outgoing_handshake_state = OutgoingHandshakeState::WAITING_FOR_CHALLENGE_RESPONSE;
}

const Optional<Address>& PeerNetworkTransport::ConnectionData::GetVerifiedPeerAddress() const {
  return verified_peer_address;
}

bool PeerNetworkTransport::ConnectionData::IsConnected() const {
  // See if both handshakes are finished.
  return outgoing_handshake_state == OutgoingHandshakeState::FINISHED &&
      incoming_handshake_state == IncomingHandshakeState::FINISHED;
}

RealClock::time_point PeerNetworkTransport::ConnectionData::GetStartTime() const {
  return connection_start_time;
}

void PeerNetworkTransport::ConnectionData::SendData(std::vector<std::uint8_t> data) {
  RELEASE_ASSERT(IsConnected());

  std::uint64_t bytes_used_by_socket =
      socket.connection_data->GetApproximateBytesUsedByConnection();

  // If when sending more data to the peer it reaches it's limit we
  // avoid sending this last set of data
  if (!socket.connection_data->tracked_connection->TrySetNumBytesUsedByConnection(
          bytes_used_by_socket + data.size())) {
    return;
  }

  // We are connected, send the data.
  socket.Write(std::move(data));
}

void PeerNetworkTransport::ConnectionData::ReceivedSocketData(ByteSpanConst data) {
  // TODO avoid adding if pending data is empty.
  pending_received_data.insert(pending_received_data.end(), data.begin(), data.end());

  // And try and process this data.
  std::size_t bytes_consumed = 0;
  while (bytes_consumed < pending_received_data.size()) {
    if (incoming_handshake_state == IncomingHandshakeState::FINISHED) {
      // This peer has finished their handshake, so is now sending actual data.
      if (outgoing_handshake_state == OutgoingHandshakeState::FINISHED) {
        // We have also finished our handshake, so we trust this peer. Receive the payload.
        DEBUG_ASSERT(verified_peer_address);
        std::size_t bytes_received =
            peer_network_transport.receive_interface.TryReceiveDataFromPeer(
                ip_hash, *verified_peer_address,
                ByteSpanConst(pending_received_data.data() + bytes_consumed,
                              pending_received_data.size() - bytes_consumed));
        if (bytes_received == 0) {
          // The network could not recieve more data on this socket. Stop.
          break;
        }

        bytes_consumed += bytes_received;
        RELEASE_ASSERT(bytes_consumed <= pending_received_data.size());
      } else {
        // We have not yet verified our handshake, so we don't yet trust this peer. Hold onto
        // the data.
        break;
      }
    } else {
      // The peer has not finished their handshake yet, so they will be sending us a handshake
      // message.
      HandshakeMessage handshake_message;
      smash::SmashDecoder reader{ByteSpanConst(pending_received_data.data() + bytes_consumed,
                                               pending_received_data.size() - bytes_consumed)};
      if (!reader.TryRead(handshake_message)) {
        // We could not deserialise a message.
        break;
      }
      bytes_consumed += reader.BytesRead();
      RELEASE_ASSERT(bytes_consumed <= pending_received_data.size());

      bool success = Match(
          handshake_message,
          [&](const SendChallengeHandshakeMessage& message) {
            // The peer is sending us a challenge.
            if (incoming_handshake_state != IncomingHandshakeState::WAITING_TO_RECEIVE_CHALLENGE) {
              // We were not expecting this.
              return false;
            }

            if (message.network_id != peer_network_transport.network_id) {
              // This peer is on a different network ID to us.
              return false;
            }

            // Sign this challenge.
            ecdsa::Signature signature = ecdsa::CreateSignature(
                GetChallengeSignatureHash(message.challenge),
                peer_network_transport.our_private_keys.GetECDSAPrivateKey());

            // And send this back.
            socket.Write(smash::SerialiseToVector<HandshakeMessage>(
                RespondToChallengeHandshakeMessage{signature}));

            // We are now ready to finish the peers handshake.
            incoming_handshake_state = IncomingHandshakeState::READY_TO_FINISH;
            return true;
          },
          [&](const RespondToChallengeHandshakeMessage& message) {
            // The peer is responding to our challenge.
            if (outgoing_handshake_state !=
                OutgoingHandshakeState::WAITING_FOR_CHALLENGE_RESPONSE) {
              // We were not expecting this.
              return false;
            }

            // Pull the address out of the signature.
            RELEASE_ASSERT(sent_challenge);
            Optional<Address> peer_address = ecdsa::RecoverAddressFromSignature(
                GetChallengeSignatureHash(*sent_challenge), message.signature);
            if (!peer_address) {
              // The signature was invalid.
              return false;
            }

            // Check this against our expected address for this connection.
            if (expected_peer_address && *peer_address != *expected_peer_address) {
              spdlog::warn(
                  "Node did not get the expected address on a peer connection: {} vs {}. Closing "
                  "the connection.",
                  *peer_address, *expected_peer_address);
              return false;
            }

            // This is now a verified connection (although not trusted as somebody can still man
            // in the middle).
            RELEASE_ASSERT(!verified_peer_address);
            verified_peer_address = peer_address;

            // Mark that we are ready to finish.
            outgoing_handshake_state = OutgoingHandshakeState::READY_TO_FINISH;

            // Notify the network that this socket has been verified.
            peer_network_transport.ConnectionVerifiedPeerAddress(*this);
            return true;
          },
          [&](const FinishedHandshakeMessage& message) {
            // The peer is telling us they have finished the handshake (and have verified our
            // address). All future messages will be payload.
            if (incoming_handshake_state != IncomingHandshakeState::READY_TO_FINISH) {
              // We were not expecting this.
              return false;
            }

            spdlog::info("PeerNetwork successfully completed handshake with {}",
                         *verified_peer_address);
            incoming_handshake_state = IncomingHandshakeState::FINISHED;
            ip_hash = BLAKE3::HashData(socket.GetRemoteAddress(false));
            return true;
          },
          [](const TaggedVariantUnknownValue&) {
            // Drop unknown messages.
            return true;
          });
      if (!success) {
        spdlog::info("Invalid handshake, closing socket");
        Close();
        return;
      }
    }

    if (incoming_handshake_state == IncomingHandshakeState::READY_TO_FINISH &&
        outgoing_handshake_state == OutgoingHandshakeState::READY_TO_FINISH) {
      // Both handshakes are now ready to finish. Send a finished message to the peer (who is
      // also going to send one to us).
      socket.Write(smash::SerialiseToVector<HandshakeMessage>(FinishedHandshakeMessage{}));

      // And move our outgoing handshake state to finished.
      outgoing_handshake_state = OutgoingHandshakeState::FINISHED;
    }
  }

  // Remove the consumed data.
  pending_received_data.erase(pending_received_data.begin(),
                              pending_received_data.begin() + bytes_consumed);
}

void PeerNetworkTransport::ConnectionData::Close() {
  socket.Close();
}

std::uint64_t PeerNetworkTransport::ConnectionData::GetApproximateBytesUsedByConnection() const {
  return socket.GetNumBytesInWriteQueue() + pending_received_data.size();
}

Hash PeerNetworkTransport::ConnectionData::GetChallengeSignatureHash(const Hash& challenge) {
  // We combine the challenge with a salt otherwise you could get this peer to sign any message.
  return smash::HashMessage<"somnia_peer_transport_salt">(challenge);
}

void PeerNetworkTransport::OnSocketConnected(event_loop::TcpSocket<ConnectionData>& socket) {
  spdlog::debug("PeerNetwork opening socket with addresses remote: {} local: {}",
                socket.GetRemoteAddress(), socket.GetLocalAddress());

  if (!socket.connection_data) {
    // This was a connection made to us. Create the connection data without requiring an address.
    RELEASE_ASSERT(!owned_client_sockets.count(&socket));
    socket.connection_data = std::make_unique<ConnectionData>(*this, socket, std::nullopt);
  }

  auto tracked_connection = connection_tracker.TryAddConnection(
      socket.GetRemoteAddress(false), [socket_ptr = &socket] { socket_ptr->Close(); });
  if (!tracked_connection) {
    spdlog::debug("Couldn't add connection to tracker");
    socket.Close();
    return;
  }

  socket.connection_data->tracked_connection = std::move(tracked_connection);

  // Mark the connection data as connected.
  socket.connection_data->OnConnected();

  // And add it to the set of unverified connections.
  RELEASE_ASSERT(!unverified_connections.count(socket.connection_data.get()));
  unverified_connections.emplace(socket.connection_data.get());

  // Set the settings which we want for the peer network.
  socket.EnableNoDelay();
  socket.EnableKeepAlive(std::chrono::hours(1));
}

void PeerNetworkTransport::OnSocketFailedToConnect(event_loop::TcpSocket<ConnectionData>& socket) {
  // Nothing to do.
}

void PeerNetworkTransport::OnSocketClosed(event_loop::TcpSocket<ConnectionData>& socket) {
  RELEASE_ASSERT(socket.connection_data);
  ConnectionData& connection_data = *socket.connection_data;

  connection_tracker.ConnectionClosed(std::move(connection_data.tracked_connection));

  if (connection_data.GetVerifiedPeerAddress()) {
    spdlog::info("PeerNetwork closing socket to peer {}",
                 *socket.connection_data->GetVerifiedPeerAddress());

    // This connection must be in the PeerData for this verified peer. Remove it.
    PeerData& peer_data = peers.at(*connection_data.GetVerifiedPeerAddress());
    RELEASE_ASSERT(peer_data.verified_connections.count(&connection_data));
    peer_data.verified_connections.erase(&connection_data);

    if (peer_data.verified_connections.empty()) {
      // This was the last verified connection for this peer. Remove the peer as a connected peer.
      std::lock_guard guard{currently_connected_peers_lock};
      RELEASE_ASSERT(currently_connected_peers.count(*connection_data.GetVerifiedPeerAddress()));
      currently_connected_peers.erase(*connection_data.GetVerifiedPeerAddress());
    }
  } else {
    spdlog::info("PeerNetwork closing socket to unknown peer");

    // This connection must be in the unverified connections set.
    RELEASE_ASSERT(unverified_connections.count(socket.connection_data.get()));
    unverified_connections.erase(socket.connection_data.get());
  }

  if (owned_client_sockets.count(&socket)) {
    // This was a client socket. Free the memory.
    owned_client_sockets.erase(&socket);
  }
}

void PeerNetworkTransport::OnSocketReceiveData(event_loop::TcpSocket<ConnectionData>& socket,
                                               ByteSpanConst data) {
  // Forward the data to the socket.
  DEBUG_ASSERT(socket.connection_data);

  std::uint64_t bytes_used_by_socket =
      socket.connection_data->GetApproximateBytesUsedByConnection();

  // If when receiving more data from the peer it reaches it's limit we
  // avoid receiving this last set of data
  if (!socket.connection_data->tracked_connection->TrySetNumBytesUsedByConnection(
          bytes_used_by_socket + data.size())) {
    return;
  }

  socket.connection_data->ReceivedSocketData(data);
}

void PeerNetworkTransport::ConnectionVerifiedPeerAddress(ConnectionData& connection_data) {
  RELEASE_ASSERT(unverified_connections.count(&connection_data));
  unverified_connections.erase(&connection_data);

  // Get or create this peer data.
  RELEASE_ASSERT(connection_data.GetVerifiedPeerAddress());
  const Address& peer_address = *connection_data.GetVerifiedPeerAddress();
  PeerData& peer_data = peers[peer_address];

  // And add this connection for this peer.
  RELEASE_ASSERT(!peer_data.verified_connections.count(&connection_data));
  peer_data.verified_connections.emplace(&connection_data);

  // And set this peer as a connected peer.
  std::lock_guard guard{currently_connected_peers_lock};
  currently_connected_peers.insert(*connection_data.GetVerifiedPeerAddress());
  peer_connection_throttler.policy.Erase(*connection_data.GetVerifiedPeerAddress());
}

void PeerNetworkTransport::UpdateNumBytesUsedByConnections() {
  std::uint64_t num_bytes = 0;

  // Add the verified connections.
  for (const auto& [_, peer] : peers) {
    for (const auto* connection : peer.verified_connections) {
      num_bytes += connection->GetApproximateBytesUsedByConnection();
    }
  }

  // Add the unverified connections.
  for (const auto* connection : unverified_connections) {
    num_bytes += connection->GetApproximateBytesUsedByConnection();
  }

  // And update the value.
  approximate_bytes_in_connections = num_bytes;
}

}  // namespace somnia