#pragma once

#include "somnia/api/api_parameters.h"
#include "somnia/history/history_parameters.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/mempool/mempool_parameters.h"
#include "somnia/pbft/pbft_parameters.h"
#include "somnia/prism/parameters.h"
#include "somnia/state/execution_state_parameters.h"
#include "somnia/storage/storage_parameters.h"
#include "somnia/transport/metrics_server.h"
#include "somnia/transport/peer_network_parameters.h"
#include "somnia/transport/server_connection_tracker_parameters.h"
#include <limits>
#include <string>

namespace somnia {

// These are various parameters which are used to control throttling behavior to help prevent
//  DDoS attacks.
struct ThrottlerParameters {
  HELP("The length of the time period for throttling messages based on count")
  std::chrono::milliseconds messages_period_length = std::chrono::seconds(1);

  HELP("The length of the time period for throttling messages based on total bytes")
  std::chrono::milliseconds bytes_period_length = std::chrono::seconds(30);

  HELP(
      "The maximum number of ShareConnectedPeerMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_share_connected_peer_messages_per_period = 10;

  HELP(
      "The maximum number of total bytes of ShareConnectedPeerMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_share_connected_peer_message_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of RequestPeerDetailsMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_request_peer_details_messages_per_period = 500;

  HELP(
      "The maximum number of total bytes of RequestPeerDetailsMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_request_peer_details_message_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of ReplyPeerDetailsMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_reply_peer_details_messages_per_period = 500;

  HELP(
      "The maximum number of total bytes of ReplyPeerDetailsMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_reply_peer_details_message_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of ConsensusManagerMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding "
      "the network with requests.")
  std::size_t max_consensus_manager_messages_per_period = 10000;

  HELP(
      "The maximum number of total bytes of ConsensusManagerMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_consensus_manager_message_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of StorageDatabaseProtocolSharingMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding "
      "the network with requests.")
  std::size_t max_storage_database_protocol_sharing_requests_per_period = 10000;

  HELP(
      "The maximum number of total bytes of StorageDatabaseProtocolSharingMessage messages a node "
      "will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_storage_database_protocol_sharing_request_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of DataChain::DataChainBlockRequest messages a node will process from "
      "each peer per time period. This is used to "
      "prevent flooding the network with requests.")
  std::size_t max_data_chain_block_requests_per_period = 500;

  HELP(
      "The maximum number of total bytes of DataChain::DataChainBlockRequest messages a node will "
      "process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_data_chain_block_request_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of DataChain::DataChainHeartbeat messages a node will process from each "
      "peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_data_chain_heartbeat_requests_per_period = 10;

  HELP(
      "The maximum number of total bytes of DataChain::DataChainHeartbeat messages a node will "
      "process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_data_chain_heartbeat_request_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of DataChain::ProofOfHeadCommitment messages a node will process from "
      "each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_data_chain_proof_of_head_commitments_per_period = 100;

  HELP(
      "The maximum number of total bytes of DataChain::ProofOfHeadCommitment messages a node will "
      "process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_data_chain_proof_of_head_commitment_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of BootstrapStatusMessage messages a node will process from "
      "each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_boostrap_status_messages_per_period = 10;

  HELP(
      "The maximum number of total bytes of BootstrapStatusMessage messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_boostrap_status_message_bytes_per_period = 300 * 1024 * 1024;

  HELP(
      "The maximum number of mempool messages a node will process from each peer per time period. "
      "This is used to prevent flooding the network with requests.")
  std::size_t max_mempool_messages_per_period = 10000;

  HELP(
      "The maximum number of total bytes of mempool messages a node will process "
      "from each peer per time period. This is used to prevent flooding the network with requests.")
  std::size_t max_mempool_message_bytes_per_period = 300 * 1024 * 1024;

  HELP("The maximum number of DataChain::DataChainBlockRequest messages a node can make at once")
  std::size_t max_data_chain_block_requests = 100;
};

// This describes peer details for a seed peer which this node has configured.
struct SeedPeerParameters {
  HELP(
      "The address of the seed peer. The connection will be closed unless this address "
      "successfully signs a challenge. This must be set.")
  Optional<Address> peer_address;

  HELP("The hostname to connect to. This can be a domain or an IP address")
  std::string hostname = "127.0.0.1";

  HELP("The port to connect the protocol network on.")
  std::uint16_t protocol_port = 9000;

  HELP("The port to connect the data network on.")
  std::uint16_t data_port = 9001;
};

struct CuthbertParameters {
  HELP("Whether Cuthbert will be enabled or not.")
  bool enabled = true;

  HELP("Maximum number of blocks per tick.")
  std::uint64_t max_blocks_per_tick = 1024;

  HELP(
      "If true, Cuthbert will cause the node to stop executing any blocks, or vote on new blocks, "
      "if it detects a divergence.")
  bool stop_executing_on_divergence = true;

  HELP("If true, Cuthbert will cause the node to fatally exit if it detects a divergence.")
  bool fatally_exit_on_divergence = false;

  HELP("Each Cuthbert key type will cache this many entries.")
  std::uint64_t cuthbert_per_key_type_cache_size = 100'000;
};

struct ActorQueueParameters {
  HELP("The maximum size of the consensus actor queue")
  std::size_t max_in_consensus_input_queue = 1 * 1024 * 1024;

  HELP("The maximum size of the peer data chain actor queue")
  std::size_t max_in_peer_data_chain_input_queue = 32 * 1024;

  HELP("The maximum size of the storage database actor queue")
  std::size_t max_in_storage_database_input_queue = 128 * 1024;

  HELP("The maximum size of the backend actor queue")
  std::size_t max_in_backend_input_queue = 256;

  HELP("The maximum size of the peer network actor queue")
  std::size_t max_in_peer_network_input_queue = 512;
};

struct BootstrapParameters {
  HELP(
      "The minimum time to wait between receiving the first bootstrapped ledger block, and "
      "starting from the latest received snapshot")
  RealClock::duration time_to_wait_for_bootstrap = std::chrono::seconds(4);

  HELP("The interval to broadcast this node's bootstrap status")
  RealClock::duration broadcast_interval = std::chrono::seconds(1);

  HELP("The interval to tick the node's bootstrap actor")
  RealClock::duration tick_interval = std::chrono::seconds(1);

  HELP(
      "If true, the node will start from the first epoch which is locally missing in the storage "
      "database.")
  bool no_history_gaps = false;

  HELP(
      "If set, the bootstrap actor will attempt to start from this block hash. This must be the "
      "last block in an epoch, or a genesis block")
  Optional<Hash> explicit_starting_block_hash;

  HELP(
      "If set, the bootstrap actor will use this block hash as the genesis hash, instead of "
      "loading it from the local database or waiting for it from peers.")
  Optional<Hash> explicit_genesis_block_hash;

  HELP("If non-empty, this node will only consider bootstrap states from these peers")
  UnorderedSet<Address> known_validators;

  HELP("Consider the node ready if it is within this many blocks from the network tip")
  std::uint64_t latest_block_threshold = 200;

  HELP(
      "If true, the node will start skip getting data from peers and quit if it fails to get it "
      "from archive.")
  bool never_request_snapshot_from_peers = false;
};

struct GasPriceVotingParameters {
  HELP("The node will vote on the current gas price using this many block latency samples")
  std::size_t gas_price_voting_num_latency_samples = 32;

  HELP("The node will double its gas price vote for each multiple of this interval")
  RealClock::duration gas_price_vote_doubling_interval = std::chrono::milliseconds(1500);

  HELP(
      "The node will double its gas price vote a maximum of this many times, which bounds the vote")
  std::uint64_t gas_price_vote_maximum_num_doubles = 10;

  HELP("The node will submit a new gas price vote at this interval")
  MonotonicClock::duration gas_price_vote_interval = std::chrono::seconds(10);

  HELP("The node will will use this expiry time for its gas vote transactions")
  RealClock::duration gas_price_vote_transaction_expiry = std::chrono::seconds(60);
};

struct LocalParameters {
  HELP(
      "The advertised hostname that other peers can connect to us on. This must be set to "
      "correctly to run as a validator.")
  Optional<std::string> advertised_hostname;

  HELP("The hostname or IP to bind the protocol and data servers on.")
  std::string peer_listen_address = "0.0.0.0";

  HELP("The port to listen for the protocol network on.")
  std::uint16_t protocol_listen_port = 9000;

  HELP("The port to listen for the data network on.")
  std::uint16_t data_listen_port = 9001;

  HELP(
      "The port to publicly advertise the protocol network on. A value of 0 matches the listen "
      "port.")
  std::uint16_t protocol_advertised_port = 0;

  HELP("The port to publicly advertise the data network on. A value of 0 matches the listen port.")
  std::uint16_t data_advertised_port = 0;

  // This is the peer which the node connects to first.
  SeedPeerParameters seed_peer;

  HELP("The hostname or IP to bind the API HTTP and Websocket server on.")
  std::string api_listen_address = "0.0.0.0";

  HELP("The port to run the API HTTP server on.")
  std::uint16_t api_http_port = 9002;

  HELP("The port to run the API WebSocket server on.")
  std::uint16_t api_websocket_port = 9003;

  HELP("The hostname or IP to bind the metrics server on.")
  std::string metrics_listen_address = "0.0.0.0";

  HELP("The port to run the metrics server on.")
  std::uint16_t metrics_port = 9004;

  HELP("If non-zero, all metrics will be sent to a metrics proxy at this interval in milliseconds.")
  std::uint16_t push_metrics_interval_ms = 10000;

  HELP("The ID of the node to include in metrics sent to metrics proxy.")
  std::string metrics_node_id;

  HELP("The hostname of metrics proxy to periodically send metrics to.")
  std::string metrics_proxy_hostname = "metrics.infra.testnet.somnia.network";

  HELP("The port of metrics proxy to periodically send metrics to.")
  std::uint16_t metrics_proxy_port = 80;

  // This is defaulted to a random temporary directory so that tests that default initialise the
  // chain parameters do not have clashing directories.
  HELP("The directory to use as the Somnia storage database.")
  std::string storage_database_directory = fmt::format("/tmp/somnia_{}", RandomHash());

  HELP("If non-zero, all metrics will be logged out at this interval in milliseconds.")
  std::uint64_t log_metrics_interval_ms = 0;

  HELP("If true, the API will not start until the node is synced.")
  bool delay_api_start_until_ready = false;

  HELP(
      "If true, the node will not check for the protocol and data ports on the advertised "
      "hostname. Please only skip this if you are confident that the correct ports are open.")
  bool skip_advertised_connection_check = false;

  HELP("If false, the node will refuse to connect to any peers.")
  bool connect_to_peers = true;

  HELP(
      "If false, the node will not save state snapshots into the storage database. This must only "
      "be used for testing.")
  bool save_state_snapshots = true;

  BootstrapParameters bootstrap_parameters;

  // These are the local PBFT parameters, which nodes are not required to agree on.
  pbft::PbftLocalParameters pbft_local_parameters;

  HELP("This node will not propose this many data chains past the executed height.")
  std::size_t max_publishable_data_chain_blocks_past_executed = 4;

  HELP(
      "The data chain proposer will attempt to keep the total validation gas of each data chain "
      "block to this amount.")
  std::size_t target_maximum_validation_gas_per_data_chain_block = 200ull * 1000 * 1000;

  HELP(
      "The data chain proposer will attempt to keep the total uncompressed bytes of each data "
      "chain block to this amount.")
  std::size_t target_maximum_data_chain_block_uncompressed_bytes = 50ull * 1024 * 1024;

  HELP(
      "If this node has published a data chain block and not received quorum within this time, it "
      "will broadcast a heartbeat.")
  RealClock::duration data_chain_heartbeat_timeout = std::chrono::seconds(5);

  HELP("The node will publish data chain blocks at a minimum of this interval.")
  RealClock::duration data_chain_block_creation_interval = std::chrono::milliseconds(100);

  HELP(
      "The node will keep data chains (and respond to proof of commitment requests) for this "
      "number of epochs.")
  EpochNumber num_epochs_to_keep_data_chains = 16;

  HELP("The maximum number of contracts we can have on the compiler background thread")
  std::size_t local_contract_database_max_inflight_compilation = 1024;

  HELP("The minimum interval to broadcast peers")
  std::size_t peer_discovery_min_interval_seconds = 2;

  HELP("The maximum interval to broadcast peers")
  std::size_t peer_discovery_max_interval_seconds = 4;

  HELP("The number of background workers which verify ECDSA signatures for the transaction batcher")
  std::size_t num_transaction_batcher_finalisation_workers = 8;

  HELP("The size in bytes of each disruptor in the backend")
  std::size_t backend_ring_buffer_size = 64 * 1024 * 1024;

  HELP(
      "The backend execution core will start pumping its snapshot this many blocks before the end "
      "of the epoch")
  LedgerBlockNumber num_blocks_to_pump_snapshot = 64;

  HELP("The number of validate stage workers in the backend")
  std::size_t num_validation_workers = 8;

  HELP("The number of consensus manager workers that validate advancement signatures")
  std::size_t num_consensus_validation_workers = 8;

  HELP("How many PBFT messages to buffer for epochs that have not started yet")
  std::size_t max_pbft_messages_to_buffer = 64 * 1024;

  HELP("The number of data chain blocks that can be queued in the background")
  std::size_t max_data_chain_compression_input_queue = 8;

  HELP(
      "This node will best-effort request missing data chain blocks from this number of peers at "
      "random")
  std::size_t num_peers_to_request_data_chain_blocks = 4;

  HELP("The number of epochs which this node will still respond to PBFT networks for")
  std::size_t num_epochs_to_run_pbft_networks = 3;

  HELP(
      "If true, the node will maintain additional indices to be able to support historical "
      "execution RPCs such as historical eth_calls. A re-run is required if this is to be enabled, "
      "in order to build that index.")
  bool enable_historical_state_indices = false;

  HELP(
      "If true, the node will collect enough information to run execution traces on any committed "
      "transaction.")
  bool enable_tracing_support = true;

  HELP("If false, no history data will be saved and the RPCs will not respond correctly")
  bool save_history_data = true;

  HELP(
      "If non-zero, the node will stop and exit 0 once it reaches this block number. This is used "
      "for testing.")
  LedgerBlockNumber stop_at_block_number = 0;

  mempool::MempoolLocalParameters mempool_parameters;

  // Parameters that control the transaction batch creation.
  HELP("The time to wait for new transactions in a transaction batch")
  MonotonicClock::duration transaction_batcher_transaction_expiry_time =
      std::chrono::milliseconds(500);

  HELP("The minimum time to wait for merkle signatures in a transaction batch")
  MonotonicClock::duration transaction_batcher_signature_min_expiry_time =
      std::chrono::milliseconds(500);

  HELP("The maximum time to wait for merkle signatures in a transaction batch")
  MonotonicClock::duration transaction_batcher_signature_max_expiry_time =
      std::chrono::milliseconds(800);

  HELP(
      "The proportion of merkle signatures to receive before we start the excess time timer for a "
      "transaction batch")
  double transaction_batcher_signature_proportion_to_wait = 0.8;

  HELP("The excess time multiplier for a transaction batch")
  double transaction_batcher_signature_excess_time_multiplier = 2.0;

  HELP("The maximum number of in-flight transaction batches proposed by this node")
  std::uint64_t transaction_batcher_max_pending_batches = 4;

  HELP("The heartbeat interval of the consensus manager")
  RealClock::duration consensus_manager_heartbeat_interval = std::chrono::seconds(2);

  HELP(
      "The maximum amount of validation gas we can keep in the data chain mempool before rejecting "
      "transactions")
  std::uint64_t max_validation_gas_in_data_chain_mempool = 8ull * 1000 * 1000 * 1000;

  HELP(
      "The maximum amount number of uncompressed bytes in the data chain mempool before rejecting "
      "transactions")
  std::uint64_t max_transaction_bytes_in_data_chain_mempool = 128ull * 1000 * 1000;

  HELP("The number of data chain blocks we can have waiting to be committed at any one time")
  std::size_t max_num_data_chain_blocks_waiting_to_be_committed = 8;

  HELP("The maximum number of tasks the execution core can process every time it yields")
  std::size_t max_num_execution_task_dequeues_per_yield = 4;

  GasPriceVotingParameters gas_price_voting_parameters;

  HELP("The time interval in which we should produce peer liveness report")
  RealClock::duration peer_liveness_report_interval = std::chrono::seconds(60);

  HELP(
      "A peer will is considered non-live if no round message has been received from them in this "
      "amount of time.")
  RealClock::duration max_peer_liveness_timeout = std::chrono::seconds(60);

  HELP("The node will submit its liveness report transaction with this expiry.")
  RealClock::duration liveness_report_transaction_expiry = std::chrono::seconds(60);

  HELP(
      "When starting with a fresh storage database, the node will only start from epochs of this "
      "multiple (as this is the interval that epoch archives are created, so it leads to a faster "
      "startup).")
  EpochNumber fresh_startup_epoch_interval = 20;

  HELP(
      "Space separated list of addresses the node will refuse to vote on blocks containing "
      "transactions from.")
  std::vector<Address> blocked_senders;

  ThrottlerParameters throttler_parameters;

  api::APIParameters api_parameters;

  CuthbertParameters cuthbert_parameters;

  // The parameters that configure compilation in the EVM executor.
  PrismParameters prism_parameters;

  // Parameters controlling how the node processes historical state.
  history::HistoryParameters history_parameters;

  // These parameters that limit the amount of data or protocol network connections and socket
  // memory we can use.
  ServerConnectionTrackerParameters data_connection_tracker_parameters =
      ServerConnectionTrackerParameters::WithNameAndLimits("data", 32 * 1024,
                                                           1ull * 1024 * 1024 * 1024);
  ServerConnectionTrackerParameters protocol_connection_tracker_parameters =
      ServerConnectionTrackerParameters::WithNameAndLimits("protocol", 32 * 1024,
                                                           1ull * 1024 * 1024 * 1024);

  // Peer network handshake timeout
  PeerNetworkParameters peer_network_parameters;

  // The parameters that control the storage database.
  StorageDatabaseLocalParameters storage_database_local_parameters;

  // The local parameters for the world state
  WorldStateLocalParameters world_state_local_parameters;

  ActorQueueParameters actor_queue_parameters;

  Optional<PushMetricsParameters> GetPushMetricsParameters() const {
    if (push_metrics_interval_ms > 0) {
      std::string node_id;
      if (metrics_node_id.empty()) {
        // Default to <hostname:metrics-port> if --metrics-node-id wasn't set.
        node_id = fmt::format("{}:{}", advertised_hostname.value_or("127.0.0.1"), metrics_port);
      } else {
        node_id = metrics_node_id;
      }

      return PushMetricsParameters{metrics_proxy_hostname, metrics_proxy_port, node_id,
                                   std::chrono::milliseconds(push_metrics_interval_ms)};
    } else {
      return std::nullopt;
    }
  }
};

}  // namespace somnia