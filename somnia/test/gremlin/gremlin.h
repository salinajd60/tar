#pragma once

#include "somnia/api/api_client.h"
#include "somnia/parameters/parameters.h"
#include "somnia/test/gremlin/gremlin_strategies.h"
#include "somnia/test/gremlin/transaction_generator.h"
#include "somnia/test/gremlin/user_manager.h"
#include "somnia/test/test_user.h"

namespace somnia::gremlin {

// Gremlin - In the Royal Air Force (dating back to World War II), problems with an aircraft would
// be blamed upon the work of 'fictitious devilish spirits' called Gremlins.
// https://en.wikipedia.org/wiki/Gremlin
//
// This Gremlin will hopefully help us find problems with our aircraft (blockchain) :)
struct Gremlin {
  struct Parameters {
    ChainParameters chain_parameters;
    std::string rpc_websocket_url;

    RealClock::duration tick_period = std::chrono::milliseconds(100);
    Optional<RealClock::duration> info_period = std::chrono::seconds(5);

    // Strategy parameters
    EthSendRawTransactionStrategy::Parameters eth_send_raw_transaction_strategy_parameters;
    EthCallStrategy::Parameters eth_call_strategy_parameters;
    EthReplayRpcRecordingStrategy::Parameters eth_replay_rpc_recording_strategy;
  };

  Parameters parameters;
  TransactionGenerator& transaction_generator;
  RpcReplayer& rpc_replayer;

  Gremlin(Parameters parameters, TransactionGenerator& transaction_generator,
          RpcReplayer& rpc_replayer, UserManager& test_user_set);

  void Start();
  void Stop();

private:
  Optional<event_loop::EventLoop> event_loop = std::nullopt;
  Optional<BackgroundThread> background_thread = std::nullopt;
  Optional<api::APIClient> api_client = std::nullopt;
  UserManager& user_manager;

  UnorderedMap<std::string_view, std::unique_ptr<GremlinStrategyBase>> strategies;

  template <typename Strategy, typename... Args>
    requires std::constructible_from<Strategy, Args...>
  void RegisterStrategy(Args&&... args);
  void Tick();
  void LogInfo();
};

}  // namespace somnia::gremlin
