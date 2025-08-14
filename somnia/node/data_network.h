#pragma once

#include "protocol_network.h"
#include "somnia/data_chains/data_chain_compressor.h"

namespace somnia {

// The DataNetwork is responsible for running the data chain peer network.
struct DataNetwork : public PeerNetworkTransport::ReceiveInterface {
  DataNetwork(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
              const crypto::PrivateKeys& our_private_keys);

  // Only thread safe methods must be called on this transport.
  PeerNetworkTransport& GetAsyncDataNetwork();
  void Start();
  void Stop();

private:
  NodeActorManager& node_actor_manager;
  event_loop::EventLoop event_loop{"data_network"};
  ServerConnectionTracker server_connection_tracker;
  PeerNetworkTransport data_network;
  std::unique_ptr<BackgroundThread> event_loop_thread;

  virtual std::uint64_t TryReceiveDataFromPeer(Hash ip_hash, const Address& sender,
                                               ByteSpanConst data) override;
};

}  // namespace somnia