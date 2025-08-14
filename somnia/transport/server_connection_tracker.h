#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/smash/smash.h"
#include "somnia/transport/server_connection_tracker_parameters.h"

namespace somnia {
// The `ServerConnectionTracker` tracks the amount of (application space) memory used by each
// connection in both HTTP servers and WebSocket servers (together). If the sum of every
// connection's byte usage is over some limit, then we find the IP address responsible for the most
// memory usage, and kill all of its connections.
//
// (We do this IP address grouping to prevent an attack: if we only checked individual connections,
// a single attacker could create large numbers of trivial connections in order to provoke us into
// killing other, blameless, connections.)
//
// `ServerConnectionTracker` also limits the number of concurrent connections, rejecting new
// connections if this limit is hit.
struct ServerConnectionTracker {
  // Each connection gets a ConnectionId which is locally unique across all connections in the
  // lifetime of this tracker.
  using ConnectionId = std::uint64_t;
  using KillCallback = std::function<void()>;

  // Proxy class for interacting with a tracked connection.
  struct Connection {
    NON_COPYABLE_OR_MOVABLE(Connection);

    // This ConnectionId is unique across all servers which use this tracker, over all time.
    ConnectionId connection_id;

    // If this method return false, this connection has been closed as part of this call.
    bool TrySetNumBytesUsedByConnection(std::uint64_t num_bytes) {
      // Update the number of bytes used by this connection in the tracker.
      tracker.SetNumBytesValueUsedByConnection(connection_id, num_bytes_used_total, num_bytes);

      // Then update our own copy of the number of bytes used.
      num_bytes_used_total = num_bytes;

      // Then potentially kill connections if we are over the limit.
      return tracker.ConnectionNumBytesChanged(connection_id);
    }

    std::uint64_t NumBytesUsed() const {
      return num_bytes_used_total;
    }

  private:
    friend struct ServerConnectionTracker;

    Connection(ServerConnectionTracker& tracker, ConnectionId connection_id)
    : connection_id{connection_id}, tracker{tracker} {}

    ServerConnectionTracker& tracker;

    // Only store this field in the proxy so that we can update it without doing a lookup.
    std::uint64_t num_bytes_used_total = 0;
  };

  struct InternalConnectionData {
    // IP address of the client who opened the connection.
    std::string address;
    Hash address_hash;

    // So we can query a connection's size.
    std::shared_ptr<Connection> connection_proxy;

    // Allows the connection tracker to kill a connection.
    KillCallback kill_callback;
  };

  ServerConnectionTracker(const ServerConnectionTrackerParameters& parameters)
  : parameters{parameters}
  , server_connection_tracker_num_connections{"server_connection_tracker_num_connections",
                                           {{"server", parameters.tracker_name}}}
  , server_connection_tracker_num_bytes{"server_connection_tracker_num_bytes",
                                     {{"server", parameters.tracker_name}}}
  , server_connection_tracker_num_killed_connections{"server_connection_tracker_num_killed_connections",
                                                 {{"server", parameters.tracker_name}}}
  , server_connection_tracker_num_rejected_connections{
        "server_connection_tracker_num_rejected_connections",
        {{"server", parameters.tracker_name}}} {}

  // Returns a proxy for interacting with the tracked connection. Caller must dispose of this proxy
  // by passing it to `ConnectionClosed`.
  std::shared_ptr<Connection> TryAddConnection(const std::string& client_address,
                                               std::function<void()> kill_connection) {
    if (num_open_connections + 1 > parameters.max_connections) {
      // We have too many connections.
      spdlog::warn(
          "ServerConnectionTracker is rejecting connection due to too many open connections ({})",
          num_open_connections);
      server_connection_tracker_num_rejected_connections.Increment();
      return nullptr;
    }

    // Create a new connection.
    std::shared_ptr<Connection> connection_proxy{new Connection{*this, next_connection_id++}};
    InternalConnectionData connection_data{client_address, BLAKE3::HashData(client_address),
                                           connection_proxy, std::move(kill_connection)};
    connections[connection_proxy->connection_id] = std::move(connection_data);
    num_open_connections++;
    return connection_proxy;
  }

  void ConnectionClosed(std::shared_ptr<Connection> connection_proxy) {
    RELEASE_ASSERT(num_open_connections > 0);
    RELEASE_ASSERT(num_bytes_used_across_all_connections >= connection_proxy->NumBytesUsed());
    num_open_connections--;
    num_bytes_used_across_all_connections -= connection_proxy->NumBytesUsed();
    connections.erase(connection_proxy->connection_id);
  }

  void UpdateMetrics() {
    server_connection_tracker_num_connections.Set(num_open_connections);
    server_connection_tracker_num_bytes.Set(num_bytes_used_across_all_connections);
  }

private:
  ServerConnectionTrackerParameters parameters;
  ConnectionId next_connection_id = 0;
  std::int64_t num_open_connections = 0;
  std::int64_t num_bytes_used_across_all_connections = 0;
  UnorderedMap<ConnectionId, InternalConnectionData> connections;

  GaugeMetric<std::uint64_t> server_connection_tracker_num_connections{
      "server_connection_tracker_num_connections"};
  GaugeMetric<std::uint64_t> server_connection_tracker_num_bytes{
      "server_connection_tracker_num_bytes"};
  ThreadUnsafeCounterMetric<std::uint64_t> server_connection_tracker_num_killed_connections{
      "server_connection_tracker_num_killed_connections"};
  ThreadUnsafeCounterMetric<std::uint64_t> server_connection_tracker_num_rejected_connections{
      "server_connection_tracker_num_rejected_connections"};

  Hash KillLargestConnectionGroup() {
    // We must have some connection in the killable map.
    RELEASE_ASSERT(!connections.empty());

    // Find the IP address whose combined connections use the largest number of bytes.
    UnorderedMap<Hash, std::uint64_t> group_sizes;
    Optional<std::string> largest_group_address;
    Optional<Hash> largest_group_hash;
    std::uint64_t largest_group_bytes = 0;
    for (const auto& [connection_id, connection_data] : connections) {
      std::uint64_t& group_bytes = group_sizes[connection_data.address_hash];
      group_bytes += connection_data.connection_proxy->NumBytesUsed();
      if (group_bytes > largest_group_bytes) {
        largest_group_address = connection_data.address;
        largest_group_hash = connection_data.address_hash;
        largest_group_bytes = group_bytes;
      }
    }
    RELEASE_ASSERT(largest_group_address && largest_group_hash);

    // Kill all connections associated with this IP.
    // Move the callbacks out of the map first, as executing them ought to remove their entries.
    std::vector<KillCallback> callbacks;
    for (auto& [connection_id, connection_data] : connections) {
      if (*largest_group_hash == connection_data.address_hash) {
        callbacks.emplace_back(std::move(connection_data.kill_callback));
      }
    }

    spdlog::warn(
        "ServerConnectionTracker is killing {} connections from {} as they are using {} bytes.",
        callbacks.size(), *largest_group_address, largest_group_bytes);
    server_connection_tracker_num_killed_connections.Increment(callbacks.size());

    for (KillCallback& callback : callbacks) {
      callback();
    }

    return *largest_group_hash;
  }

  void SetNumBytesValueUsedByConnection(ConnectionId connection_id,
                                        std::uint64_t previous_num_bytes,
                                        std::uint64_t new_num_bytes) {
    std::int64_t diff =
        static_cast<std::int64_t>(new_num_bytes) - static_cast<std::int64_t>(previous_num_bytes);

    // Update the values in the tracker.
    num_bytes_used_across_all_connections += diff;
  }

  // This returns false if this call killed this connection.
  bool ConnectionNumBytesChanged(ConnectionId connection_id) {
    // Kill connections until we are under the total byte limit.
    while (num_bytes_used_across_all_connections > parameters.max_bytes_across_all_connections) {
      RELEASE_ASSERT(connections.contains(connection_id));
      Hash connection_hash = connections[connection_id].address_hash;

      Hash killed_address_hash = KillLargestConnectionGroup();
      if (killed_address_hash == connection_hash) {
        // This connection was in the group we just killed. Return false, indicating that this
        // update cannot happen.
        return false;
      }
    }

    return true;
  }
};

}  // namespace somnia