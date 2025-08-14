#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/event_loop/delegate.h"
#include "somnia/event_loop/event_loop.h"
#include "somnia/event_loop/tcp.h"
#include "somnia/event_loop/throttler.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/transport/peer_network_parameters.h"
#include "somnia/transport/peer_network_transport_interface.h"
#include "somnia/transport/server_connection_tracker.h"
#include <memory>

namespace somnia {

struct ExponentialBackoffPolicy final {
  ExponentialBackoffPolicy() = default;
  ExponentialBackoffPolicy(std::chrono::milliseconds tick_period,
                           std::chrono::milliseconds initial_backoff_period,
                           std::chrono::milliseconds max_backoff_period);

  bool ShouldDrop(const Address& address,
                  MonotonicClock::time_point current_time = MonotonicClock::now());
  void Erase(const Address& address);
  std::size_t Size() const;
  void Tick(MonotonicClock::time_point now = MonotonicClock::now());

  std::chrono::milliseconds tick_period = std::chrono::milliseconds(100);
  std::chrono::milliseconds initial_backoff_period = std::chrono::milliseconds(100);
  std::chrono::milliseconds max_backoff_period = std::chrono::seconds(30);
  std::chrono::milliseconds ttl = std::chrono::seconds(60);
  mutable FastLock m;
  using ValueType = std::pair<MonotonicClock::time_point, std::chrono::milliseconds>;
  // Maps Address to (last request time, backoff period)
  UnorderedMap<Address, ValueType> per_address;
};

// A `PeerNetworkTransport` allows a node to send data to and from all peers in a network, keyed
// by their blockchain address. It runs a server transport, and can either be connected to a peer
// via the server transport, or as a client connection to the peer's server.
//
// There is no guarantee of delivery of a message, and messages can be entirely re-ordered.
struct PeerNetworkTransport : PeerNetworkTransportInterface {
  struct ReceiveInterface {
    virtual ~ReceiveInterface() = default;

    // This should return the number of bytes that were able to be consumed.
    virtual std::uint64_t TryReceiveDataFromPeer(Hash ip_hash, const Address& sender,
                                                 ByteSpanConst data) = 0;
  };

  explicit PeerNetworkTransport(const PeerNetworkParameters& parameters,
                                const crypto::PrivateKeys& our_private_keys, uint256 network_id,
                                event_loop::EventLoop& event_loop,
                                ServerConnectionTracker& server_connection_tracker,
                                ReceiveInterface& receive_interface,
                                const std::string& listen_hostname, std::uint16_t listen_port);
  ~PeerNetworkTransport();

  // Prevent copying and moving.
  NON_COPYABLE_OR_MOVABLE(PeerNetworkTransport)

  // This method can be called from any thread.
  virtual UnorderedSet<HashableAddress> GetConnectedPeers() override;
  // This method can be called from any thread.
  void ConnectToPeer(const Address& address, const std::string& hostname, std::uint16_t port);
  // This can be called from any thread. FlushMessages must be called at some point after sending
  // this message.
  virtual void TrySendToPeer(const Address& peer, std::vector<std::uint8_t> message) override;
  // This can be called from any thread.
  virtual void FlushMessages() override;
  virtual std::uint64_t GetApproximateBytesUsedByNetwork() const override;
  mutable Throttler<ExponentialBackoffPolicy> peer_connection_throttler;

private:
  ServerConnectionTracker& connection_tracker;

protected:
  // This is the data stored for each TCP connection in the network. It is responsible for
  // negotiating the handshake which verifies who the peer is.
  struct ConnectionData {
    ConnectionData(PeerNetworkTransport& peer_network_transport,
                   event_loop::TcpSocket<ConnectionData>& socket,
                   Optional<Address> expected_peer_address);

    void OnConnected();
    const Optional<Address>& GetVerifiedPeerAddress() const;
    bool IsConnected() const;
    RealClock::time_point GetStartTime() const;
    void SendData(std::vector<std::uint8_t> data);
    void ReceivedSocketData(ByteSpanConst data);
    void Close();
    std::uint64_t GetApproximateBytesUsedByConnection() const;
    std::shared_ptr<ServerConnectionTracker::Connection> tracked_connection;

  private:
    // Both sides of the connection do a handshake to prove who they are.
    struct SendChallengeHandshakeMessage {
      Hash challenge;
      uint256 network_id;

      auto CollectProperties() const {
        return smash::Properties(challenge, smash::Tombstone<smash::TombstonedStruct>(),
                                 network_id);
      }
    };
    struct RespondToChallengeHandshakeMessage {
      ecdsa::Signature signature;

      auto CollectProperties() const {
        return smash::Properties(signature);
      }
    };
    struct FinishedHandshakeMessage {
      auto CollectProperties() const {
        return smash::Properties();
      }
    };
    using HandshakeMessage = TaggedVariant<TaggedElement<SendChallengeHandshakeMessage, 1>,
                                           TaggedElement<RespondToChallengeHandshakeMessage, 2>,
                                           TaggedElement<FinishedHandshakeMessage, 3>>;

    enum class OutgoingHandshakeState {
      WAITING_TO_SEND_CHALLENGE,
      WAITING_FOR_CHALLENGE_RESPONSE,
      READY_TO_FINISH,
      FINISHED
    };
    enum class IncomingHandshakeState { WAITING_TO_RECEIVE_CHALLENGE, READY_TO_FINISH, FINISHED };

    PeerNetworkTransport& peer_network_transport;
    event_loop::TcpSocket<ConnectionData>& socket;
    OutgoingHandshakeState outgoing_handshake_state =
        OutgoingHandshakeState::WAITING_TO_SEND_CHALLENGE;
    IncomingHandshakeState incoming_handshake_state =
        IncomingHandshakeState::WAITING_TO_RECEIVE_CHALLENGE;
    RealClock::time_point connection_start_time;
    Optional<Address> expected_peer_address;
    Optional<Hash> sent_challenge;
    Optional<Address> verified_peer_address;
    // This is the data which we have received but could not process.
    std::vector<std::uint8_t> pending_received_data;
    Hash ip_hash;

    static Hash GetChallengeSignatureHash(const Hash& challenge);
  };

  // This is the interface that the TCP sockets callback to us on. It just passes back up to the
  // peer network transport.
  struct SocketInterface : public event_loop::TcpSocket<ConnectionData>::Interface {
    SocketInterface(PeerNetworkTransport& peer_network_transport)
    : peer_network_transport{peer_network_transport} {}

    virtual bool OnSocketConnected(event_loop::TcpSocket<ConnectionData>& socket) override {
      peer_network_transport.OnSocketConnected(socket);
      return true;
    }

    virtual void OnSocketFailedToConnect(event_loop::TcpSocket<ConnectionData>& socket) override {
      peer_network_transport.OnSocketFailedToConnect(socket);
    }

    virtual void OnSocketClosed(event_loop::TcpSocket<ConnectionData>& socket) override {
      peer_network_transport.OnSocketClosed(socket);
    }

    virtual void OnSocketReceiveData(event_loop::TcpSocket<ConnectionData>& socket,
                                     ByteSpanConst data) override {
      peer_network_transport.OnSocketReceiveData(socket, data);
    }

  private:
    PeerNetworkTransport& peer_network_transport;
  };

  // This is a queued request to connect to a specific node.
  struct ConnectionRequest {
    Address address;
    std::string hostname;
    std::uint16_t port;

    bool operator==(const ConnectionRequest& other) const = default;
    bool operator!=(const ConnectionRequest& other) const = default;

    struct Hasher final {
      std::size_t operator()(const ConnectionRequest& request) const {
        return absl::HashOf(request.address, request.hostname, request.port);
      }
    };
  };

  // This is a write which has been asynchronously submitted, and will be processed by the event
  // loop.
  struct SendMessage {
    Address peer;
    std::vector<std::uint8_t> data;
  };

  // These hold the connections which have been verified to be a particular peer.
  struct PeerData {
    UnorderedSet<ConnectionData*> verified_connections;
  };

  crypto::PrivateKeys our_private_keys;
  uint256 network_id;
  event_loop::EventLoop& event_loop;
  ReceiveInterface& receive_interface;
  SocketInterface socket_interface{*this};
  // Each `ConnectionData` is owned by the TcpServer, who notifies before they are deleted.
  UnorderedSet<ConnectionData*> unverified_connections;
  UnorderedMap<HashableAddress, PeerData> peers;
  UnorderedSet<HashableAddress> currently_connected_peers;
  FastLock currently_connected_peers_lock;
  moodycamel::ConcurrentQueue<SendMessage> send_message_queue;
  FastLock connect_to_peer_lock;
  UnorderedSet<ConnectionRequest, ConnectionRequest::Hasher> connect_to_peer_queue;
  std::unique_ptr<event_loop::Delegate> flush_messages_delegate;
  std::unique_ptr<event_loop::Delegate> flush_connection_requests_delegate;
  // This is the server which other peers connect to to talk to us.
  std::unique_ptr<event_loop::TcpServer<ConnectionData>> server;
  // This stores the memory for the non-server sockets which are used as clients.
  UnorderedMap<event_loop::TcpSocket<ConnectionData>*,
               std::unique_ptr<event_loop::TcpSocket<ConnectionData>>>
      owned_client_sockets;
  std::atomic<std::int64_t> approximate_bytes_in_send_queue = 0;
  std::atomic<std::int64_t> approximate_bytes_in_connections = 0;

  // This method is not thread safe.
  void ConnectToPeerOnEventLoopThread(const ConnectionRequest& connection_request);
  // This method is not thread safe.
  bool IsConnectedToPeerOnEventLoopThread(const Address& peer) const;
  // This method is not thread safe. This will immediately flush the message.
  void TrySendToPeerOnEventLoopThread(const Address& peer, std::vector<std::uint8_t> message);
  void OnSocketConnected(event_loop::TcpSocket<ConnectionData>& socket);
  void OnSocketFailedToConnect(event_loop::TcpSocket<ConnectionData>& socket);
  void OnSocketClosed(event_loop::TcpSocket<ConnectionData>& socket);
  void OnSocketReceiveData(event_loop::TcpSocket<ConnectionData>& socket, ByteSpanConst data);
  void ConnectionVerifiedPeerAddress(ConnectionData& connection_data);
  void UpdateNumBytesUsedByConnections();
};

struct MockedPeerNetworkTransport : PeerNetworkTransportInterface {
  UnorderedMap<Address, std::vector<std::vector<std::uint8_t>>> messages_sent_to_each_peer;
  UnorderedSet<HashableAddress> all_connected_peers;

  virtual void TrySendToPeer(const Address& peer, std::vector<std::uint8_t> message) override {
    messages_sent_to_each_peer[peer].emplace_back(std::move(message));
  }

  virtual void FlushMessages() override {}

  virtual UnorderedSet<HashableAddress> GetConnectedPeers() override {
    return all_connected_peers;
  }

  virtual std::uint64_t GetApproximateBytesUsedByNetwork() const override {
    return 0;
  }
};

}  // namespace somnia