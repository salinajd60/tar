#pragma once

#include "somnia/api/api_rpc_recorder.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/test/gremlin/transaction_generator.h"

namespace somnia::gremlin {

struct RpcReplayer {
  struct ReplayableRpc {
    std::string method;
    std::uint64_t timestamp;
    std::variant<api::RecordedRpcOwned, TransactionGenerator::Transactionkey> rpc;
  };

  RpcReplayer(const ChainParameters& chain_parameters, TransactionGenerator& transaction_generator)
  : chain_parameters{chain_parameters}, transaction_generator{transaction_generator} {}

  void LoadRpcRecording(std::string rpc_recording_path) {
    for (const auto& file : std::filesystem::directory_iterator(rpc_recording_path)) {
      if (file.path().extension() != ".bin") {
        spdlog::warn("Found unexpected file format {} when attempting to load RPC recordings.",
                     file.path().filename().c_str());
        continue;
      }

      spdlog::info("Reading file {} with size {}...", file.path().filename().c_str(),
                   file.file_size());

      api::RecordedRpcReader reader{file.path()};
      api::RecordedRpcOwned request;
      std::size_t initial_recorded_request_size = recorded_requests.size();
      while (reader.ReadNextRpc(request)) {
        if (request.method == "eth_sendRawTransaction") {
          // This is a send raw transaction request. Try to extract out the raw transaction and add
          // this to the Gremlin TransactionGenerator corpus. This would allow us to best effort
          // "replay" this transaction with a valid test account.

          api::APISubmitEthereumTransactionRPCHandler::Request request_parameters;
          if (json::TryDeserialiseJSON(request.json_encoded_request, request_parameters)) {
            auto& [rlp_encoded_transaction_bundle] = request_parameters.items;

            // Try adding this transaction to the corpus.
            auto transaction_key = transaction_generator.TryAddRawTransaction(
                chain_parameters, rlp_encoded_transaction_bundle.data);

            if (transaction_key) {
              // And store the key for this transaction in our recorded requests. We can use this
              // key to reproduce a similar transaction from the TransactionGenerator on replay.
              recorded_requests.emplace_back(request.method, request.request_timestamp,
                                             *transaction_key);
              continue;
            }
          }

          // This eth_sendRawTransaction request was poorly formed. Send this as a regular RPC
          // instead and let the API server handle it.
          spdlog::warn(
              "Found invalid eth_sendRawTransaction RPC {} in file {}. This is not added to "
              "the TransactionGenerator.",
              request.json_encoded_request, file.path().filename().c_str());
        }

        // Add this RPC to our corpus.
        recorded_requests.emplace_back(request.method, request.request_timestamp, request);
      }

      spdlog::info("Successfully read {} RPCs from file.",
                   recorded_requests.size() - initial_recorded_request_size);
    }

    // Then sort the recorded requests by timestamp, which would allow us to replay transactions in
    // order.
    std::sort(
        recorded_requests.begin(), recorded_requests.end(),
        [](const ReplayableRpc& a, const ReplayableRpc& b) { return a.timestamp < b.timestamp; });

    // And restart our internal clock.
    Restart();
  }

  const ReplayableRpc& GetRandomRpcRequest() const {
    RELEASE_ASSERT(HasAnyRpcRequests());
    std::size_t rpc_index = RandomInteger<std::size_t>(0, recorded_requests.size() - 1);
    return recorded_requests[rpc_index];
  }

  Span<const ReplayableRpc> GetNextRpcs(std::uint64_t delta_time) {
    // Returns the span of all RPCs with timestamps from the time set by the last call to
    // `GetNextRpcs()` to the next given delta_time.
    current_time += delta_time;

    std::size_t initial_index = current_rpc_index;
    while (current_rpc_index < recorded_requests.size()) {
      if (recorded_requests[current_rpc_index].timestamp > current_time) {
        // This next RPC's timestamp is beyond what this `delta_time` includes. Return this window
        // of recorded RPCs.
        return {recorded_requests.begin() + initial_index,
                recorded_requests.begin() + current_rpc_index};
      }
      current_rpc_index++;
    }

    // We must have reached the end of our recording. Restart our internal clock, which will start
    // the next `GetNextRpcs()` call from our first recorded RPC.
    Restart();

    // And return the running window.
    return {recorded_requests.begin() + initial_index,
            recorded_requests.begin() + current_rpc_index};
  }

  bool HasAnyRpcRequests() const {
    return recorded_requests.size() > 0;
  }

private:
  const ChainParameters& chain_parameters;
  TransactionGenerator& transaction_generator;
  std::vector<ReplayableRpc> recorded_requests;
  std::uint64_t current_time = 0;
  std::uint64_t current_rpc_index = 0;

  void Restart() {
    current_rpc_index = 0;
    current_time = 0;

    // Reset the current time to the timestamp of our first RPC chronologically.
    if (!recorded_requests.empty()) {
      current_time = recorded_requests.front().timestamp;
    }
  }
};

}  // namespace somnia::gremlin