#include "peer_network.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

std::vector<std::uint8_t> DataFromString(std::string message) {
  std::vector<std::uint8_t> data;
  data.insert(data.end(), reinterpret_cast<const std::uint8_t*>(message.data()),
              reinterpret_cast<const std::uint8_t*>(message.data()) + message.size());
  return data;
}

std::string DataToString(ByteSpanConst data) {
  std::string value;
  value.insert(value.end(), reinterpret_cast<const char*>(data.data()),
               reinterpret_cast<const char*>(data.data()) + data.size());
  return value;
}

std::vector<std::uint8_t> IncrementingData() {
  static std::size_t next_command_index = 0;
  return DataFromString(std::string("command_") + std::to_string(next_command_index++));
}

TEST(TCPTest, PeerNetwork) {
  static constexpr uint256 kNetworkId = 100;

  struct PeerNetworkInterface : PeerNetworkTransport::ReceiveInterface {
    std::size_t num_messages_received = 0;

    virtual std::uint64_t TryReceiveDataFromPeer(Hash ip_hash, const Address& sender,
                                                 ByteSpanConst data) override {
      spdlog::info("received from {}: {}", AddressToHexString(sender), DataToString(data));
      num_messages_received++;
      return data.size();
    }
  };

  struct PeerData {
    Address address;
    std::string hostname;
    std::uint16_t port;
    std::unique_ptr<event_loop::EventLoop> event_loop;
    std::unique_ptr<ServerConnectionTracker> connection_tracker;
    std::unique_ptr<PeerNetworkInterface> peer_transport_interface;
    std::unique_ptr<PeerNetworkTransport> peer_transport;
    std::thread thread;
    bool peer_has_finished = false;
  };
  std::vector<PeerData> peers;
  std::atomic<std::size_t> num_finished_peers = 0;
  for (std::size_t i = 0; i < 4; i++) {
    crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateNonRandomKeys(i);
    ServerConnectionTrackerParameters connection_tracker_parameters;

    PeerData peer_data;
    peer_data.address = private_keys.GetAddress();
    peer_data.hostname = "127.0.0.1";
    peer_data.port = 9508 + i;
    peer_data.event_loop = std::make_unique<event_loop::EventLoop>("peer");
    peer_data.connection_tracker =
        std::make_unique<ServerConnectionTracker>(connection_tracker_parameters);
    peer_data.peer_transport_interface = std::make_unique<PeerNetworkInterface>();
    PeerNetworkParameters parameters;
    parameters.peer_connection_initial_backoff_period = std::chrono::milliseconds(100);
    parameters.peer_connection_max_backoff_period = std::chrono::seconds(30);
    peer_data.peer_transport = std::make_unique<PeerNetworkTransport>(
        parameters, private_keys, kNetworkId, *peer_data.event_loop, *peer_data.connection_tracker,
        *peer_data.peer_transport_interface, "0.0.0.0", peer_data.port);

    peer_data.event_loop->SetRepeatedTimer(std::chrono::milliseconds(100), [&, peer_index = i]() {
      // Send a message to every peer.
      auto data = DataFromString("hello");
      for (std::size_t other_peer = 0; other_peer < peers.size(); other_peer++) {
        peers[peer_index].peer_transport->TrySendToPeer(peers[other_peer].address, data);
      }
      peers[peer_index].peer_transport->FlushMessages();

      // See if we should stop this peer.
      if (!peers[peer_index].peer_has_finished &&
          peers[peer_index].peer_transport_interface->num_messages_received >= 10) {
        spdlog::info("Peer {} has finished.", peer_index);
        peers[peer_index].peer_has_finished = true;
        num_finished_peers++;
      }
    });

    spdlog::info("Added peer: {}", AddressToHexString(peer_data.address));
    peers.emplace_back(std::move(peer_data));
  }
  spdlog::info("Starting with {} peers.", peers.size());

  for (std::size_t i = 0; i < peers.size(); i++) {
    peers[i].thread = std::thread([&, i]() {
      // Connect each peer to every other peer.
      for (std::size_t other_peer = 0; other_peer < peers.size(); other_peer++) {
        peers[i].peer_transport->ConnectToPeer(peers[other_peer].address,
                                               peers[other_peer].hostname, peers[other_peer].port);
      }

      // Run each peer until they have all finished.
      ASSERT_TRUE(peers[i].event_loop->BlockingRunEventLoopUntilTrueWithTimeout(
          std::chrono::seconds(5), [&]() { return num_finished_peers == peers.size(); }));
    });
  }
  for (auto& peer : peers) {
    peer.thread.join();
  }
}

TEST(ExponentialBackoffPolicyTest, ShouldDrop) {
  ExponentialBackoffPolicy policy{std::chrono::milliseconds(100), std::chrono::milliseconds(100),
                                  std::chrono::seconds(5)};
  Address address = AddressFromInt(1);

  MonotonicClock::time_point now = MonotonicClock::now();

  // Should not drop the first request.
  EXPECT_FALSE(policy.ShouldDrop(address, now));
  EXPECT_EQ(policy.Size(), 1);
  EXPECT_EQ(policy.per_address.find(address)->second.first, now);
  EXPECT_EQ(policy.per_address.find(address)->second.second, std::chrono::milliseconds(100));

  // Should drop the second request.
  EXPECT_TRUE(policy.ShouldDrop(address, now));
  EXPECT_EQ(policy.Size(), 1);
  EXPECT_EQ(policy.per_address.find(address)->second.first, now);
  EXPECT_EQ(policy.per_address.find(address)->second.second, std::chrono::milliseconds(100));

  // Simulate waiting for the backoff period to pass.
  std::chrono::milliseconds backoff_period = std::chrono::milliseconds(100);
  now += backoff_period;
  EXPECT_FALSE(policy.ShouldDrop(address, now));
  EXPECT_EQ(policy.Size(), 1);
  EXPECT_EQ(policy.per_address.find(address)->second.first, now);
  EXPECT_EQ(policy.per_address.find(address)->second.second, std::chrono::milliseconds(200));

  // Simulate exponential backoff.
  backoff_period = std::chrono::milliseconds(200);
  while (backoff_period < std::chrono::seconds(5)) {
    backoff_period *= 2;
    now += backoff_period;
    EXPECT_FALSE(policy.ShouldDrop(address, now));
    EXPECT_EQ(policy.Size(), 1);
    EXPECT_EQ(policy.per_address.find(address)->second.first, now);
    EXPECT_EQ(policy.per_address.find(address)->second.second,
              std::min(backoff_period, policy.max_backoff_period));
  }

  // After the TTL has passed, the address should be removed.
  policy.Tick(now + std::chrono::seconds(5));
  EXPECT_EQ(policy.Size(), 0);
  EXPECT_TRUE(policy.per_address.find(address) == policy.per_address.end());
}

TEST(ExponentialBackoffPolicyTest, PeerNetwork) {
  static constexpr uint256 kNetworkId = 100;

  struct PeerNetworkInterface : PeerNetworkTransport::ReceiveInterface {
    virtual std::uint64_t TryReceiveDataFromPeer(Hash ip_hash, const Address& sender,
                                                 ByteSpanConst data) override {
      return 0;
    }
  };

  struct PeerData {
    Address address;
    std::string hostname;
    std::uint16_t port;
    std::unique_ptr<event_loop::EventLoop> event_loop;
    std::unique_ptr<PeerNetworkInterface> peer_transport_interface;
    std::unique_ptr<PeerNetworkTransport> peer_transport;
    std::thread thread;
    bool peer_has_finished = false;
  };

  ServerConnectionTrackerParameters connection_tracker_parameters;

  std::vector<PeerData> peers;

  for (std::size_t i = 0; i < 2; i++) {
    crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateNonRandomKeys(i);
    PeerData peer_data;
    peer_data.address = private_keys.GetAddress();
    peer_data.hostname = "127.0.0.1";
    peer_data.port = 9508 + i;

    if (i == 0) {
      peer_data.event_loop = std::make_unique<event_loop::EventLoop>("peer");
      peer_data.peer_transport_interface = std::make_unique<PeerNetworkInterface>();
      PeerNetworkParameters parameters;
      parameters.peer_connection_initial_backoff_period = std::chrono::milliseconds(100);
      parameters.peer_connection_max_backoff_period = std::chrono::seconds(5);
      peer_data.peer_transport = std::make_unique<PeerNetworkTransport>(
          parameters, private_keys, kNetworkId, *peer_data.event_loop,
          *std::make_unique<ServerConnectionTracker>(connection_tracker_parameters),
          *peer_data.peer_transport_interface, "0.0.0.0", peer_data.port);
    }
    spdlog::info("Added peer: {}", AddressToHexString(peer_data.address));
    peers.emplace_back(std::move(peer_data));
  }

  peers[0].peer_transport->ConnectToPeer(peers[1].address, peers[1].hostname, peers[1].port);
  peers[0].event_loop->NonBlockingRunSingleIteration();

  MonotonicClock::time_point start_time = MonotonicClock::now();
  while (MonotonicClock::now() - start_time < std::chrono::seconds(6)) {
    peers[0].peer_transport->ConnectToPeer(peers[1].address, peers[1].hostname, peers[1].port);
    peers[0].event_loop->NonBlockingRunSingleIteration();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  // At this point there should be a bunch of throttled connection attempts to peer 1.
  auto drop_count = peers[0].peer_transport->peer_connection_throttler.GetMetric().Get();
  ASSERT_GT(drop_count, 0);

  // Wait for the TTL to expire.
  std::this_thread::sleep_for(std::chrono::seconds(6));
  // Now the peer should be removed from the backoff policy.
  peers[0].peer_transport->peer_connection_throttler.Tick();
  EXPECT_EQ(peers[0].peer_transport->peer_connection_throttler.Size(), 0);

  // Try connecting again, which should succeed. This can be seen through the backoff policy
  // metric which shouldn't have changed.
  peers[0].peer_transport->ConnectToPeer(peers[1].address, peers[1].hostname, peers[1].port);
  peers[0].event_loop->NonBlockingRunSingleIteration();
  auto new_drop_count = peers[0].peer_transport->peer_connection_throttler.GetMetric().Get();
  EXPECT_EQ(new_drop_count, drop_count);
}
