#pragma once

#include "somnia/api/api_common.h"
#include "somnia/api/api_encoding.h"
#include "somnia/api/api_filter.h"
#include "somnia/api/api_host_interface.h"
#include "somnia/api/api_shared_resources.h"
#include "somnia/api/handlers/api_subscriptions.h"
#include "somnia/api/tracing/api_call_tracer.h"
#include "somnia/api/tracing/api_prestate_tracer.h"
#include "somnia/lib/json.h"
#include "somnia/parameters/parameters.h"

namespace somnia::api {

struct CallTracerConfig {
  std::optional<bool> onlyTopCall;
};

using CallTracerOutput = APICallTracer::JSONCallFrame;

struct TracerParameters {
  std::optional<std::string> tracer;
  std::optional<json::RawJsonString> tracerConfig;
};

struct PrestateTracerConfig {
  std::optional<bool> diffMode;
};

using PrestateTracerNonDiffOutput = APIPrestateTracer::JSONStateMap;

struct PrestateTracerDiffOutput {
  APIPrestateTracer::JSONStateMap pre;
  APIPrestateTracer::JSONStateMap post;
};

struct APIDebugTraceCallRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "debug_traceCall";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  static constexpr bool kRequiresNodeReady = true;

  using Request = std::tuple<APIEthTransactionRequest, BlockLabelOrHash, TracerParameters>;
  using Response = json::RawJsonString;

  APIDebugTraceCallRPCHandler(const ChainParameters& chain_parameters,
                              APISharedResources& shared_resources);

  void HandleRequest(const RequestDetails&, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APIDebugTraceTransactionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "debug_traceTransaction";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  static constexpr bool kRequiresNodeReady = true;

  using Request = std::tuple<TransactionId, TracerParameters>;
  using Response = json::RawJsonString;

  APIDebugTraceTransactionRPCHandler(const ChainParameters& chain_parameters,
                                     StorageDatabase& storage_database,
                                     APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
  RPCResult<Response>
  TraceTransaction(const LedgerBlock& ledger_block, const TransactionId& transaction_id,
                   const TransactionView& transaction,
                   const history::HistoricalTransactionReceipt& transaction_receipt,
                   const OrderedMap<LedgerBlockNumber, Hash>& previous_block_hashes,
                   const TracerParameters& parameters, TransactionExecutor& transaction_executor);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  APISharedResources& shared_resources;

  bool TraceTransactionInExecutor(const LedgerBlock& ledger_block,
                                  const TransactionId& transaction_id,
                                  const TransactionView& transaction,
                                  const history::HistoricalTransactionReceipt& transaction_receipt,
                                  const OrderedMap<LedgerBlockNumber, Hash>& previous_block_hashes,
                                  ExecutionTracer& tracer,
                                  TransactionExecutor& transaction_executor);
};

struct APIDebugTraceBlockByHashRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "debug_traceBlockByHash";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;
  static constexpr bool kRequiresNodeReady = true;

  struct TraceResult {
    Hash txHash;
    std::optional<json::RawJsonString> result;
    std::optional<std::string> error;

    bool operator==(const TraceResult&) const = default;
  };

  using Request = std::tuple<Hash, TracerParameters>;
  using Response = std::vector<TraceResult>;

  APIDebugTraceBlockByHashRPCHandler(const ChainParameters& chain_parameters,
                                     StorageDatabase& storage_database,
                                     APISharedResources& shared_resources,
                                     APIDebugTraceTransactionRPCHandler& trace_transaction_handler);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  APISharedResources& shared_resources;
  APIDebugTraceTransactionRPCHandler& trace_transaction_handler;
};

struct APIDebugTraceBlockByNumberRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "debug_traceBlockByNumber";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;
  static constexpr bool kRequiresNodeReady = true;

  using Request = std::tuple<BlockLabel, TracerParameters>;
  using Response = APIDebugTraceBlockByHashRPCHandler::Response;

  APIDebugTraceBlockByNumberRPCHandler(
      APISharedResources& shared_resources,
      APIDebugTraceBlockByHashRPCHandler& trace_block_by_hash_handler);

  void HandleRequest(RequestDetails, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
  APIDebugTraceBlockByHashRPCHandler& trace_block_by_hash_handler;
};

}  // namespace somnia::api