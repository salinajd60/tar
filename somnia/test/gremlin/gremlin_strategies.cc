#include "somnia/test/gremlin/gremlin_strategies.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/api_common.h"
#include "somnia/api/api_rpc_recorder.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/lib/common_basic.h"
#include "somnia/test/gremlin/rpc_replayer.h"
#include "somnia/test/gremlin/transaction_generator.h"
#include "somnia/test/gremlin/user_manager.h"

namespace somnia::gremlin {

EthSendRawTransactionStrategy::EthSendRawTransactionStrategy(
    Parameters parameters, ChainParameters chain_parameters, api::APIClient& api_client,
    TransactionGenerator& transaction_generator, UserManager& user_manager)
: parameters{parameters}
, chain_parameters{chain_parameters}
, api_client{api_client}
, transaction_generator{transaction_generator}
, user_manager{user_manager}
, start_time{MonotonicClock::now()} {}

void EthSendRawTransactionStrategy::Tick() {
  auto milliseconds_since_start = DurationToUnixMillis(MonotonicClock::now() - start_time);
  std::uint64_t target_num_transactions_to_submit =
      (parameters.transactions_per_second * milliseconds_since_start) / 1000;

  while (num_transactions_submitted < target_num_transactions_to_submit &&
         num_transactions_in_flight <= parameters.max_transactions_in_flight) {
    SendRawTransaction();

    // Then count that we have submitted this transaction.
    ++num_transactions_submitted;
    ++num_transactions_in_flight;
  }
}

void EthSendRawTransactionStrategy::LogInfo() {
  auto milliseconds_since_start = DurationToUnixMillis(MonotonicClock::now() - start_time);
  double tps = 1000.0 * num_transactions_submitted / milliseconds_since_start;

  spdlog::info("Transactions sent: {} ({:.4f} tps). ", num_transactions_submitted, tps);
  spdlog::info("Transactions in-flight: {} (max {}). ", num_transactions_in_flight,
               parameters.max_transactions_in_flight);
  spdlog::info("Responses received: {} (ok: {}, error: {})", ok_count + error_count, ok_count,
               error_count);
  spdlog::info("Error types: {}", error_type_counts.empty() ? "none" : "");
  for (const auto& [error_string, count] : error_type_counts) {
    spdlog::info(" - \"{}\": {}", error_string, count);
  }
}

void EthSendRawTransactionStrategy::SendRawTransaction() {
  UserAccount& test_user = user_manager.GetRandomReadyUser();

  // Generate a transaction.
  std::vector<std::uint8_t> resigned_transaction;
  transaction_generator.GenerateRandomRawTransaction(
      chain_parameters, resigned_transaction, test_user.user, test_user.next_transaction_nonce);

  // Send it.
  api_client.RunRequest<api::APISubmitEthereumTransactionRPCHandler>(
      json::HexEncodedBytes::FromSpan(std::move(resigned_transaction)),
      [this,
       &test_user](api::RPCResult<api::APISubmitEthereumTransactionRPCHandler::Response> response) {
        if (response.is_ok()) {
          ++ok_count;
        } else {
          ++error_count;
          const std::string& error_msg = response.error().error;
          ++error_type_counts[error_msg];

          if (error_msg.contains("NONCE")) {
            test_user.RefreshNonce(api_client);
          }
        }
        --num_transactions_in_flight;
      });

  ++test_user.next_transaction_nonce;
}

EthCallStrategy::EthCallStrategy(Parameters parameters, ChainParameters chain_parameters,
                                 api::APIClient& api_client,
                                 TransactionGenerator& transaction_generator,
                                 UserManager& user_manager)
: parameters{parameters}
, chain_parameters{chain_parameters}
, api_client{api_client}
, transaction_generator{transaction_generator}
, user_manager{user_manager}
, start_time{MonotonicClock::now()} {}

void EthCallStrategy::Tick() {
  auto milliseconds_since_start = DurationToUnixMillis(MonotonicClock::now() - start_time);
  std::uint64_t target_num_transactions_to_submit =
      (parameters.transactions_per_second * milliseconds_since_start) / 1000;

  while (num_transactions_submitted < target_num_transactions_to_submit &&
         num_transactions_in_flight <= parameters.max_transactions_in_flight) {
    SendSimulatedTransaction();

    // Then count that we have submitted this transaction.
    ++num_transactions_submitted;
    ++num_transactions_in_flight;
  }
}
void EthCallStrategy::LogInfo() {
  auto milliseconds_since_start = DurationToUnixMillis(MonotonicClock::now() - start_time);
  double tps = 1000.0 * num_transactions_submitted / milliseconds_since_start;

  spdlog::info("Transactions sent: {} ({:.4f} tps). ", num_transactions_submitted, tps);
  spdlog::info("Transactions in-flight: {} (max {}). ", num_transactions_in_flight,
               parameters.max_transactions_in_flight);
  spdlog::info("Responses received: {} (ok: {}, error: {})", ok_count + error_count, ok_count,
               error_count);
  spdlog::info("Error types: {}", error_type_counts.empty() ? "none" : "");
  for (const auto& [error_string, count] : error_type_counts) {
    spdlog::info(" - \"{}\": {}", error_string, count);
  }
}

void EthCallStrategy::SendSimulatedTransaction() {
  UserAccount& test_user = user_manager.GetRandomReadyUser();

  // Generate a transaction.
  api::APIEthTransactionRequest transaction = transaction_generator.GenerateEthTransactionRequest(
      chain_parameters, test_user.user, test_user.next_transaction_nonce);

  // Send it.
  api_client.RunRequest<api::APISimulateTransactionRPCHandler>(
      std::move(transaction),
      [this, &test_user](api::RPCResult<api::APISimulateTransactionRPCHandler::Response> response) {
        if (response.is_ok()) {
          ++ok_count;
        } else {
          ++error_count;
          const std::string& error_msg = response.error().error;
          ++error_type_counts[error_msg];

          if (error_msg.contains("NONCE")) {
            test_user.RefreshNonce(api_client);
          }
        }
        --num_transactions_in_flight;
      });

  ++test_user.next_transaction_nonce;
}

EthReplayRpcRecordingStrategy::EthReplayRpcRecordingStrategy(
    Parameters& parameters, const ChainParameters& chain_parameters, api::APIClient& api_client,
    RpcReplayer& rpc_replayer, TransactionGenerator& transaction_generator,
    UserManager& user_manager)
: parameters{parameters}
, chain_parameters{chain_parameters}
, api_client{api_client}
, rpc_replayer{rpc_replayer}
, transaction_generator{transaction_generator}
, user_manager{user_manager}
, last_tick_time{MonotonicClock::now()} {}

void EthReplayRpcRecordingStrategy::Tick() {
  auto current_time = MonotonicClock::now();
  auto delta_time_millis =
      std::chrono::duration_cast<std::chrono::milliseconds>(current_time - last_tick_time);
  last_tick_time = current_time;

  auto replay_rpc_request = [&](const RpcReplayer::ReplayableRpc& rpc) {
    Match(
        rpc.rpc,
        [&](const api::RecordedRpcOwned& rpc_record) {
          api_client.SendEncodedRequest(rpc_record.json_encoded_request,
                                        [&](api::RPCResult<std::string_view> response_result) {
                                          if (!response_result) {
                                            // This RPC timed out.
                                            num_rpcs_timeout++;
                                            return;
                                          }

                                          // This RPC received a response, update our counter.
                                          num_rpcs_responded++;
                                        });
          num_rpcs_sent++;
        },
        [&](const TransactionGenerator::Transactionkey& transaction_key) {
          UserAccount& test_user = user_manager.GetRandomReadyUser();

          // Generate a transaction.
          std::vector<std::uint8_t> resigned_transaction;
          transaction_generator.GenerateRawTransaction(
              chain_parameters, resigned_transaction, test_user.user,
              test_user.next_transaction_nonce, transaction_key);

          // Send it.
          api_client.RunRequest<api::APISubmitEthereumTransactionRPCHandler>(
              json::HexEncodedBytes::FromSpan(std::move(resigned_transaction)),
              [this, &test_user](
                  api::RPCResult<api::APISubmitEthereumTransactionRPCHandler::Response> response) {
                num_rpcs_responded++;

                if (response.is_ok()) {
                  ++test_user.next_transaction_nonce;
                } else {
                  const std::string& error_msg = response.error().error;

                  // Reset the user nonce if we get a nonce error.
                  if (error_msg.contains("NONCE")) {
                    test_user.RefreshNonce(api_client);
                  }
                }
              });

          num_raw_transactions_sent++;
        });
  };

  switch (parameters.mode) {
  case Parameters::Mode::REALTIME: {
    // Play transactions in order, as provided by the replayer for this time delta.
    auto rpcs_to_send = rpc_replayer.GetNextRpcs(delta_time_millis.count());
    for (auto& rpc : rpcs_to_send) {
      replay_rpc_request(rpc);
    }
    break;
  }
  case Parameters::Mode::RANDOM: {
    // Fetch and replay random transaction from the replayer.
    std::uint64_t num_rpcs_to_send =
        delta_time_millis.count() * parameters.target_rpcs_per_second / 1000;
    for (std::size_t i = 0; i < num_rpcs_to_send; i++) {
      replay_rpc_request(rpc_replayer.GetRandomRpcRequest());
    }

    break;
  }
  }
}

void EthReplayRpcRecordingStrategy::LogInfo() {
  spdlog::info("RPCs sent: {}, of which {} are transactions.", num_rpcs_sent,
               num_raw_transactions_sent);
  spdlog::info("RPCs with responses: {}", num_rpcs_responded);
  spdlog::info("RPCs timeouts: {}", num_rpcs_timeout);
  spdlog::info("RPCs in-flight: {}", num_rpcs_sent - num_rpcs_responded - num_rpcs_timeout);
}

}  // namespace somnia::gremlin