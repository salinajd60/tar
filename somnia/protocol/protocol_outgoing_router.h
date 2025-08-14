#pragma once

#include "somnia/lib/address.h"
#include "somnia/transport/peer_network_transport_interface.h"

namespace somnia {

// This is implemented for all of the appropriate types in `protocol_message.h`, as that header can
// include the protocol types themselves.
template <typename T>
struct ProtocolMessageSerialiser {
  static void EncodeProtocolMessage(smash::SmashEncoder& encoder, const T& message);
};

// This is responsible for sending typed messages to peers.
struct ProtocolOutgoingRouter {
  ProtocolOutgoingRouter(Address our_address, PeerNetworkTransportInterface& peer_network_transport)
  : our_address{our_address}, peer_network_transport{peer_network_transport} {}

  template <typename T>
  void SendMessageToPeer(const Address& peer, const T& value) {
    auto& writer = GetPeerWriter(peer);
    std::size_t num_bytes_before_encode = writer.NumBytesEncoded();
    ProtocolMessageSerialiser<T>::EncodeProtocolMessage(writer, value);
    total_pending_bytes += writer.NumBytesEncoded() - num_bytes_before_encode;
  }

  template <typename T>
  void BroadcastMessageToAllPeers(const T& value, bool include_ourselves = false) {
    // Serialise the message into a dedicated encoder.
    static thread_local smash::SmashEncoder encoder;
    encoder.Reset();
    ProtocolMessageSerialiser<T>::EncodeProtocolMessage(encoder, value);

    // And send to all connected peers, except us.
    for (const auto& peer : all_connected_peers) {
      if (peer != our_address || include_ourselves) {
        GetPeerWriter(peer).WriteBytes(encoder.GetBuffer().data(), encoder.GetBuffer().size());
        total_pending_bytes += encoder.GetBuffer().size();
      }
    }
  }

  template <typename T>
  void BroadcastMessageToPeers(const std::vector<Address>& peers, const T& value) {
    // Serialise the message into a dedicated encoder.
    static thread_local smash::SmashEncoder encoder;
    encoder.Reset();
    ProtocolMessageSerialiser<T>::EncodeProtocolMessage(encoder, value);

    // And send to the peers, excluding us.
    for (const auto& peer : peers) {
      if (peer != our_address) {
        GetPeerWriter(peer).WriteBytes(encoder.GetBuffer().data(), encoder.GetBuffer().size());
        total_pending_bytes += encoder.GetBuffer().size();
      }
    }
  }

  void FlushMessagesToPeer(const Address& peer) {
    auto it = pending_writers.find(peer);
    if (it != pending_writers.end()) {
      // Flush this peer.
      auto& writer = it->second;
      RELEASE_ASSERT(total_pending_bytes >= writer.NumBytesEncoded());
      total_pending_bytes -= writer.NumBytesEncoded();
      std::vector<std::uint8_t> data;
      writer.MoveIntoVector(data);
      peer_network_transport.TrySendToPeer(peer, std::move(data));
      peer_network_transport.FlushMessages();

      // And remove the writer.
      pending_writers.erase(it);
    }
  }

  void FlushMessages() {
    // Flush all messages.
    for (auto& [address, writer] : pending_writers) {
      std::vector<std::uint8_t> data;
      writer.MoveIntoVector(data);
      peer_network_transport.TrySendToPeer(address.address, std::move(data));
    }
    if (pending_writers.size() > 0) {
      peer_network_transport.FlushMessages();
    }
    pending_writers.clear();

    // Update the connected peers, so we know who to broadcast messages to.
    all_connected_peers.clear();
    for (const auto& address : peer_network_transport.GetConnectedPeers()) {
      all_connected_peers.emplace_back(address.address);
    }

    // And clear the pending bytes.
    total_pending_bytes = 0;
  }

  const std::vector<Address>& GetAllConnectedPeers() const {
    return all_connected_peers;
  }

  std::size_t GetNumPendingBytes() const {
    return total_pending_bytes;
  }

private:
  Address our_address;
  PeerNetworkTransportInterface& peer_network_transport;
  UnorderedMap<HashableAddress, smash::SmashEncoder> pending_writers;
  std::vector<Address> all_connected_peers;
  std::size_t total_pending_bytes = 0;

  // This will create a pending writer if it does not exist.
  smash::SmashEncoder& GetPeerWriter(const Address& address) {
    auto it = pending_writers.find(address);
    if (it == pending_writers.end()) {
      // We don't have a writer yet.
      it = pending_writers.emplace(address, smash::SmashEncoder{}).first;
    }

    return it->second;
  }
};
}  // namespace somnia