#pragma once

#include "somnia/api/api_client.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/event_loop/event_loop.h"
#include "somnia/lib/background_task.h"
#include "somnia/lib/collections.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/parameters.h"

namespace somnia {

inline GaugeMetric<std::uint64_t> kNumInactiveConsensusPeers{"num_inactive_consensus_peers"};

// The ConsensusPeerLivenessManager allows a consensus node to keep track of inactive peers.
// Activity of peers are determined based on the recency of their consensus heartbeat messages.
//
// This class periodically reports inactive peers to the committee via a transaction to an enshrined
// contract. This can remove nodes from future epoch committees if enough peers deem them inactive.
struct ConsensusPeerLivenessManager {
  ConsensusPeerLivenessManager(const ChainParameters& chain_parameters, const Address& our_address)
  : chain_parameters{chain_parameters}, our_address{our_address} {}

  void EpochStarted(EpochData new_epoch_data) {
    // Overwrite our current epoch.
    current_epoch_data = std::move(new_epoch_data);

    // Set each peer's last message time to now. This starts the timer for all validators at the
    // beginning of the epoch.
    RealClock::time_point now = RealClock::now();
    peer_last_message_time.clear();
    for (const Address& address : current_epoch_data->committee_node_addresses) {
      peer_last_message_time.emplace(address, now);
    }

    // And reset our next report time.
    next_liveness_report_publish_time =
        now + chain_parameters.local_parameters.peer_liveness_report_interval;
  }

  void ReceivedLivenessMessage(EpochNumber epoch_number, Address from) {
    if (!current_epoch_data) {
      // We have not started any epoch.
      return;
    }

    if (epoch_number != current_epoch_data->epoch_number) {
      // This liveness message does not match out current epoch.
      return;
    }

    if (!current_epoch_data->IsInCommittee(from)) {
      // This address is not in the current committee. Skip liveness update.
      return;
    }

    peer_last_message_time[from] = RealClock::now();
  }

  // This returns a list of peers which this node should submit inactive votes for.
  std::vector<Address> CollectInactiveVotes() {
    if (!current_epoch_data) {
      // We have not set an epoch. Nothing to do.
      return {};
    }

    if (!current_epoch_data->IsInCommittee(our_address)) {
      // We are not currently in the epoch, so should not submit inactivity votes.
      return {};
    }

    auto now = RealClock::now();
    if (now < next_liveness_report_publish_time) {
      // Not enough time has elapsed for a new report.
      return {};
    }

    // Schedule another check.
    next_liveness_report_publish_time =
        now + chain_parameters.local_parameters.peer_liveness_report_interval;

    // Collect the inactive nodes.
    std::vector<Address> inactive_nodes;
    for (const auto& [peer, last_message_time] : peer_last_message_time) {
      // We always consider ourselves active.
      if (peer != our_address &&
          now > last_message_time + chain_parameters.local_parameters.max_peer_liveness_timeout) {
        // A message has not been received from this peer for more than `max_peer_liveness_timeout`
        // from the latest liveness start time. This means that the node has not been contributing
        // to consensus for quite some time, and we can mark it as inactive.
        inactive_nodes.emplace_back(peer);
      }
    }

    // In publishing the peer liveness report, we must be careful of a degenerate case where all
    // nodes are disconnected from every other node, perhaps due to issues in the networking
    // later. In such a scenario, the nodes would effectively be able to vote out everyone from
    // the consensus committee.
    //
    // We handle this case by refraining from publishing our liveness report if we see f + 1
    // nodes as inactive, assuming that the issue is with our own connectivity. This is safe to
    // do, since in the case that f + 1 peers are indeed down, the chain would not be able to
    // progress anyway.
    //
    std::uint64_t inactive_peer_num_votes = 0;
    for (const Address& peer : inactive_nodes) {
      inactive_peer_num_votes += current_epoch_data->GetNumVotes(peer);
    }
    if (inactive_peer_num_votes >= kFPlusOneVotes) {
      // Too many nodes are down, do not submit any report.
      spdlog::warn(
          "Peer liveness manager sees {} votes as inactive, meaning we don't have enough active "
          "votes for quorum. Refrain from submitting inactive votes.",
          inactive_nodes.size());
      return {};
    }

    // Add invalid nodes to the inactive list.
    for (const Address& invalid_node : current_epoch_data->invalid_node_addresses) {
      if (!VectorContainsElement(inactive_nodes, invalid_node)) {
        inactive_nodes.emplace_back(invalid_node);
      }
    }

    // Update the number of inactive peers in metrics.
    kNumInactiveConsensusPeers.Set(inactive_nodes.size());

    if (!inactive_nodes.empty()) {
      spdlog::info("Peer liveness manager publishing report for {} peers with {} inactive peers:",
                   current_epoch_data->GetCommitteeSize(), inactive_nodes.size(), inactive_nodes);
    }
    // Submit these peers as inactive.
    return inactive_nodes;
  }

private:
  ChainParameters chain_parameters;
  Address our_address;
  Optional<EpochData> current_epoch_data;
  UnorderedMap<Address, RealClock::time_point> peer_last_message_time;
  RealClock::time_point next_liveness_report_publish_time = RealClock::now();
};
}  // namespace somnia