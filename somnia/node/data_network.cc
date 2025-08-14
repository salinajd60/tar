#include "somnia/node/data_network.h"
#include "node_actor_manager.h"

namespace somnia {

inline ThreadUnsafeCounterMetric<std::uint64_t> kDataIngressBytes{"data_ingress_bytes"};

DataNetwork::DataNetwork(NodeActorManager& node_actor_manager,
                         const ChainParameters& chain_parameters,
                         const crypto::PrivateKeys& our_private_keys)
: node_actor_manager{node_actor_manager}
, server_connection_tracker{chain_parameters.local_parameters.data_connection_tracker_parameters}
, data_network{chain_parameters.local_parameters.peer_network_parameters,
               our_private_keys,
               chain_parameters.protocol_parameters.network_id,
               event_loop,
               server_connection_tracker,
               *this,
               chain_parameters.local_parameters.peer_listen_address,
               chain_parameters.local_parameters.data_listen_port} {}

PeerNetworkTransport& DataNetwork::GetAsyncDataNetwork() {
  return data_network;
}

void DataNetwork::Start() {
  // Start the event loop on a background thread.
  event_loop_thread =
      std::make_unique<BackgroundThread>("data_network", [this](const IsRunningFlag& running) {
        event_loop.SetRepeatedTimer(std::chrono::seconds(1),
                                    [this]() { server_connection_tracker.UpdateMetrics(); });
        event_loop.BlockingRunEventLoop(running);
      });
}

void DataNetwork::Stop() {
  // This will stop running the event pool.
  event_loop_thread.reset();
}

std::uint64_t DataNetwork::TryReceiveDataFromPeer(Hash ip_hash, const Address&,
                                                  ByteSpanConst data) {
  smash::SmashDecoder reader{data};
  std::uint64_t bytes_consumed_after_last_message = 0;

  // Try and read a serialised block.
  std::vector<std::uint8_t> serialised_block;
  while (reader.TryRead(serialised_block)) {
    node_actor_manager.peer_data_chain_actor.ForceNonBlockingSend(
        DataChainBlockReceived{std::move(serialised_block)});
    bytes_consumed_after_last_message = reader.BytesRead();
  }

  kDataIngressBytes.Increment(bytes_consumed_after_last_message);
  return bytes_consumed_after_last_message;
}

}  // namespace somnia