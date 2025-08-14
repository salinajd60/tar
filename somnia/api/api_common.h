#pragma once

#include "somnia/lib/json.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/transaction.h"
#include "somnia/transport/http_parser.h"

namespace somnia::api {

// This is unique for all connections across HTTP and WS over the lifetime of the APIServer's
// ServerConnectionTracker.
using ConnectionId = ServerConnectionTracker::ConnectionId;

// This is a unique ID for each user subscription.
using SubscriptionId = std::uint64_t;

struct RPCError {
  std::string error;
  Optional<std::string> data;
  int error_code = -1;
  // If set to true, an RPC returning this error will cause the request to get proxied, if the proxy
  // is enabled.
  bool should_proxy = false;

  RPCError(RPCError& error) = default;
  RPCError(const RPCError& error) = default;
  RPCError(RPCError&& error) = default;
  RPCError& operator=(const RPCError& error) = default;
  RPCError& operator=(RPCError&& error) = default;

  template <typename Arg>
  RPCError(Arg&& error) : error{std::forward<Arg>(error)} {}
  template <typename Arg1, typename Arg2>
  RPCError(Arg1&& error, Arg2&& data)
  : error{std::forward<Arg1>(error)}, data{std::forward<Arg2>(data)} {}
  template <typename Arg1, typename Arg2, typename Arg3>
  RPCError(Arg1&& error, Arg2&& data, Arg3&& error_code)
  : error{std::forward<Arg1>(error)}
  , data{std::forward<Arg2>(data)}
  , error_code{std::forward<Arg3>(error_code)} {}

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "RPCError(error {} data {} error_code {})", error, data,
                          error_code);
  }

  template <typename... Args>
  static RPCError ShouldProxy(Args&&... args) {
    RPCError error{std::forward<Args>(args)...};
    error.should_proxy = true;
    return error;
  }

  bool operator==(const RPCError&) const = default;
  bool operator!=(const RPCError&) const = default;
};

template <typename T>
using RPCResult = Result<T, RPCError>;

// Error codes from the JSON RPC spec found here:
// https://ethereum-json-rpc.com/errors
static constexpr std::int32_t kJSONRPCInvalidInput = -32000;
static constexpr std::int32_t kJSONRPCParseError = -32700;
static constexpr std::int32_t kJSONRPCInvalidRequest = -32600;
static constexpr std::int32_t kJSONRPCMethodNotFound = -32601;
static constexpr std::int32_t kJSONRPCInvalidParams = -32602;
static constexpr std::int32_t kJSONRPCInternalError = -32603;
static constexpr std::int32_t kJSONRPCTooManyRequests = -32604;
static constexpr std::int32_t kJSONRPCMethodNotSupported = -32004;

struct JSONRPCError {
  std::int32_t code = -1;
  std::string_view message;
  std::optional<std::string_view> data = std::nullopt;

  http::HTTPStatus GetHttpStatus() {
    switch (code) {
    case kJSONRPCInternalError:
      // We return a 500 for an internal error.
      return 500;
    default:
      // Otherwise the JSON RPC spec over HTTP returns 200 for all errors.
      return 200;
    }
  }

  static JSONRPCError FromRPCError(const RPCError& rpc_error) {
    JSONRPCError error;
    error.message = rpc_error.error;
    error.code = rpc_error.error_code;
    if (rpc_error.data.has_value()) {
      error.data.emplace(*rpc_error.data);
    }
    return error;
  }

  RPCError ToRPCError() const {
    if (data) {
      return RPCError{message, Optional<std::string>{*data}, code};
    } else {
      return RPCError{message, std::nullopt, code};
    }
  }

  static JSONRPCError InvalidRequest(std::string_view message = "invalid request") {
    JSONRPCError error;
    error.code = kJSONRPCInvalidRequest;
    error.message = message;
    return error;
  }

  static JSONRPCError MethodNotFound(std::string_view message = "method not found") {
    JSONRPCError error;
    error.code = kJSONRPCMethodNotFound;
    error.message = message;
    return error;
  }

  static JSONRPCError InvalidParams(std::string_view message = "invalid parameters") {
    JSONRPCError error;
    error.code = kJSONRPCInvalidParams;
    error.message = message;
    return error;
  }

  static JSONRPCError TooManyRequests(std::string_view message = "too many requests") {
    JSONRPCError error;
    error.code = kJSONRPCTooManyRequests;
    error.message = message;
    return error;
  }

  static JSONRPCError MethodNotSupported(std::string_view message = "method not supported") {
    JSONRPCError error;
    error.code = kJSONRPCMethodNotSupported;
    error.message = message;
    return error;
  }
};

struct RequestDetails {
  enum class Protocol { HTTP = 0, WS = 1, kNumValues = 2 };

  Protocol protocol;
  ConnectionId connection_id;
  std::size_t request_index;

  // Returns the request ID as a string. e.g. "HTTP-23-1" or "WS-14-24".
  //
  // This uniquely identifies a request, and can be used to correlate logs together for that request
  // (i.e. if you have a request ID you are interested in, you can grep the logs for that request ID
  // to get any activity related to it that has been logged).
  std::string GetRequestId() const;

  auto CollectProperties() const {
    return smash::Properties(protocol, connection_id, request_index);
  }
};

enum class APIRPCSpeed { FAST = 0, MEDIUM = 1, SLOW = 2 };

struct APIHandlerBase {
  // By default RPC handlers do not support events. It is only eth_subscribe that does at the
  // moment.
  static constexpr bool kHasEvents = false;

  // If set to true, then this endpoint will check if the node is ready before serving requests (if
  // the node isn't ready, this endpoint will return an error). By default this is off.
  static constexpr bool kRequiresNodeReady = false;

  // If set to true, then this endpoint will require basic authentication.
  static constexpr bool kProtected = false;

  // If set to true, this RPC handler can only be ran on the "slow" RPC threads. These are isolated
  // so that slow RPCs (e.g. storage lookups) do not starve out faster requests (e.g. transaction
  // submissions). Any RPC which reads from a lot of potentially cold storage should be a slow RPC
  // (e.g. logs).
  static constexpr APIRPCSpeed DISABLED_kSpeedClass = APIRPCSpeed::FAST;

  // RPCs can optionally configure a response which when returned, will cause the RPC to get proxied
  // via the API proxy instead. By default this returns true when the RPC returns an RPCError with
  // `should_proxy` set to true. Note that this functionality will not be enabled on any RPC that
  // has events.
  static bool LocalResponseShouldGetProxied(const auto& response) {
    return !response.is_ok() && response.error().should_proxy;
  }

  virtual ~APIHandlerBase() = default;
};

template <typename RunTransaction>
inline RPCResult<std::uint64_t> EstimateGas(const ChainParameters& chain_parameters,
                                            const VersionedProtocolParameters& versioned_parameters,
                                            const TransactionView& transaction,
                                            RunTransaction&& run_transaction) {
  static_assert(std::is_invocable_r_v<RPCResult<std::uint64_t>, RunTransaction, std::uint64_t>);

  // In order to estimate the gas of a transaction, we need to find the approximate smallest gas
  // such that the transaction succeeds, if it succeeds at all.
  //
  // We do this by binary searching for the correct gas to use. This matches the behaviour in geth,
  // implemented in eth/gasestimator/gasestimator.go.
  //
  // Most transactions however, if they are going to ever succeed, will succeed with a gas limit set
  // to a little over the amount of gas they actually consume (factoring in for example the 1/64th
  // gas rule on an inner transaction). We also require a deposit of one disk read gas in order to
  // access non-existent values, that is not then consumed.
  //
  // We can therefore optimise this search in the happy path by:
  // 1. Running the transaction with the maximum specified gas limit.
  // 2. If this passes, running the transactions with a little over what was consumed in (1).
  // 3. If this passes, we can early out. Geth does the same.
  // 4. If this fails, run the transaction with the gas from (2) + the deposit of a single disk
  //    read. If this passes, we can early out.
  // 4. If this fails, we need to binary search between the gas consumed and the max gas.
  //
  if (transaction.data.empty()) {
    // Before we start, we short circuit transactions likely to be a simple transfer (where the call
    // data is empty). Note that this could be a contract call still depending on the target
    // account, but is unlikely and this is just an optimistic optimisation.
    if (run_transaction(chain_parameters.protocol_parameters.base_transaction_execution_gas)) {
      return chain_parameters.protocol_parameters.base_transaction_execution_gas;
    }
  }

  // We then search with the maximum allowed gas.
  RPCResult<std::uint64_t> gas_consumed_at_maximum =
      run_transaction(transaction.execution_gas_limit);
  if (!gas_consumed_at_maximum) {
    // Execution with the maximum allowed gas failed, so consider the transaction to fail for all
    // gas limits.
    return gas_consumed_at_maximum.error();
  }

  // The transaction succeeded with the maximum allowed gas, so try and run the transaction with a
  // little over what was consumed in that run.
  std::uint64_t minimum_gas_limit = static_cast<std::uint64_t>(
      static_cast<double>(*gas_consumed_at_maximum) *
      chain_parameters.local_parameters.api_parameters.api_gas_estimate_multiplier);
  if (run_transaction(minimum_gas_limit)) {
    // Execution succeeded at this minimum limit, so return this as the estimate.
    return minimum_gas_limit;
  }

  // Execution failed at the minimum limit, try adding on the gas for a new-value deposit.
  std::uint64_t gas_limit_with_deposit =
      minimum_gas_limit + versioned_parameters.execution_gas_per_disk_read;
  if (run_transaction(gas_limit_with_deposit)) {
    // Execution succeeded, so return this as the estimate.
    return gas_limit_with_deposit;
  }

  // Execution failed at the minimum limit and also with a new value deposit, so we need to binary
  // search for the gas where it passes. We explicitly run a maximum number of iterations as we are
  // able to be imprecise.
  std::uint64_t low_bound = gas_limit_with_deposit;
  std::uint64_t high_bound = transaction.execution_gas_limit;
  for (std::size_t i = 0; i < 10; i++) {
    if (low_bound + 1 >= high_bound) {
      // The binary search has completed.
      break;
    }

    if (static_cast<double>(low_bound) *
            chain_parameters.local_parameters.api_parameters.api_gas_estimate_multiplier >=
        static_cast<double>(high_bound)) {
      // The lower bound is within a close multiple of the high bound, so this is a good enough
      // estimate, and we can stop the search (with a buffer on top of the high bound). Note that
      // this is less accurate than geth (at the benefit of faster search).
      break;
    }

    // Calculate the middle of our binary search.
    std::uint64_t middle = (low_bound + high_bound) / 2;

    // Try the execution with this gas limit.
    RPCResult<std::uint64_t> gas_consumed_at_middle = run_transaction(middle);
    if (gas_consumed_at_middle) {
      // Execution succeeded, so adjust our bounds down.
      high_bound = middle;
    } else {
      // Execution failed, so adjust our bounds up.
      low_bound = middle;
    }
  }

  // Return the high bound with a buffer on top.
  return static_cast<std::uint64_t>(
      static_cast<double>(high_bound) *
      chain_parameters.local_parameters.api_parameters.api_gas_estimate_multiplier);
}

}  // namespace somnia::api
