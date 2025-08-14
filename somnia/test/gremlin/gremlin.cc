#include "somnia/test/gremlin/gremlin.h"
#include "somnia/test/gremlin/gremlin_strategies.h"
#include "somnia/test/gremlin/transaction_generator.h"
#include "somnia/test/gremlin/user_manager.h"

namespace somnia::gremlin {

Gremlin::Gremlin(Parameters parameters, TransactionGenerator& transaction_generator,
                 RpcReplayer& rpc_replayer, UserManager& user_manager)
: parameters{parameters}
, transaction_generator{transaction_generator}
, rpc_replayer{rpc_replayer}
, user_manager{user_manager} {}

void Gremlin::Start() {
  event_loop.emplace("gremlin");
  event_loop->SetRepeatedTimer(parameters.tick_period, [this]() { Tick(); });
  if (parameters.info_period.has_value()) {
    event_loop->SetRepeatedTimer(*parameters.info_period, [this]() { LogInfo(); });
  }
  api::APIClientParameters api_client_parameters;
  api_client_parameters.rpc_timeout = std::chrono::seconds(5);
  api_client.emplace(api_client_parameters, *event_loop, parameters.rpc_websocket_url);

  // Register the strategies.
  if (transaction_generator.HasAnyTransactions()) {
    RegisterStrategy<EthSendRawTransactionStrategy>(
        parameters.eth_send_raw_transaction_strategy_parameters, parameters.chain_parameters,
        *api_client, transaction_generator, user_manager);
    RegisterStrategy<EthCallStrategy>(parameters.eth_call_strategy_parameters,
                                      parameters.chain_parameters, *api_client,
                                      transaction_generator, user_manager);
  }
  if (rpc_replayer.HasAnyRpcRequests()) {
    RegisterStrategy<EthReplayRpcRecordingStrategy>(
        parameters.eth_replay_rpc_recording_strategy, parameters.chain_parameters, *api_client,
        rpc_replayer, transaction_generator, user_manager);
  }

  background_thread.emplace("gremlin", [this](const IsRunningFlag& running) {
    event_loop->BlockingRunEventLoop(running);
  });
}

void Gremlin::Stop() {
  background_thread = std::nullopt;
  event_loop = std::nullopt;
  api_client = std::nullopt;

  strategies.clear();
}

void Gremlin::LogInfo() {
  for (const auto& [strategy_name, strategy] : strategies) {
    // Print out a header for each strategy, e.g. "===========eth_call===========".
    spdlog::info("{:=^30}", strategy_name);
    // Print out the strategy's info.
    strategy->LogInfo();
  }
}

template <typename Strategy, typename... Args>
  requires std::constructible_from<Strategy, Args...>
void Gremlin::RegisterStrategy(Args&&... args) {
  RELEASE_ASSERT(!strategies.count(Strategy::kStrategyName));

  strategies.emplace(Strategy::kStrategyName,
                     std::make_unique<Strategy>(std::forward<Args>(args)...));
}

void Gremlin::Tick() {
  for (const auto& [_, strategy] : strategies) {
    strategy->Tick();
  }
}

}  // namespace somnia::gremlin