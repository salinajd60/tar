#pragma once

#include "somnia/protocol/resource_system_parameters.h"
#include "somnia/smash/smash.h"

namespace somnia {
namespace pbft {

// A given PBFT network is running as a single PbftNetworkDescriptor, and it will only accept
// messages from it's own pbft network ID.
struct PbftNetworkDescriptor {
  // This is an ID which should be changed for each PBFT network (Somnia places the epoch number
  // here).
  std::uint64_t pbft_network_id = 0;

  // This can be used to only accept messages from nodes using the same "specification" (e.g. hard
  // fork version, or fork of the chain). All nodes will be required to have the same
  // specification_id.
  Hash specification_id = ZeroHash();

  auto CollectFixedProperties() const {
    return smash::FixedProperties(pbft_network_id, specification_id);
  }

  bool operator==(const PbftNetworkDescriptor& other) const = default;

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "PbftNetworkDescriptor(pbft_network_id {} specification_id {})",
                          pbft_network_id, specification_id);
  }
};

// These are fixed parameters which determine how any PBFT network behaves, agnostic to a specific
// PBFT network. All nodes must agree on the protocol parameters, but can change the local
// parameters.
struct PbftProtocolParameters {
  HELP(
      "If true, nodes will only prepare request batches whose timestamp matches their own clock "
      "with a close enough tolerance")
  bool enforce_request_batch_timestamps = true;

  HELP(
      "Each request batch with `sequence_number % checkpoint_request_batch_interval == 0` will be "
      "checkpointed")
  std::uint64_t checkpoint_request_batch_interval = 16;
};

// These are parameters agnostic to the network itself, and can be changed locally without requiring
// all other nodes to match.
struct PbftLocalParameters {
  HELP("All nodes broadcast their latest checkpoint at this interval")
  RealClock::duration checkpoint_broadcast_interval = std::chrono::seconds(10);

  HELP(
      "When a node sends a request, it sends it directly to the current view leader. If it does "
      "not execute the request within this timeout, it will broadcast the request to all peers "
      "(who will themselves then timeout their view if it is still not executed)")
  RealClock::duration sent_request_initial_broadcast_timeout = std::chrono::seconds(4);

  HELP(
      "If the request is still not executed even after broadcasting the request, the client will "
      "rebroadcast the request to all peers, with an exponential timeout, up to this maximum value")
  RealClock::duration sent_request_max_broadcast_timeout = std::chrono::seconds(32);

  HELP(
      "If a node receives a request payload, and it is not executed within this timeout, the node "
      "will timeout the view. This may increase by a timeout factor of at most "
      "`maximum_timeout_factor`.")
  RealClock::duration received_request_timeout_minimum = std::chrono::seconds(1);

  HELP(
      "A new sequence number must be committed within this time, since the previous sequence "
      "number was committed. This may increase by timeout factor, at most "
      "`maximum_timeout_factor`.")
  RealClock::duration new_sequence_number_timeout_minimum = std::chrono::seconds(1);

  HELP("The maximum factor that the timeout factor can increase to.")
  double maximum_timeout_factor = 60.0;

  HELP(
      "The multiplicative increase used when increasing the timeout factor in the timeout manager. "
      "Currently this happens whenever a new view is entered.")
  double timeout_factor_multiplicative_increase = 1.5;

  HELP(
      "The additive decrease used when decreasing the timeout factor in the timeout manager. "
      "Currently this happens when a new sequence number is committed.")
  double timeout_factor_additive_decrease = 0.1;

  HELP(
      "If a node has timed out their view, they broadcast a view change message. They will "
      "rebroadcast this message after this interval, exponentially increasing the interval until "
      "the view has changed. This is to prevent the network from being potentially flooded with "
      "view change messages.")
  RealClock::duration view_change_initial_rebroadcast_interval = std::chrono::seconds(4);

  HELP(
      "This is the maximum interval between view change rebroadcasts. By default we set it to "
      "be the base interval, though it can be adjusted if the network is oversaturated.")
  RealClock::duration view_change_max_rebroadcast_interval = std::chrono::seconds(4);

  HELP(
      "This is the maximum allowed absolute difference between a proposed request batch's "
      "timestamp and the nodes local clock. If this is exceeded, the node will not vote on this "
      "request batch, and the view will change to a new leader.")
  RealClock::duration max_timestamp_toleration = std::chrono::seconds(15);

  // If a node receives a checkpoint for request batches later than it locally has, it will fetch
  // the missing request batches from the network, using a resource system.
  ResourceSystemParameters fetch_missing_requests_resource_system_parameters;

  HELP(
      "During a view change, the leader must send out the NewViewMessage within a timeout, "
      "otherwise nodes will change to the next view. This timeout linearly increases for each "
      "consecutive timed out view, up until `new_view_max_timeout`")
  RealClock::duration new_view_initial_timeout = std::chrono::seconds(8);
  RealClock::duration new_view_max_timeout = std::chrono::seconds(64);

  HELP(
      "The time interval between re-sending a NewViewMessage to the same node, in response "
      "to an outdated BroadcastViewChangeMessage. In order to prevent a malicious node "
      "recruiting the whole network in a DDOS attack")
  RealClock::duration new_view_helper_message_interval = std::chrono::seconds(1);

  HELP("The target time interval between each request batch")
  RealClock::duration target_request_batch_interval = std::chrono::milliseconds(100);

  HELP(
      "We cannot have more than this number of request batches in flight, that have not been "
      "checkpointed")
  SequenceNumber max_number_of_non_checkpointed_request_batches = 32;

  HELP("The maximum view number added to the current view number in which to accept messages with.")
  std::uint64_t max_views_in_future = 256;

  HELP(
      "If true, the PBFT Node thread will sleep indefinitely on a sequence commitment divergence. "
      "Otherwise, the process will abort")
  bool should_sleep_pbft_thread_on_divergence = false;

  HELP(
      "If true, the PBFT Node thread will log an error but then continue on a sequence commitment "
      "divergence. This is only used during tests.")
  bool should_continue_on_divergence = false;

  HELP(
      "PBFT will check every N committed sequence commitment against the local committment. This "
      "can be used for faster replays.")
  std::uint64_t sequence_commitment_check_interval = 1;

  HELP(
      "This node will not propose any request batches if the network ID (epoch in Somnia) is under "
      "this value.")
  std::uint64_t minimum_network_id_to_propose = 0;

  HELP(
      "If true, this node will not sign any votes for any request batches or view changes in this "
      "PBFT network (epoch in Somnia).")
  bool disable_signing = false;

  HELP("The round manager will only tick this number of sequence numbers per tick.")
  std::uint64_t max_num_sequence_numbers_processed_per_tick = 16 * 1024;

  static PbftLocalParameters LowTimeoutPbftLocalParameters() {
    // These parameters have very tight timeouts to favour fast local iteration.
    PbftLocalParameters parameters;
    parameters.checkpoint_broadcast_interval = std::chrono::seconds(1);
    parameters.sent_request_initial_broadcast_timeout = std::chrono::seconds(1);
    parameters.sent_request_max_broadcast_timeout = std::chrono::seconds(4);
    parameters.received_request_timeout_minimum = std::chrono::seconds(2);
    parameters.new_sequence_number_timeout_minimum = std::chrono::seconds(2);
    parameters.view_change_initial_rebroadcast_interval = std::chrono::seconds(2);
    parameters.view_change_max_rebroadcast_interval = std::chrono::seconds(4);
    parameters.new_view_initial_timeout = std::chrono::seconds(1);
    parameters.new_view_max_timeout = std::chrono::seconds(4);
    parameters.fetch_missing_requests_resource_system_parameters =
        ResourceSystemParameters::LowTimeoutParameters();
    return parameters;
  }
};

struct PbftParameters {
  // These must be agreed by all nodes in the network.
  PbftProtocolParameters protocol_parameters;

  // These can be locally changed without requiring all nodes to agree.
  PbftLocalParameters local_parameters;
};

// These are parameters specific to a PBFT network instance. These must be the same across all nodes
// in the network.
struct PbftNetworkSetup {
  // This uniquely identifies the PBFT network. Only messages with a matching network ID will be
  // processed by a node.
  PbftNetworkDescriptor network_descriptor = {};

  // This is the total number of request batches allocatable by this network.
  SequenceNumber total_num_request_batches = std::numeric_limits<SequenceNumber>::max();

  // This is the time that the network starts. A node will not accept a proposal for a request batch
  // with a timestamp before `network_start_time + sequence_number * target_request_batch_interval`.
  // This stops a byzantine leader proposing request batches too quickly.
  RealClock::time_point network_start_time{};
};

}  // namespace pbft
}  // namespace somnia