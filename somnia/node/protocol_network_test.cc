#include "somnia/node/protocol_network.h"
#include "somnia/node/node_actor_manager.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/transport/peer_network.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <string>

using namespace somnia;

struct ProtocolNetworkTest : public ::testing::Test {
  ChainParameters chain_parameters = []() {
    ChainParameters chain_parameters;
    ChainParametersLoader::ApplyLocalChainParameters(chain_parameters);
    chain_parameters.local_parameters.connect_to_peers = false;
    chain_parameters.local_parameters.throttler_parameters.messages_period_length =
        std::chrono::milliseconds(0);
    chain_parameters.local_parameters.throttler_parameters.bytes_period_length =
        std::chrono::milliseconds(0);
    return chain_parameters;
  }();
  EpochManager epoch_manager{chain_parameters};
  crypto::PrivateKeys our_private_keys = crypto::PrivateKeys::GenerateRandomKeys();
  NodeActorManager node_actor_manager{chain_parameters, our_private_keys, epoch_manager};
  ChainParameters protocol_network_chain_parameters = []() {
    ChainParameters chain_parameters;
    ChainParametersLoader::ApplyLocalChainParameters(chain_parameters);
    chain_parameters.local_parameters.connect_to_peers = false;
    chain_parameters.local_parameters.protocol_listen_port = 9010;
    chain_parameters.local_parameters.throttler_parameters.messages_period_length =
        std::chrono::milliseconds(0);
    chain_parameters.local_parameters.throttler_parameters.bytes_period_length =
        std::chrono::milliseconds(0);
    chain_parameters.local_parameters.throttler_parameters
        .max_consensus_manager_message_bytes_per_period = 10 * 1024 * 1024;
    return chain_parameters;
  }();
  ProtocolNetwork protocol_network{node_actor_manager, protocol_network_chain_parameters,
                                   our_private_keys};

  template <typename T>
  void RunRequestCountDDoS(std::size_t run, std::size_t max_requests,
                           std::size_t requests_per_period, const std::string& metric_name,
                           T message = T{}) {
    // We are going to manually tick.
    ThrottlerRegistry::Instance().StopTick();

    smash::SmashEncoder encoder;
    encoder.WriteVariantElement<ProtocolMessage, T>(message);
    ByteSpanConst data = encoder.GetBuffer();

    std::vector<Hash> ip_hashes = {Hash{0}, Hash{1}, Hash{2}, Hash{3}, Hash{4}};
    for (const auto& ip_hash : ip_hashes) {
      for (std::size_t i = 0; i < max_requests; i++) {
        protocol_network.TryReceiveDataFromPeer(ip_hash, our_private_keys.GetAddress(), data);
      }
    }

    bool result = false;
    ThrottlerRegistry::Instance().ForEachThrottler([&](auto& throttler) {
      if (throttler.Name() != metric_name) {
        return;
      }
      if (throttler.GetMetric().Get() ==
          (max_requests - requests_per_period) * ip_hashes.size() * run) {
        result = true;
      }
    });
    ASSERT_TRUE(result) << "Expected metric " << metric_name << " to be equal to "
                        << (max_requests - requests_per_period) * ip_hashes.size() * run
                        << ", but it was not.";

    ThrottlerRegistry::Instance().Tick();
  }
};

TEST_F(ProtocolNetworkTest, DataChainHeartbeatMessageRequestCountDDoS) {
  constexpr std::size_t kMaxRequests = 100;
  RunRequestCountDDoS<DataChain::DataChainHeartbeat>(
      1, kMaxRequests,
      chain_parameters.local_parameters.throttler_parameters
          .max_data_chain_heartbeat_requests_per_period,
      "ingress_data_chain_heartbeats_per_request");
  RunRequestCountDDoS<DataChain::DataChainHeartbeat>(
      2, kMaxRequests,
      chain_parameters.local_parameters.throttler_parameters
          .max_data_chain_heartbeat_requests_per_period,
      "ingress_data_chain_heartbeats_per_request");
}

TEST_F(ProtocolNetworkTest, ConsensusMessageRequestCountDDoS) {
  constexpr std::size_t kMaxRequests = 20000;

  ConsensusManagerMessage message;
  ConsensusManagerHeartbeatMessage heartbeat_message;
  heartbeat_message.sender = our_private_keys.GetAddress();
  heartbeat_message.epoch_number = 1;
  message = heartbeat_message;

  RunRequestCountDDoS<ConsensusManagerMessage>(
      1, kMaxRequests,
      chain_parameters.local_parameters.throttler_parameters
          .max_consensus_manager_messages_per_period,
      "ingress_consensus_manager_messages_per_request", message);
  RunRequestCountDDoS<ConsensusManagerMessage>(
      2, kMaxRequests,
      chain_parameters.local_parameters.throttler_parameters
          .max_consensus_manager_messages_per_period,
      "ingress_consensus_manager_messages_per_request", message);
}

TEST_F(ProtocolNetworkTest, ConsensusMessageRequestSizeDDoS) {
  // We are going to manually tick.
  ThrottlerRegistry::Instance().StopTick();

  ConsensusManagerMessage message;
  ConsensusPbftMessage pbft_message;
  pbft_message.serialised_pbft_message = std::vector<std::uint8_t>(
      protocol_network_chain_parameters.local_parameters.throttler_parameters
              .max_consensus_manager_message_bytes_per_period +
          1,
      0x01);
  message = pbft_message;

  smash::SmashEncoder encoder;
  encoder.WriteVariantElement<ProtocolMessage, ConsensusManagerMessage>(message);
  ByteSpanConst data = encoder.GetBuffer();

  // This one should go through the throttler.
  protocol_network.TryReceiveDataFromPeer(Hash{0}, our_private_keys.GetAddress(), data);
  // The second one should be throttled.
  protocol_network.TryReceiveDataFromPeer(Hash{0}, our_private_keys.GetAddress(), data);

  ThrottlerRegistry::Instance().Tick();

  // This one should go through the throttler.
  protocol_network.TryReceiveDataFromPeer(Hash{0}, our_private_keys.GetAddress(), data);

  bool result = false;
  ThrottlerRegistry::Instance().ForEachThrottler([&](auto& throttler) {
    if (throttler.Name() != "ingress_consensus_manager_messages_per_size") {
      return;
    }
    // We should have at least one request that was throttled.
    if (throttler.GetMetric().Get() == 1) {
      result = true;
    }
  });
  ASSERT_TRUE(result) << "Expected metric ingress_consensus_manager_messages "
                      << "to have at least one throttled request, "
                      << "but it did not.";
}

TEST_F(ProtocolNetworkTest, StorageDatabaseProtocolSharingMessageRequestCountDDoS) {
  constexpr std::size_t kMaxRequests = 20000;

  StorageDatabaseProtocolSharingMessage message;
  message.storage_key_type = StorageKeyType::SNAPSHOT_BLOB;
  message.message = ResourceSystemBase::ObjectAvailableMessage{};

  RunRequestCountDDoS<StorageDatabaseProtocolSharingMessage>(
      1, kMaxRequests,
      chain_parameters.local_parameters.throttler_parameters
          .max_storage_database_protocol_sharing_requests_per_period,
      "ingress_storage_database_protocol_sharing_per_request", message);
  RunRequestCountDDoS<StorageDatabaseProtocolSharingMessage>(
      2, kMaxRequests,
      chain_parameters.local_parameters.throttler_parameters
          .max_storage_database_protocol_sharing_requests_per_period,
      "ingress_storage_database_protocol_sharing_per_request", message);
}

TEST_F(ProtocolNetworkTest, ProtocolNetworkConnectionTrackerIntegration) {
  std::vector<std::unique_ptr<NodeActorManager>> nodes;
  std::vector<crypto::PrivateKeys> keys;
  std::vector<ChainParameters> params;

  // This creates all the necessary nodes
  // The first one is the main node used to test the connection tracker integration
  // The last one is expected trigger the connection tracker to kick connection
  for (int i = 0; i < 4; i++) {
    keys.emplace_back(crypto::PrivateKeys::GenerateRandomKeys());
    params.push_back(protocol_network_chain_parameters);

    params[i].local_parameters.protocol_listen_port = 9051 + (i * 10);
    params[i].local_parameters.data_listen_port = 9101 + (i * 10);
    params[i].local_parameters.api_http_port = 9201 + (i * 10);
    params[i].local_parameters.api_websocket_port = 9301 + (i * 10);
    params[i].local_parameters.storage_database_directory =
        fmt::format("/tmp/somnia_{}_{}", keys[i].GetAddress(), RandomHash());

    // Since this is the tested node we set the parameters only for this node
    if (i == 0) {
      auto& tracker_params = params[i].local_parameters.protocol_connection_tracker_parameters;
      tracker_params.max_connections = 2;
    }

    nodes.emplace_back(std::make_unique<NodeActorManager>(params[i], keys[i], epoch_manager));
  }

  auto& main_network = nodes[0]->protocol_network.GetAsyncProtocolNetwork();

  // We add the rest of the nodes and we expect the last one to not be added
  for (int i = 1; i < 4; i++) {
    main_network.ConnectToPeer(keys[i].GetAddress(), "127.0.0." + std::to_string(i),
                               params[i].local_parameters.protocol_listen_port);
  }

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  ASSERT_EQ(nodes[0]->protocol_network.GetAsyncProtocolNetwork().GetConnectedPeers().size(), 2)
      << "Main node should have 2 connections";
}

TEST_F(ProtocolNetworkTest, ProtocolNetworkMemoryLimitIntegration) {
  std::vector<std::unique_ptr<NodeActorManager>> nodes;
  std::vector<crypto::PrivateKeys> keys;
  std::vector<ChainParameters> params;

  // This creates all the necessary nodes
  // The first one is the main node used to test the connection tracker integration
  // The last one is expected trigger the connection tracker to kick connection
  for (int i = 0; i < 4; i++) {
    keys.emplace_back(crypto::PrivateKeys::GenerateRandomKeys());
    params.push_back(protocol_network_chain_parameters);

    params[i].local_parameters.protocol_listen_port = 9051 + (i * 10);
    params[i].local_parameters.data_listen_port = 9101 + (i * 10);
    params[i].local_parameters.api_http_port = 9201 + (i * 10);
    params[i].local_parameters.api_websocket_port = 9301 + (i * 10);
    params[i].local_parameters.storage_database_directory =
        fmt::format("/tmp/somnia_{}_{}", keys[i].GetAddress(), RandomHash());

    // Since this is the tested node we set the parameters only for this node
    if (i == 0) {
      auto& tracker_params = params[i].local_parameters.protocol_connection_tracker_parameters;
      tracker_params.max_connections = 10;
      tracker_params.max_bytes_across_all_connections = 5 * 2 * 1024;
    }

    nodes.emplace_back(std::make_unique<NodeActorManager>(params[i], keys[i], epoch_manager));
  }

  auto& main_network = nodes[0]->protocol_network.GetAsyncProtocolNetwork();

  for (int i = 1; i < 4; i++) {
    main_network.ConnectToPeer(keys[i].GetAddress(), "127.0.0." + std::to_string(i),
                               params[i].local_parameters.protocol_listen_port);
  }

  while (nodes[0]->protocol_network.GetAsyncProtocolNetwork().GetConnectedPeers().size() < 3) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  std::vector<std::uint8_t> large_message(1024, 0xAB);

  // Stress test for the nodes
  for (int round = 0; round < 5; round++) {
    for (int i = 1; i < 4; i++) {
      auto& peer_network = nodes[i]->protocol_network.GetAsyncProtocolNetwork();

      // Generate valid consensus messages
      ConsensusManagerMessage message;
      ConsensusManagerHeartbeatMessage heartbeat;
      heartbeat.sender = keys[i].GetAddress();
      heartbeat.epoch_number = 1;
      message = heartbeat;

      smash::SmashEncoder encoder;
      for (int j = 0; j < 100; j++) {
        encoder.WriteVariantElement<ProtocolMessage, ConsensusManagerMessage>(message);
      }

      // Send batched payload to test node
      ByteSpanConst span = encoder.GetBuffer();
      std::vector<std::uint8_t> data(span.begin(), span.end());
      peer_network.TrySendToPeer(keys[0].GetAddress(), data);
      peer_network.FlushMessages();
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  }

  // Verify memory limit enforcement
  std::uint64_t final_connections =
      nodes[0]->protocol_network.GetAsyncProtocolNetwork().GetConnectedPeers().size();

  // Since we reach the limit of memory used we expect a node to be kicked
  ASSERT_EQ(final_connections, 2);
}