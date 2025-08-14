#pragma once
#include "somnia/api/api_client_parameters.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/transport/server_connection_tracker_parameters.h"

namespace somnia::api {

struct APIParameters {
  HELP("This is a multiplier applied to `eth_estimateGas` to add some buffer to the gas limit")
  double api_gas_estimate_multiplier = 1.5;

  HELP("The number of threads to run fast RPCs on")
  std::size_t num_fast_api_shards = 8;

  HELP("The number of threads to run medium RPCs on")
  std::size_t num_medium_api_shards = 8;

  HELP("The number of threads to run slow RPCs on")
  std::size_t num_slow_api_shards = 8;

  HELP("The interval at which to reset the API account tracker")
  RealClock::duration api_account_tracker_reset_interval = std::chrono::seconds(1);

  HELP("Whether to log HTTP API requests. These still require `--verbose` logging.")
  bool log_http_requests = true;

  HELP(
      "The minimum duration of an API response which will trigger a warning log. These still "
      "require `--verbose` logging.")
  MonotonicClock::duration api_long_request_duration = std::chrono::milliseconds(500);

  HELP(
      "The minimum duration of an API execution core task response which will trigger a warning "
      "log. These still "
      "require `--verbose` logging.")
  MonotonicClock::duration api_execution_task_long_request_duration =
      std::chrono::milliseconds(500);

  HELP("The execution core will target a maximum task queue drain time of this amount.")
  MonotonicClock::duration api_execution_task_target_maximum_tick_time =
      std::chrono::milliseconds(50);

  HELP("Whether to log WebSocket API requests. These still require `--verbose` logging.")
  bool log_websocket_requests = false;

  HELP("The maximum execution gas limit for a simulated transaction")
  std::uint64_t maximum_rpc_execution_gas_limit = 1'000'000'000;

  HELP("The maximum execution gas limit for a single traced transaction")
  std::uint64_t maximum_debug_trace_transaction_execution_gas_limit = 1'000'000'000;

  HELP("The maximum total execution gas limit for all transactions a traced block")
  std::uint64_t maximum_debug_trace_block_execution_gas_limit = 1'000'000'000;

  HELP("The maximum allowed block range to lookup logs with.")
  LedgerBlockNumber maximum_logs_block_range = 1000;

  HELP("The maximum number of queued API requests per dispatcher thread.")
  std::uint64_t maximum_queued_requests_per_shard = 4 * 1024;

  HELP("The maximum number of queued responses over all dispatcher thread.")
  std::uint64_t maximum_queued_responses_across_all_shards = 128 * 1024;

  HELP("The maximum number of queued execution tasks the API can serve at a time.")
  std::uint64_t maximum_queued_execution_tasks = 128 * 1024;

  HELP("The server-side timeout for api requests run on the execution core")
  RealClock::duration execution_task_request_timeout = std::chrono::minutes(5);

  HELP("How long a filter will last before it expires (gets deleted).")
  RealClock::duration filter_expiry_duration = std::chrono::minutes(5);

  HELP("How many active filters the RPC node can keep alive at one time.")
  std::uint64_t max_num_active_filters = 1024;

  HELP("The maximum eth_feeHistory block range")
  std::size_t maximum_fee_history_block_range = 1000;

  HELP(
      "Whether to produce an exact bloom filter on block RPC requests. When set to false, block "
      "responses will always include a full bloom filter.")
  bool generate_eth_compatible_block_bloom_filter = false;

  HELP("If specified, the node will record all incoming API request onto a binary file.")
  bool record_rpc_requests = false;

  HELP(
      "The file path to which API requests will be written to if record_rpc_requests is set to "
      "true.")
  std::string rpc_recorder_output_directory = "/tmp/somnia_rpc_recording";

  HELP("List of disabled RPC methods separated by commas.")
  Optional<std::string> disabled_rpc_methods;

  // The parameters that limit the amount of API connections and socket memory we can use.
  ServerConnectionTrackerParameters api_connection_tracker_parameters =
      ServerConnectionTrackerParameters::WithNameAndLimits("api", 32 * 1024,
                                                           1ull * 1024 * 1024 * 1024);

  HELP("The basic auth .htpasswd file for protected RPC endpoints")
  Optional<std::string> protected_rpc_auth_file;

  HELP("If set this node will proxy API request that it cannot serve to this websocket endpoint")
  Optional<std::string> proxy_websocket_url;

  HELP("API client parameters for the proxy.")
  APIClientParameters proxy_api_client_parameters = ProxyAPIClientParameterPreset();

  HELP("There can be a maximum of this many proxied RPCs in flight at any point")
  std::uint64_t max_num_in_flight_proxied_rpcs = 50000;

private:
  static constexpr APIClientParameters ProxyAPIClientParameterPreset() {
    APIClientParameters parameters;
    // Proxied RPCs will have this timeout.
    parameters.rpc_timeout = std::chrono::minutes(5);
    parameters.rpc_timeout_error_message = "proxy timeout";
    return parameters;
  }
};

}  // namespace somnia::api
