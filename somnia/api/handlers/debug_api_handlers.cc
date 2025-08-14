#include "somnia/api/handlers/debug_api_handlers.h"

#include "somnia/api/tracing/api_op_tracer.h"
#include "somnia/api/tracing/api_prestate_tracer.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::api {

APIDebugTraceCallRPCHandler::APIDebugTraceCallRPCHandler(const ChainParameters& chain_parameters,
                                                         APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIDebugTraceCallRPCHandler::HandleRequest(
    const RequestDetails&, Request request, std::function<void(RPCResult<Response>)> on_response) {
  const auto& [transaction_request, block_label_or_hash, parameters] = request;

  // Check the gas limit.
  if (transaction_request.gas.value_or(0) >
      chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit) {
    on_response(RPCError("rpc execution gas limit exceeded"));
    return;
  }

  // Resolve the block number to run the call on.
  LedgerBlockNumber block_number;
  if (block_label_or_hash.block_hash) {
    Result<history::HistoricalLedgerBlock> block =
        shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(
            *block_label_or_hash.block_hash);
    if (!block) {
      on_response(RPCError::ShouldProxy("block not found"));
      return;
    }
    block_number = block->ledger_block.consensus_block.block_number;
  } else {
    block_number =
        block_label_or_hash.block_label->ResolveBlockNumber(shared_resources.GetHistoryReader());
  }

  // Build the transaction itself.
  TransactionOwned transaction = transaction_request.GetTransaction(chain_parameters);

  // Run the trace using a historical reader.
  shared_resources.RunOnHistoricalState(
      block_number,
      [this, on_response = std::move(on_response), parameters,
       transaction =
           std::move(transaction)](RPCResult<WorldStateHistoricalReader&> historical_reader) {
        if (!historical_reader) {
          on_response(historical_reader.error());
          return;
        }

        // Create a TransactionExecutor for this trace, using the historical reader.
        TransactionExecutor transaction_executor{chain_parameters, *historical_reader};

        // Then run the trace.
        TransactionExecutor::ExecutionParameters execution_parameters;
        execution_parameters.should_simulate = true;
        execution_parameters.privileged_execution = true;
        execution_parameters.force_increment_nonce = true;
        TransactionReceipt receipt;

        if (!parameters.tracer) {
          APIOpTracer tracer;
          execution_parameters.transaction_tracer = tracer;
          transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
          return on_response(json::SerialiseJSON(tracer.ConsumeResult()));
        }

        if (*parameters.tracer == "callTracer") {
          CallTracerConfig config;
          if (parameters.tracerConfig) {
            if (!json::TryDeserialiseJSON(parameters.tracerConfig->string, config)) {
              return on_response(RPCError{"invalid config"});
            }
          }

          APICallTracer tracer;
          execution_parameters.transaction_tracer = tracer;
          transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

          if (tracer.RanAnyCallFrame()) {
            CallTracerOutput output{tracer.ConsumeResult()};
            if (config.onlyTopCall.value_or(false)) {
              output.calls.clear();
            }
            return on_response(json::SerialiseJSON(output));
          } else {
            return on_response(RPCError{"no call frame"});
          }
        }

        if (*parameters.tracer == "prestateTracer") {
          PrestateTracerConfig config;
          if (parameters.tracerConfig) {
            if (!json::TryDeserialiseJSON(parameters.tracerConfig->string, config)) {
              return on_response(RPCError{"invalid config"});
            }
          }

          // Execute the transaction to get the recording.
          WorldStateRecording recording;
          execution_parameters.output_recording = recording;
          transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

          // The tracer adds accessed accounts to the recording, so the transaction must be executed
          // again with the supplied recording to return the correct difference
          APIPrestateTracer tracer{recording};
          execution_parameters.transaction_tracer = tracer;
          execution_parameters.input_recording = recording;
          transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

          if (config.diffMode.value_or(false)) {
            PrestateTracerDiffOutput output{std::move(tracer.pre_state),
                                            std::move(tracer.post_state)};
            return on_response(json::SerialiseJSON(output));
          } else {
            PrestateTracerNonDiffOutput output = std::move(tracer.pre_state);
            return on_response(json::SerialiseJSON(output));
          }
        }

        return on_response(RPCError{"unknown tracer"});
      });
}

APIDebugTraceTransactionRPCHandler::APIDebugTraceTransactionRPCHandler(
    const ChainParameters& chain_parameters, StorageDatabase& storage_database,
    APISharedResources& shared_resources)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, shared_resources{shared_resources} {}

void APIDebugTraceTransactionRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  auto& [transaction_id, parameters] = request;

  // Lookup the transaction.
  LedgerBlock block;
  history::HistoricalTransactionBundle bundle;
  TransactionView transaction;
  history::HistoricalTransactionReceipt transaction_receipt;
  if (!shared_resources.GetHistoryReader().LoadTransaction(transaction_id, block, bundle,
                                                           transaction, transaction_receipt)) {
    // The transaction does not exist.
    on_response(RPCError::ShouldProxy("transaction not found"));
    return;
  }

  if (block.consensus_block.block_number >
      shared_resources.GetHistoryReader().GetLatestBlockNumber()) {
    // This node has been reset to run before this transaction bundle was created. If we attempt to
    // replay this transaction, it may rely on world state which does not exist in the current
    // replay of the chain (e.g. Cabinet contracts). The transaction should therefore be considered
    // not present yet.
    on_response(RPCError::ShouldProxy("transaction not found"));
    return;
  }

  // Load the previous block hashes for the BLOCKHASH op.
  Result<OrderedMap<LedgerBlockNumber, Hash>> previous_block_hashes =
      shared_resources.GetHistoryReader().LoadPreviousBlockHashes(
          block.consensus_block.block_number);
  if (!previous_block_hashes) {
    // The previous block hashes have been pruned.
    on_response(RPCError::ShouldProxy("previous blocks not found"));
    return;
  }

  // Run the trace using a historical reader, but no need to load any snapshots as all required
  // state is included in the recording.
  auto historical_state_reader =
      shared_resources.GetSharedWorldState().CreateHistoricalReader(storage_database);

  // Create a TransactionExecutor for this trace, using the historical reader.
  TransactionExecutor transaction_executor{chain_parameters, *historical_state_reader};

  // Then trace the transaction on this executor.
  on_response(TraceTransaction(block, transaction_id, transaction, transaction_receipt,
                               *previous_block_hashes, parameters, transaction_executor));
}

RPCResult<json::RawJsonString> APIDebugTraceTransactionRPCHandler::TraceTransaction(
    const LedgerBlock& ledger_block, const TransactionId& transaction_id,
    const TransactionView& transaction,
    const history::HistoricalTransactionReceipt& transaction_receipt,
    const OrderedMap<LedgerBlockNumber, Hash>& previous_block_hashes,
    const TracerParameters& parameters, TransactionExecutor& transaction_executor) {
  if (transaction_receipt.transaction_receipt.execution_gas_consumed >
      chain_parameters.local_parameters.api_parameters
          .maximum_debug_trace_transaction_execution_gas_limit) {
    return RPCError("rpc execution gas limit exceeded");
  }

  if (!transaction_receipt.recording) {
    // We do not have the recording so cannot trace this transaction.
    return RPCError::ShouldProxy("tracing not supported for transaction");
  }

  if (!parameters.tracer) {
    // The default tracer is the op tracer. Create the tracer.
    APIOpTracer tracer;

    // Trace the transaction.
    if (!TraceTransactionInExecutor(ledger_block, transaction_id, transaction, transaction_receipt,
                                    previous_block_hashes, tracer, transaction_executor)) {
      return RPCError{"unexpected result"};
    }

    // And return the result.
    return json::SerialiseJSON(tracer.ConsumeResult());
  }

  if (*parameters.tracer == "callTracer") {
    // Load the call tracer config.
    CallTracerConfig config;
    if (parameters.tracerConfig) {
      if (!json::TryDeserialiseJSON(parameters.tracerConfig->string, config)) {
        return RPCError{"invalid config"};
      }
    }

    // Create the tracer.
    APICallTracer tracer;

    // Trace the transaction.
    if (!TraceTransactionInExecutor(ledger_block, transaction_id, transaction, transaction_receipt,
                                    previous_block_hashes, tracer, transaction_executor)) {
      return RPCError{"unexpected result"};
    }

    // And return the result.
    if (tracer.RanAnyCallFrame()) {
      CallTracerOutput output{tracer.ConsumeResult()};

      if (config.onlyTopCall.value_or(false)) {
        // Remove all but the top call.
        output.calls.clear();
      }

      return json::SerialiseJSON(output);
    } else {
      return RPCError{"no call frame"};
    }
  }

  if (*parameters.tracer == "prestateTracer") {
    // Load the pre-state config.
    PrestateTracerConfig config;
    if (parameters.tracerConfig) {
      if (!json::TryDeserialiseJSON(parameters.tracerConfig->string, config)) {
        return RPCError{"invalid config"};
      }
    }

    // Create the tracer.
    APIPrestateTracer tracer{transaction_receipt.recording->GetAssumingValid()};

    // Trace the transaction.
    if (!TraceTransactionInExecutor(ledger_block, transaction_id, transaction, transaction_receipt,
                                    previous_block_hashes, tracer, transaction_executor)) {
      return RPCError{"unexpected result"};
    }

    // And return the result.
    if (config.diffMode.value_or(false)) {
      PrestateTracerDiffOutput output{std::move(tracer.pre_state), std::move(tracer.post_state)};
      return json::SerialiseJSON(output);
    } else {
      PrestateTracerNonDiffOutput output = std::move(tracer.pre_state);
      return json::SerialiseJSON(output);
    }
  }

  return RPCError{"unknown tracer"};
}

bool APIDebugTraceTransactionRPCHandler::TraceTransactionInExecutor(
    const LedgerBlock& ledger_block, const TransactionId& transaction_id,
    const TransactionView& transaction,
    const history::HistoricalTransactionReceipt& transaction_receipt,
    const OrderedMap<LedgerBlockNumber, Hash>& previous_block_hashes, ExecutionTracer& tracer,
    TransactionExecutor& transaction_executor) {
  // Load the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          ledger_block.consensus_block.block_number);

  // Create a chain state for this block.
  ExecutionChainState chain_state{chain_parameters};
  chain_state.SetBlock(ledger_block.consensus_block,
                       GasPriceOracle::GetGasPrice(ledger_block.execution_block.execution_gas_price,
                                                   versioned_parameters));

  // Load the previous 256 blocks into the chain state for the BLOCKHASH op.
  for (const auto& [block_number, block_hash] : previous_block_hashes) {
    chain_state.SetLedgerBlockHash(block_number, block_hash);
  }

  // Simulate the transaction with the tracer, on the execution core.
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.should_simulate = true;
  execution_parameters.input_recording = transaction_receipt.recording->GetAssumingValid();
  execution_parameters.transaction_tracer = tracer;
  execution_parameters.override_chain_state = chain_state;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // We must get exactly the same result as the original execution.
  if (receipt != transaction_receipt.transaction_receipt) {
    spdlog::warn(
        "Got unexpected receipt after tracing transaction hash {} transaction {}. Expected {} "
        "got {}.",
        transaction_id, transaction, transaction_receipt.transaction_receipt, receipt);
    return false;
  }

  return true;
}

APIDebugTraceBlockByHashRPCHandler::APIDebugTraceBlockByHashRPCHandler(
    const ChainParameters& chain_parameters, StorageDatabase& storage_database,
    APISharedResources& shared_resources,
    APIDebugTraceTransactionRPCHandler& trace_transaction_handler)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, shared_resources{shared_resources}
, trace_transaction_handler{trace_transaction_handler} {}

void APIDebugTraceBlockByHashRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  auto& [block_hash, parameters] = request;

  // Lookup the historical block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(block_hash);
  if (!ledger_block) {
    // The block does not exist.
    on_response(RPCError::ShouldProxy("block not found"));
    return;
  }

  if (ledger_block->ledger_block.consensus_block.block_number >
      shared_resources.GetHistoryReader().GetLatestBlockNumber()) {
    // This node has been reset to run before this block was created. If we attempt to replay this
    // block, it may rely on world state which does not exist in the current replay of the
    // chain (e.g. Cabinet contracts). The block should therefore be considered not present yet.
    on_response(RPCError::ShouldProxy("block not found"));
    return;
  }

  if (ledger_block->transaction_bundles.empty()) {
    // There are no transactions in this block. Return with an empty result before loading the
    // previous blocks as an optimisation in this case.
    on_response(Response{});
    return;
  }

  if (ledger_block->ledger_block.execution_block.execution_gas_limit >
      chain_parameters.local_parameters.api_parameters
          .maximum_debug_trace_block_execution_gas_limit) {
    // The execution gas limit of this block is above the configured allowed limit for tracing.
    // Respond with an error.
    on_response(RPCError{"block tracing execution gas limit exceeded"});
    return;
  }

  // Load the previous block hashes for the BLOCKHASH op.
  Result<OrderedMap<LedgerBlockNumber, Hash>> previous_block_hashes =
      shared_resources.GetHistoryReader().LoadPreviousBlockHashes(
          ledger_block->ledger_block.consensus_block.block_number);

  if (!previous_block_hashes) {
    // The previous block hashes have been pruned.
    on_response(RPCError::ShouldProxy("previous blocks not found"));
    return;
  }

  // Collect the required data from the storage database for each transaction.
  std::vector<TransactionId> transaction_ids;
  std::vector<TransactionOwned> transactions;
  std::vector<history::HistoricalTransactionReceipt> transaction_receipts;
  ledger_block->ForEachTransaction(
      chain_parameters,
      [&](const auto&, const TransactionId& transaction_id, const TransactionView& transaction,
          const history::HistoricalTransactionReceipt& transaction_receipt) {
        transaction_ids.emplace_back(transaction_id);
        transactions.emplace_back(transaction.ToOwned());
        transaction_receipts.emplace_back(transaction_receipt);
      });

  // Run the trace using a historical reader, but no need to load any snapshots as all required
  // state is included in the recording.
  auto historical_state_reader =
      shared_resources.GetSharedWorldState().CreateHistoricalReader(storage_database);

  // Create a TransactionExecutor for this trace, using the historical reader.
  TransactionExecutor transaction_executor{chain_parameters, *historical_state_reader};

  // Then trace each transaction.
  std::vector<TraceResult> results;
  for (std::size_t i = 0; i < transaction_ids.size(); i++) {
    RPCResult<json::RawJsonString> trace_result = trace_transaction_handler.TraceTransaction(
        ledger_block->ledger_block, transaction_ids[i], transactions[i], transaction_receipts[i],
        *previous_block_hashes, parameters, transaction_executor);
    if (!trace_result) {
      // The trace failed. Add the error.
      TraceResult result;
      result.txHash = transaction_ids[i];
      result.error = trace_result.error().error;
      results.emplace_back(std::move(result));
    } else {
      // The trace succeeded. Add the result.
      TraceResult result;
      result.txHash = transaction_ids[i];
      result.result = std::move(trace_result->string);
      results.emplace_back(std::move(result));
    }
  }

  // And fire the callback with the results.
  on_response(std::move(results));
}

APIDebugTraceBlockByNumberRPCHandler::APIDebugTraceBlockByNumberRPCHandler(
    APISharedResources& shared_resources,
    APIDebugTraceBlockByHashRPCHandler& trace_block_by_hash_handler)
: shared_resources{shared_resources}, trace_block_by_hash_handler{trace_block_by_hash_handler} {}

void APIDebugTraceBlockByNumberRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  auto& [block_label, parameters] = request;

  // Get the block number.
  LedgerBlockNumber block_number =
      block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // Lookup the block hash for this block number.
  Result<Hash> block_hash =
      shared_resources.GetHistoryReader().LoadBlockHashFromNumber(block_number);
  if (!block_hash) {
    // The block does not exist.
    on_response(RPCError::ShouldProxy("block not found"));
    return;
  }

  // Then respond using the block by hash RPC handler.
  trace_block_by_hash_handler.HandleRequest(request_details, {*block_hash, parameters},
                                            std::move(on_response));
}

}  // namespace somnia::api