#pragma once

#include "somnia/api/api_client.h"
#include "somnia/lib/common_basic.h"
#include "somnia/test/gremlin/rpc_replayer.h"
#include "somnia/test/gremlin/transaction_generator.h"
#include "somnia/test/gremlin/user_manager.h"

namespace somnia::gremlin {

// An interface that the implementor can use to describe a strategy for a particular endpoint.
struct GremlinStrategyBase {
  virtual void Tick() = 0;
  virtual void LogInfo() = 0;
  virtual ~GremlinStrategyBase() = default;
};

// Gremlin strategy for eth_sendRawTransaction. This simply generates transactions via the
// `TransactionGenerator` and sends them to the `eth_sendRawTransaction` JSONRPC method.
struct EthSendRawTransactionStrategy : GremlinStrategyBase {
  static constexpr std::string_view kStrategyName = "eth_sendRawTransaction";

  struct Parameters {
    std::uint64_t transactions_per_second = 1000;
    std::uint64_t max_transactions_in_flight = 5000;
  };

  EthSendRawTransactionStrategy(Parameters parameters, const ChainParameters chain_parameters,
                                api::APIClient& api_client,
                                TransactionGenerator& transaction_generator,
                                UserManager& user_manager);

  virtual void Tick() override;
  virtual void LogInfo() override;

private:
  Parameters parameters;
  const ChainParameters chain_parameters;
  api::APIClient& api_client;
  TransactionGenerator& transaction_generator;
  UserManager& user_manager;

  MonotonicClock::time_point start_time;

  // Stats
  std::uint64_t num_transactions_submitted = 0;
  std::uint64_t num_transactions_in_flight = 0;
  std::uint64_t ok_count = 0;
  std::uint64_t error_count = 0;
  UnorderedMap<std::string, std::uint64_t> error_type_counts;

  void SendRawTransaction();
};

// Gremlin strategy for eth_call. This simply generates transactions via the
// `TransactionGenerator` and sends them to the `eth_call` JSONRPC method.
struct EthCallStrategy : GremlinStrategyBase {
  static constexpr std::string_view kStrategyName = "eth_call";

  struct Parameters {
    std::uint64_t transactions_per_second = 1000;
    std::uint64_t max_transactions_in_flight = 5000;
  };

  EthCallStrategy(Parameters parameters, const ChainParameters chain_parameters,
                  api::APIClient& api_client, TransactionGenerator& transaction_generator,
                  UserManager& user_manager);

  virtual void Tick() override;
  virtual void LogInfo() override;

private:
  Parameters parameters;
  const ChainParameters chain_parameters;
  api::APIClient& api_client;
  TransactionGenerator& transaction_generator;
  UserManager& user_manager;

  MonotonicClock::time_point start_time;

  // Stats
  std::uint64_t num_transactions_submitted = 0;
  std::uint64_t num_transactions_in_flight = 0;
  std::uint64_t ok_count = 0;
  std::uint64_t error_count = 0;
  UnorderedMap<std::string, std::uint64_t> error_type_counts;

  void SendSimulatedTransaction();
};

struct EthReplayRpcRecordingStrategy : GremlinStrategyBase {
  static constexpr std::string_view kStrategyName = "gremlin_replayRpcRecording";

  struct Parameters {
    enum class Mode { RANDOM = 0, REALTIME };
    Mode mode = Mode::RANDOM;
    std::uint64_t target_rpcs_per_second = 10;
  };

  EthReplayRpcRecordingStrategy(Parameters& parameters, const ChainParameters& chain_parameters,
                                api::APIClient& api_client, RpcReplayer& rpc_replayer,
                                TransactionGenerator& transaction_generator,
                                UserManager& user_manager);

  virtual void Tick() override;
  virtual void LogInfo() override;

private:
  Parameters parameters;
  ChainParameters chain_parameters;
  api::APIClient& api_client;
  RpcReplayer& rpc_replayer;
  TransactionGenerator& transaction_generator;
  UserManager& user_manager;
  MonotonicClock::time_point last_tick_time = MonotonicClock::now();
  std::size_t num_rpcs_sent = 0;
  std::size_t num_rpcs_responded = 0;
  std::size_t num_rpcs_timeout = 0;
  std::size_t num_raw_transactions_sent = 0;
};
}  // namespace somnia::gremlin