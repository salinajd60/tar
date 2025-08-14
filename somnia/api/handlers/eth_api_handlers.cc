#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/api/api_encoding_impl.h"
#include "somnia/api/api_subscriber.h"
#include "somnia/api/handlers/eth_api_types.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/antithesis/antithesis.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/lib/optional.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/block.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::api {

APINetVersionRPCHandler::APINetVersionRPCHandler(const ChainParameters& chain_parameters)
: chain_parameters{chain_parameters} {}

void APINetVersionRPCHandler::HandleRequest(RequestDetails, Request,
                                            std::function<void(RPCResult<Response>)> on_response) {
  on_response(Response{chain_parameters.protocol_parameters.network_id});
}

APIChainIdRPCHandler::APIChainIdRPCHandler(const ChainParameters& chain_parameters)
: chain_parameters{chain_parameters} {}

void APIChainIdRPCHandler::HandleRequest(RequestDetails, Request,
                                         std::function<void(RPCResult<Response>)> on_response) {
  on_response(Response{chain_parameters.protocol_parameters.chain_id});
}

APISyncingRPCHandler::APISyncingRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APISyncingRPCHandler::HandleRequest(RequestDetails, Request,
                                         std::function<void(RPCResult<Response>)> on_response) {
  // The node becomes ready once it starts executing from its bootstrapped block, which is the
  // point we consider the node no longer "syncing".
  on_response(!shared_resources.NodeIsReady());
}

void APINetListeningRPCHandler::HandleRequest(
    RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response) {
  // We currently just say we are always listening, in order to support this endpoint.
  on_response(Response(true));
}

void APIClientVersionRPCHandler::HandleRequest(
    RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response) {
  on_response(Response(kBuildVersion));
}

void APISha3RPCHandler::HandleRequest(RequestDetails, Request request,
                                      std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& data = std::get<0>(request.items);

  // And return the Keccak256 hash.
  on_response(Response(Keccak256::HashData(data.data)));
}

void APIGetAccountsRPCHandler::HandleRequest(RequestDetails, Request,
                                             std::function<void(RPCResult<Response>)> on_response) {
  // We currently do not support a user adding private keys for a Somnia node to manager, so we
  // always return the empty list.
  on_response(Response({}));
}

APISimulateTransactionRPCHandler::APISimulateTransactionRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APISimulateTransactionRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [transaction_request, block_label_or_hash, state_overrides] = request.items;

  // Validate the transaction gas.
  if (transaction_request.gas.value_or(0) >
      chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit) {
    on_response(RPCError("rpc execution gas limit exceeded"));
    return;
  }

  // Load the block label this simulation is requesting.
  BlockLabel block_label;
  if (block_label_or_hash.block_hash) {
    // The request is asking for a specific block hash. Load the block number this refers to
    // instead.
    Result<history::HistoricalLedgerBlock> requested_block =
        shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(
            *block_label_or_hash.block_hash);
    if (!requested_block) {
      on_response(RPCError::ShouldProxy("block not found"));
      return;
    }
    block_label =
        BlockLabel::BlockNumberLabel(requested_block->ledger_block.consensus_block.block_number);
  } else {
    // The request contains a block label. Use that directly.
    block_label = *block_label_or_hash.block_label;
  }

  // Get the state overrides and convert them to simulation parameters.
  const auto simulation_parameters = OverrideSetToSimulationParameters(state_overrides);

  // Check if there were any errors.
  if (!simulation_parameters) {
    on_response(simulation_parameters.error());
    return;
  }

  // Create the transaction.
  TransactionOwned transaction = transaction_request.GetTransaction(chain_parameters);

  if (block_label.block_number) {
    // This call is requesting a simulation on a specific block number. Run the request with a
    // historical reader setup for this block number.
    shared_resources.RunOnHistoricalState(
        *block_label.block_number,
        [this, transaction = std::move(transaction),
         simulation_parameters = std::move(*simulation_parameters),
         on_response =
             std::move(on_response)](RPCResult<WorldStateHistoricalReader&> historical_reader) {
          if (!historical_reader) {
            on_response(historical_reader.error());
            return;
          }

          // Create a TransactionExecutor for this simulation, using the historical reader.
          TransactionExecutor transaction_executor{chain_parameters, *historical_reader};

          // And execute the transaction.
          std::vector<std::uint8_t> returned_data;
          TransactionExecutor::ExecutionParameters execution_parameters;
          execution_parameters.should_simulate = true;
          execution_parameters.simulator_state_overrides = simulation_parameters;
          execution_parameters.privileged_execution = true;
          execution_parameters.force_increment_nonce = true;
          execution_parameters.return_data = returned_data;
          TransactionReceipt receipt;
          transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

          // And return with the result.
          if (receipt.status == TransactionStatus::SUCCESS) {
            on_response(json::HexEncodedBytes::FromSpan(returned_data));
            return;
          } else {
            on_response(GetExecutionRPCError(receipt.status, returned_data));
            return;
          }
        });
  } else {
    // This call is requesting a simulation on the latest state. Run the transaction directly on the
    // execution core, as it will execute faster than via the historical state.
    shared_resources.RunOnExecutionCore(
        request_details,
        [transaction = std::move(transaction),
         simulation_parameters = std::move(*simulation_parameters)](
            const auto&, TransactionExecutor& transaction_executor) -> RPCResult<Response> {
          std::vector<std::uint8_t> returned_data;
          TransactionExecutor::ExecutionParameters execution_parameters;
          execution_parameters.should_simulate = true;
          execution_parameters.simulator_state_overrides = simulation_parameters;
          execution_parameters.privileged_execution = true;
          execution_parameters.force_increment_nonce = true;
          execution_parameters.return_data = returned_data;
          TransactionReceipt receipt;
          transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

          // And return with the result.
          SOMETIMES(receipt.status == TransactionStatus::SUCCESS,
                    "eth_call - transaction succeeded");
          if (receipt.status == TransactionStatus::SUCCESS) {
            return json::HexEncodedBytes::FromSpan(returned_data);
          } else {
            return GetExecutionRPCError(receipt.status, returned_data);
          }
        },
        std::move(on_response));
  }
}

APIEstimateGasRPCHandler::APIEstimateGasRPCHandler(const ChainParameters& chain_parameters,
                                                   APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIEstimateGasRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                             std::function<void(RPCResult<Response>)> on_response) {
  // Get the transaction request.
  const auto& transaction_request = std::get<0>(request.items);

  // Validate the transaction gas.
  if (transaction_request.gas.value_or(0) >
      chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit) {
    return on_response(RPCError("rpc execution gas limit exceeded"));
  }

  // Get the state overrides and convert them to simulation parameters.
  const auto& state_overrides = std::get<2>(request.items);
  const auto simulation_parameters = OverrideSetToSimulationParameters(state_overrides);

  // Check if there were any errors.
  if (!simulation_parameters) {
    return on_response(simulation_parameters.error());
  }

  // Create the transaction.
  TransactionOwned transaction = transaction_request.GetTransactionForEstimateGas(chain_parameters);

  // Run the transaction on the execution core. We always estimate the gas on the latest state, as
  // we cannot simulate the historical Ice database layout for accurate storage gas fees.
  shared_resources.RunOnExecutionCore(
      request_details,
      [this, transaction = std::move(transaction),
       simulation_parameters = std::move(*simulation_parameters)](
          const WorldState& world_state,
          TransactionExecutor& transaction_executor) mutable -> RPCResult<Response> {
        // Estimate the correct gas for this transaction.
        RPCResult<std::uint64_t> gas_estimate = EstimateGas(
            chain_parameters, world_state.chain_state.CurrentVersionedParameters(), transaction,
            [&](std::size_t gas_limit_to_try) -> RPCResult<std::uint64_t> {
              // Set the gas limit.
              transaction.execution_gas_limit = gas_limit_to_try;

              // Then run the transaction with this gas limit.
              std::vector<std::uint8_t> returned_data;
              TransactionExecutor::ExecutionParameters execution_parameters;
              execution_parameters.should_simulate = true;
              execution_parameters.simulator_state_overrides = simulation_parameters;
              execution_parameters.privileged_execution = true;
              execution_parameters.return_data = returned_data;
              TransactionReceipt receipt;
              transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

              // And return the gas consumed, if successful.
              if (receipt.status == TransactionStatus::SUCCESS) {
                return receipt.execution_gas_consumed;
              } else {
                return GetExecutionRPCError(receipt.status, returned_data);
              }
            });

        if (gas_estimate) {
          // This transaction succeeded.
          return Response(*gas_estimate);
        } else {
          // This transaction failed.
          return gas_estimate.error();
        }
      },
      std::move(on_response));
}

APICreateAccessListRPCHandler::APICreateAccessListRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APICreateAccessListRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  auto& [transaction_request, _] = request.items;

  // Validate the transaction gas.
  if (transaction_request.gas.value_or(0) >
      chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit) {
    return on_response(RPCError("rpc execution gas limit exceeded"));
  }

  // Create the transaction.
  TransactionOwned transaction = transaction_request.GetTransaction(chain_parameters);

  // Run the transaction on the execution core. We always estimate the gas (which is included in
  // this RPC response) on the latest state, as we cannot simulate the historical Ice database
  // layout for accurate storage gas fees.
  shared_resources.RunOnExecutionCore(
      request_details,
      [this, transaction = std::move(transaction)](
          const auto&, TransactionExecutor& transaction_executor) -> RPCResult<Response> {
        std::vector<std::uint8_t> returned_data;
        TransactionExecutor::ExecutionParameters execution_parameters;
        execution_parameters.should_simulate = true;
        execution_parameters.privileged_execution = true;
        execution_parameters.return_data = returned_data;
        TransactionReceipt receipt;
        transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

        // We don't use access lists, but the access list endpoint also returns the gas estimate, so
        // get this gas estimate and respond with an empty access list.
        if (receipt.status == TransactionStatus::SUCCESS) {
          std::uint64_t gas_estimate = receipt.execution_gas_consumed *
              chain_parameters.local_parameters.api_parameters.api_gas_estimate_multiplier;
          return Response(std::vector<bool>{}, gas_estimate);
        } else {
          return GetExecutionRPCError(receipt.status, returned_data);
        }
      },
      std::move(on_response));
}

APISubmitEthereumTransactionRPCHandler::APISubmitEthereumTransactionRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APISubmitEthereumTransactionRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the encoded transaction data.
  auto& [rlp_encoded_transaction_bundle] = request.items;

  if (TransactionBundleDecoder::GetTransactionBundleType(rlp_encoded_transaction_bundle) ==
      TransactionBundleType::TRANSACTION_BATCH) {
    spdlog::debug(
        "Received a batched transaction bundle on eth_sendRawTransaction, which is currently not "
        "supported.");

    on_response(RPCError{"Invalid transaction"});
    return;
  }
  // Calculate the transaction ID for this transaction, which is our analogy to Ethereum's
  // transaction hash.
  TransactionId transaction_id =
      TransactionBundleDecoder::GetSingleTransactionId(rlp_encoded_transaction_bundle);

  // And add the transaction to the mempool.
  shared_resources.AddNonBatchedTransactionToMempool(
      std::move(rlp_encoded_transaction_bundle.data),
      [transaction_id, on_response = std::move(on_response)](
          mempool::ProposerThread, mempool::MempoolResult<void> submission_result) {
        SOMETIMES(submission_result, "eth_sendRawTransaction - submission result has value");

        if (submission_result) {
          // The transaction was successfully added to the mempool. Respond with the transaction ID.
          on_response(Response{transaction_id});
        } else {
          // The transaction failed to be added to the mempool. Return the error.
          on_response(GetMempoolSubmissionError(submission_result.error()));
        }
      });
}

APIGetTransactionByHashRPCHandler::APIGetTransactionByHashRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetTransactionByHashRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Pull out the transaction ID.
  TransactionId transaction_id = std::get<0>(request.items);

  // Lookup the historical transaction data in the history reader.
  LedgerBlock block;
  history::HistoricalTransactionBundle transaction_bundle;
  TransactionView transaction;
  history::HistoricalTransactionReceipt transaction_receipt;
  if (!shared_resources.GetHistoryReader().LoadTransaction(
          transaction_id, block, transaction_bundle, transaction, transaction_receipt)) {
    // The transaction does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // The transaction exists. Collect the transaction data.
  APIEthTransaction eth_transaction = APIEthTransaction::FromHistoricalTransaction(
      chain_parameters, transaction_id, block, transaction_bundle, transaction,
      transaction_receipt);
  on_response(Response(std::move(eth_transaction)));
}

APIGetTransactionByBlockHashAndIndexRPCHandler::APIGetTransactionByBlockHashAndIndexRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetTransactionByBlockHashAndIndexRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_hash, transaction_index] = request;

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(block_hash);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // Then load the transaction index in this block, collecting the response for transaction
  // `transaction_index`.
  std::size_t num_transactions_processed = 0;
  Optional<APIEthTransaction> eth_transaction;
  ledger_block->ForEachTransaction(
      chain_parameters,
      [&](const history::HistoricalTransactionBundle& bundle, const TransactionId& transaction_id,
          const TransactionView& transaction,
          const history::HistoricalTransactionReceipt& transaction_receipt) {
        if (num_transactions_processed == transaction_index.value) {
          // This is the transaction.
          eth_transaction = APIEthTransaction::FromHistoricalTransaction(
              chain_parameters, transaction_id, ledger_block->ledger_block, bundle, transaction,
              transaction_receipt);
        }
        num_transactions_processed++;
      });

  // And respond to the RPC.
  if (eth_transaction) {
    on_response(Response(std::move(*eth_transaction)));
  } else {
    on_response(Response(std::nullopt));
  }
}

APIGetTransactionByBlockNumberAndIndexRPCHandler::APIGetTransactionByBlockNumberAndIndexRPCHandler(
    APISharedResources& shared_resources,
    APIGetTransactionByBlockHashAndIndexRPCHandler& get_transaction_handler)
: shared_resources{shared_resources}, get_transaction_handler{get_transaction_handler} {}

void APIGetTransactionByBlockNumberAndIndexRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_label, transaction_index] = request;

  // And find the block number to lookup.
  LedgerBlockNumber block_number =
      block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // Then lookup the block hash at this block number.
  Result<Hash> block_hash =
      shared_resources.GetHistoryReader().LoadBlockHashFromNumber(block_number);
  if (!block_hash) {
    // This block does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // Then respond using the eth_getTransactionByBlockHashAndIndex handler.
  get_transaction_handler.HandleRequest(request_details, {*block_hash, transaction_index},
                                        std::move(on_response));
}

APIGetTransactionReceiptRPCHandler::APIGetTransactionReceiptRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetTransactionReceiptRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Pull out the transaction ID.
  TransactionId transaction_id = std::get<0>(request.items);

  // Lookup the historical transaction data in the history reader.
  LedgerBlock block;
  history::HistoricalTransactionBundle transaction_bundle;
  TransactionView transaction;
  history::HistoricalTransactionReceipt transaction_receipt;
  if (!shared_resources.GetHistoryReader().LoadTransaction(
          transaction_id, block, transaction_bundle, transaction, transaction_receipt)) {
    // The transaction does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // The transaction exists. Collect the transaction receipt data.
  APIEthTransactionReceipt eth_transaction_receipt =
      APIEthTransactionReceipt::FromHistoricalTransaction(chain_parameters, transaction_id, block,
                                                          transaction_bundle, transaction,
                                                          transaction_receipt);
  on_response(Response(std::move(eth_transaction_receipt)));
}

APIGetBlockReceiptsRPCHandler::APIGetBlockReceiptsRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetBlockReceiptsRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_label_or_hash] = request.items;

  // Lookup the block.
  Result<history::HistoricalLedgerBlock> ledger_block = ResultError{};
  if (block_label_or_hash.block_hash) {
    ledger_block = shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(
        *block_label_or_hash.block_hash);
  } else if (block_label_or_hash.block_label) {
    // Get the block number.
    LedgerBlockNumber block_number =
        block_label_or_hash.block_label->ResolveBlockNumber(shared_resources.GetHistoryReader());

    // Then lookup the block.
    ledger_block = shared_resources.GetHistoryReader().LoadLedgerBlockFromNumber(block_number);
  }

  if (!ledger_block) {
    // The block does not exist.
    on_response(RPCError::ShouldProxy("unknown block"));
    return;
  }

  // Then collect the receipts from all transactions in the block.
  std::vector<APIEthTransactionReceipt> all_receipts;
  ledger_block->ForEachTransaction(
      chain_parameters,
      [&](const history::HistoricalTransactionBundle& bundle, const TransactionId& transaction_id,
          const TransactionView& transaction,
          const history::HistoricalTransactionReceipt& transaction_receipt) {
        all_receipts.emplace_back(APIEthTransactionReceipt::FromHistoricalTransaction(
            chain_parameters, transaction_id, ledger_block->ledger_block, bundle, transaction,
            transaction_receipt));
      });

  return on_response(Response(std::move(all_receipts)));
}

APIGetBalanceRPCHandler::APIGetBalanceRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetBalanceRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                            std::function<void(RPCResult<Response>)> on_response) {
  // Pull out the parameters.
  const auto& [address, block_label] = request.items;

  // Lookup the account data.
  shared_resources.LookupAccountState(
      request_details, address, block_label,
      [on_response =
           std::move(on_response)](RPCResult<Optional<ExecutionAccountState>> account_state) {
        if (!account_state) {
          // Forward the error.
          on_response(account_state.error());
          return;
        }

        if (*account_state) {
          // The account exists. Return the balance.
          on_response(Response(account_state.value()->GetBalance()));
        } else {
          // The account does not exist. Respond with a zero balance.
          on_response(Response(0));
        }
      });
}

APIGetLogsRPCHandler::APIGetLogsRPCHandler(const ChainParameters& chain_parameters,
                                           APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetLogsRPCHandler::HandleRequest(RequestDetails, Request request,
                                         std::function<void(RPCResult<Response>)> on_response) {
  // Pull out the options.
  const Options& options = std::get<0>(request.items);

  // And create the log filter.
  history::LogFilter log_filter;
  if (options.address) {
    log_filter.addresses = options.address->list;
  }
  if (options.topics) {
    for (const auto& selector : *options.topics) {
      auto& selector_set = log_filter.topic_selectors.emplace_back();
      if (selector) {
        selector_set = selector->list;
      }
    }
  }

  // Get the block range.
  LedgerBlockNumber from_block_number =
      options.fromBlock.value_or(BlockLabel{})
          .ResolveBlockNumber(shared_resources.GetHistoryReader());
  LedgerBlockNumber to_block_number = options.toBlock.value_or(BlockLabel{})
                                          .ResolveBlockNumber(shared_resources.GetHistoryReader());

  if (options.blockHash) {
    // The request has given a block hash which they would like the logs for. Lookup this block to
    // find the block range to search.
    Result<history::HistoricalLedgerBlock> ledger_block =
        shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(*options.blockHash);
    if (!ledger_block) {
      // This block does not exist.
      return on_response(RPCError::ShouldProxy("block not found"));
    }

    // Use this block number as the block range to search.
    from_block_number = ledger_block->ledger_block.consensus_block.block_number;
    to_block_number = ledger_block->ledger_block.consensus_block.block_number;
  }

  // Verify that the range is within the limit.
  if (to_block_number > from_block_number +
          chain_parameters.local_parameters.api_parameters.maximum_logs_block_range) {
    on_response(RPCError{
        fmt::format("block range exceeds {}",
                    chain_parameters.local_parameters.api_parameters.maximum_logs_block_range)});
    return;
  }

  // Then collect all logs from these blocks.
  std::vector<APIEthTransactionReceiptLog> all_logs;
  Result<void> result = shared_resources.GetHistoryReader().ForEachLogInBlockRange(
      from_block_number, to_block_number, log_filter,
      [&](const history::HistoricalLedgerBlock& block, const history::HistoricalTransactionBundle&,
          const TransactionId& transaction_id, const TransactionView&,
          const history::HistoricalTransactionReceipt& transaction_receipt, std::size_t log_index) {
        const TransactionLog& log = transaction_receipt.transaction_receipt.logs[log_index];
        APIEthTransactionReceiptLog& eth_log = all_logs.emplace_back();
        eth_log.address = log.address;
        eth_log.topics.assign(log.topics.begin(), log.topics.end());
        eth_log.data = json::HexEncodedBytes::FromSpan(log.data.span());
        eth_log.blockNumber = block.ledger_block.consensus_block.block_number;
        eth_log.transactionHash = transaction_id;
        eth_log.transactionIndex = transaction_receipt.paid_transaction_index_in_block;
        eth_log.blockHash = block.ledger_block.ledger_block_hash;
        eth_log.logIndex = transaction_receipt.first_log_index_in_block + log_index;
      });
  if (!result) {
    // Some local blocks are missing.
    return on_response(RPCError::ShouldProxy("missing block data"));
  }

  // Respond with these logs.
  on_response(std::move(all_logs));
}

APIGetCodeRPCHandler::APIGetCodeRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetCodeRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                         std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [address, block_label] = request.items;

  // Lookup the account data.
  shared_resources.LookupAccountState(
      request_details, address, block_label,
      [this, on_response = std::move(on_response)](
          RPCResult<Optional<ExecutionAccountState>> account_state) {
        if (!account_state) {
          // Forward the error.
          on_response(account_state.error());
          return;
        }

        if (*account_state && account_state.value()->IsContract()) {
          // The account exists and is a contract. Create a thread-safe cabinet reader to read the
          // cabinet.
          auto cabinet_reader =
              shared_resources.GetSharedWorldState().CreateCabinetThreadSafeReader();
          auto contract_handle =
              cabinet_reader->GetContractHandle(account_state.value()->contract_key);
          on_response(json::HexEncodedBytes::FromSpan(*contract_handle));
        } else {
          // The account does not exist. Respond with no code.
          on_response(json::HexEncodedBytes::FromSpan(ByteSpanConst()));
        }
      });
}

APIGetStorageRPCHandler::APIGetStorageRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetStorageRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                            std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [address, key, block_label] = request;

  if (block_label.block_number) {
    // This is a request for a storage slot at a specific block number. Run the request using a
    // historical reader setup for this block number.
    shared_resources.RunOnHistoricalState(
        *block_label.block_number,
        [on_response = std::move(on_response), address,
         key](RPCResult<WorldStateHistoricalReader&> historical_reader) {
          if (!historical_reader) {
            on_response(historical_reader.error());
            return;
          }

          // Then load the account.
          Result<Optional<ExecutionAccountState>> account_state =
              historical_reader->account_state.GetValue(address);
          if (!account_state) {
            on_response(RPCError::ShouldProxy("could not load historical state"));
            return;
          }
          if (!*account_state) {
            // The account does not exist. Respond with empty data.
            on_response(Response(json::HexEncodedBytes::FromSpan(ByteSpanConst())));
            return;
          }

          // Create a world state modifier used to read storage slots from the historical reader.
          WorldStateModifier world_state_modifier{*historical_reader};

          // Then lookup the integer key.
          Optional<uint256> result = ContractStorage::LookupIntegerKey(
              key, account_state.value()->account_id, world_state_modifier);

          if (result) {
            // Respond with the big endian storage value, as a hex value.
            *result = SwapEndian(*result);
            ByteSpanConst result_data(reinterpret_cast<const std::uint8_t*>(&*result),
                                      sizeof(uint256));
            on_response(Response(json::HexEncodedBytes::FromSpan(result_data)));
          } else {
            // Respond with empty data.
            on_response(Response(json::HexEncodedBytes::FromSpan(ByteSpanConst())));
          }
        });
  } else {
    // This is a request for the live state. Lookup the storage slot on the execution core.
    shared_resources.RunOnExecutionCore(
        request_details,
        [address, key](const WorldState& world_state, const auto&) -> RPCResult<Response> {
          // Lookup the account.
          Optional<ExecutionAccountState> account =
              world_state.account_state.GetWithoutModifyingDatabase(address);
          if (!account) {
            // The account does not exist. Respond with empty data.
            return Response(json::HexEncodedBytes::FromSpan(ByteSpanConst()));
          }

          // Lookup the integer key, without modifying the cache.
          Optional<uint256> result =
              ContractStorage::LookupIntegerKey(key, account->account_id, world_state);

          if (result) {
            // Respond with the big endian storage value, as a hex value.
            *result = SwapEndian(*result);
            ByteSpanConst result_data(reinterpret_cast<const std::uint8_t*>(&*result),
                                      sizeof(uint256));
            return Response(json::HexEncodedBytes::FromSpan(result_data));
          } else {
            // Respond with empty data.
            return Response(json::HexEncodedBytes::FromSpan(ByteSpanConst()));
          }
        },
        std::move(on_response));
  }
}

APIFeeHistoryRPCHandler::APIFeeHistoryRPCHandler(const ChainParameters& chain_parameters,
                                                 APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIFeeHistoryRPCHandler::HandleRequest(RequestDetails, Request request,
                                            std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [request_block_count, newest_block, reward_percentiles] = request;

  // Validate the block count.
  if (request_block_count.value < 1 ||
      request_block_count.value >
          chain_parameters.local_parameters.api_parameters.maximum_fee_history_block_range) {
    on_response(RPCError(fmt::format(
        "block count must be between 1 and {}",
        chain_parameters.local_parameters.api_parameters.maximum_fee_history_block_range)));
    return;
  }

  // And find the block number to lookup.
  LedgerBlockNumber newest_block_number =
      newest_block.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // Work out the range of blocks we'll return in the response.
  LedgerBlockNumber oldest_block_number{};
  std::uint64_t block_count{};
  if (newest_block_number < request_block_count) {
    // We can't include all request blocks in the response, so we truncate it to starting at the
    // first block.
    oldest_block_number = 1;
    block_count = newest_block_number;
  } else {
    // We can include all the requested blocks in the response. We add 1 here because oldest and
    // newest are included in the range (and the block_count).
    oldest_block_number = newest_block_number - request_block_count + 1;
    block_count = request_block_count;
  }

  if (block_count == 0) {
    on_response(RPCError("no block numbers in range available"));
    return;
  }

  // Load the blocks in this range.
  std::vector<history::HistoricalLedgerBlock> ledger_blocks;
  Result<void> result = shared_resources.GetHistoryReader().ForEachBlockInRange(
      oldest_block_number, newest_block_number + 1,
      [&](const history::HistoricalLedgerBlock& block) { ledger_blocks.emplace_back(block); });
  if (!result) {
    on_response(RPCError::ShouldProxy("missing block data"));
    return;
  }

  // And calculate the response.
  on_response(
      Response(APIEthFeeHistory::FromBlocks(chain_parameters, ledger_blocks, reward_percentiles)));
}

APIGasPriceRPCHandler::APIGasPriceRPCHandler(APISharedResources& shared_resources_)
: shared_resources{shared_resources_} {}

void APIGasPriceRPCHandler::HandleRequest(RequestDetails request_details, Request,
                                          std::function<void(RPCResult<Response>)> on_response) {
  // Return the current execution gas price based on the most recent finalized block.
  shared_resources.RunOnExecutionCore(
      request_details,
      [](const WorldState& world_state, const auto&) -> RPCResult<Response> {
        return Response(world_state.chain_state.GetGasPriceOracle().ExecutionGasPrice());
      },
      std::move(on_response));
}

void APIMaxPriorityFeePerGasRPCHandler::HandleRequest(
    RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response) {
  // We currently do not use tips for our gas market, so respond with zero.
  on_response(Response(0));
}

APIGetHeaderByHashRPCHandler::APIGetHeaderByHashRPCHandler(const ChainParameters& chain_parameters,
                                                           APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetHeaderByHashRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_hash] = request.items;

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(block_hash);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // Load the ETH block header.
  APIEthBlockData eth_block_data = APIEthBlockData::FromLedgerBlock(
      chain_parameters, *ledger_block, APIEthBlockData::TransactionLoadingMode::kNone);
  on_response(Response(eth_block_data));
}

APIGetHeaderByNumberRPCHandler::APIGetHeaderByNumberRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetHeaderByNumberRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_label] = request.items;

  // And find the block number to lookup.
  LedgerBlockNumber block_number =
      block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromNumber(block_number);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // Load the ETH block header.
  APIEthBlockData eth_block_data = APIEthBlockData::FromLedgerBlock(
      chain_parameters, *ledger_block, APIEthBlockData::TransactionLoadingMode::kNone);
  on_response(Response(eth_block_data));
}

APIGetBlockByHashRPCHandler::APIGetBlockByHashRPCHandler(const ChainParameters& chain_parameters,
                                                         APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetBlockByHashRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_hash, full_transaction_objects] = request.items;

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(block_hash);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // Load the ETH block.
  APIEthBlockData eth_block_data = APIEthBlockData::FromLedgerBlock(
      chain_parameters, *ledger_block,
      full_transaction_objects ? APIEthBlockData::TransactionLoadingMode::kFullTransactions
                               : APIEthBlockData::TransactionLoadingMode::kTransactionIds);
  on_response(Response{std::move(eth_block_data)});
}

APIGetBlockByNumberRPCHandler::APIGetBlockByNumberRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetBlockByNumberRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_label, full_transaction_objects] = request.items;

  // And find the block number to lookup.
  LedgerBlockNumber block_number =
      block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromNumber(block_number);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(std::nullopt));
    return;
  }

  // Load the ETH block.
  APIEthBlockData eth_block_data = APIEthBlockData::FromLedgerBlock(
      chain_parameters, *ledger_block,
      full_transaction_objects ? APIEthBlockData::TransactionLoadingMode::kFullTransactions
                               : APIEthBlockData::TransactionLoadingMode::kTransactionIds);
  on_response(Response{std::move(eth_block_data)});
}

APIGetBlockTransactionCountByHashRPCHandler::APIGetBlockTransactionCountByHashRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetBlockTransactionCountByHashRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_hash] = request.items;

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromHash(block_hash);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(0));
    return;
  }

  // Count the transactions.
  std::uint64_t num_transactions = 0;
  ledger_block->ForEachTransaction(
      chain_parameters,
      [&](const auto&, const auto&, const auto&, const auto&) { num_transactions++; });

  // And respond with the transaction count.
  on_response(Response(num_transactions));
}

APIGetBlockTransactionCountByNumberRPCHandler::APIGetBlockTransactionCountByNumberRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetBlockTransactionCountByNumberRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [block_label] = request.items;

  // Get the block number to lookup.
  LedgerBlockNumber block_number =
      block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // Lookup this block.
  Result<history::HistoricalLedgerBlock> ledger_block =
      shared_resources.GetHistoryReader().LoadLedgerBlockFromNumber(block_number);
  if (!ledger_block) {
    // This block does not exist.
    on_response(Response(0));
    return;
  }

  // Count the transactions.
  std::uint64_t num_transactions = 0;
  ledger_block->ForEachTransaction(
      chain_parameters,
      [&](const auto&, const auto&, const auto&, const auto&) { num_transactions++; });

  // And respond with the transaction count.
  on_response(Response(num_transactions));
}

APIBlockNumberRPCHandler::APIBlockNumberRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIBlockNumberRPCHandler::HandleRequest(RequestDetails, Request,
                                             std::function<void(RPCResult<Response>)> on_response) {
  on_response(Response(shared_resources.GetHistoryReader().GetLatestBlockNumber()));
}

APITransactionCountRPCHandler::APITransactionCountRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APITransactionCountRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [address, block_label] = request.items;

  // Lookup the account data.
  shared_resources.LookupAccountState(
      request_details, address, block_label,
      [on_response =
           std::move(on_response)](RPCResult<Optional<ExecutionAccountState>> account_state) {
        if (!account_state) {
          // Forward the error.
          on_response(account_state.error());
          return;
        }

        if (*account_state) {
          // The account exists, return the nonce.
          on_response(Response(account_state.value()->account_transaction_nonce));
        } else {
          // The account does not exist, so it has sent no transactions.
          on_response(Response(0));
        }
      });
}

APISubscribeRPCHandler::APISubscribeRPCHandler(const ChainParameters& chain_parameters,
                                               APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APISubscribeRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                           std::function<void(RPCResult<Response>)> on_response,
                                           std::function<void(Event)> on_event) {
  const auto& [subscription_event, parameters_json] = request.items;

  if (subscription_event == "somnia_finishedTransactions") {
    // We are subscribing to all finished transactions. Parse the parameters.
    APIFinishedTransactionsSubscriptionHandler::Parameters parameters;
    if (!TryParseParameters(request, parameters)) {
      // Parsing the parameters failed.
      on_response(RPCError("invalid_subscription_parameters"));
      return;
    }

    // Create the subscription.
    SubscriptionId subscription_id = finished_transactions_handler.CreateSubscription(
        request_details.connection_id, parameters,
        [on_event = std::move(on_event)](SubscriptionId subscription_id, auto event_payload) {
          // Build the event.
          Event event;
          SerialiseEvent<APIFinishedTransactionsSubscriptionHandler::Event>(
              subscription_id, std::move(event_payload), event);

          // And call the on_event callback.
          on_event(event);
        });

    // And respond with this new subscription.
    on_response(Response{subscription_id});
    return;
  }

  if (subscription_event == "newHeads") {
    // We are subscribing to all finished blocks. Create the subscription.
    SubscriptionId subscription_id = new_heads_handler.CreateSubscription(
        request_details.connection_id,
        [on_event = std::move(on_event)](SubscriptionId subscription_id, auto event_payload) {
          // Build the event.
          Event event;
          SerialiseEvent(subscription_id, std::move(event_payload), event);

          // And call the on_event callback.
          on_event(event);
        });

    // And respond with this new subscription.
    on_response(Response{subscription_id});
    return;
  }

  if (subscription_event == "logs") {
    // We are subscribing to logs. Parse the parameters.
    APILogsSubscriptionHandler::Parameters parameters;
    if (!TryParseParameters(request, parameters)) {
      // Parsing the parameters failed.
      on_response(RPCError("invalid_subscription_parameters"));
      return;
    }

    // And create the subscription.
    SubscriptionId subscription_id = logs_handler.CreateSubscription(
        request_details.connection_id, std::move(parameters),
        [on_event = std::move(on_event)](SubscriptionId subscription_id, auto event_payload) {
          // Build the event.
          Event event;
          SerialiseEvent(subscription_id, std::move(event_payload), event);

          // And call the on_event callback.
          on_event(event);
        });

    // And respond with this new subscription.
    on_response(Response{subscription_id});
    return;
  }

  if (subscription_event == "somnia_finishedBlocks") {
    // We are subscribing to all finished blocks. Create the subscription.
    SubscriptionId subscription_id = finished_block_handler.CreateSubscription(
        request_details.connection_id,
        [on_event = std::move(on_event)](SubscriptionId subscription_id, auto event_payload) {
          // Build the event.
          Event event;
          SerialiseEvent(subscription_id, std::move(event_payload), event);

          // And call the on_event callback.
          on_event(event);
        });

    // And respond with this new subscription.
    on_response(Response{subscription_id});
    return;
  }

  spdlog::warn("Unknown subscription event {}", subscription_event);
  on_response(RPCError("unknown_subscription_event"));
}

template <typename Parameters>
bool APISubscribeRPCHandler::TryParseParameters(const Request& request, Parameters& parameters) {
  return json::TryDeserialiseJSON(std::get<1>(request.items).string, parameters);
}

template <typename EventType>
void APISubscribeRPCHandler::SerialiseEvent(SubscriptionId subscription_id, EventType event_payload,
                                            Event& event) {
  // Serialise the event.
  static thread_local std::string serialised_event;
  json::SerialiseJSON(event_payload, serialised_event);

  // Build the event.
  event.subscription = subscription_id;
  event.result = serialised_event;
}

APIUnsubscribeRPCHandler::APIUnsubscribeRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIUnsubscribeRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                             std::function<void(RPCResult<Response>)> on_response) {
  const auto& [subscription_id] = request.items;
  // Remove the subscription.
  bool was_removed = shared_resources.Modify([&](APISharedResources::State& state) {
    return state.subscriber.RemoveSubscription(subscription_id, request_details.connection_id);
  });
  on_response(was_removed);
}

APINewFilterRPCHandler::APINewFilterRPCHandler(const ChainParameters& chain_parameters,
                                               APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APINewFilterRPCHandler::HandleRequest(RequestDetails request_details, Request request,
                                           std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  Parameters& parameters = std::get<0>(request.items);

  // Find the block range which this filter is for.
  BlockLabel from_block_label = parameters.fromBlock.value_or(BlockLabel::LatestBlockLabel());
  BlockLabel to_block_label = parameters.toBlock.value_or(BlockLabel::LatestBlockLabel());

  // We start from the resolved block.
  LedgerBlockNumber from_block =
      from_block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());

  // But if the to block is latest (or not a block number), we want to include all future blocks.
  LedgerBlockNumber to_block =
      to_block_label.block_number.value_or(std::numeric_limits<LedgerBlockNumber>::max());

  // Then create a filter for new logs that match the given addresses.
  APIFilterManager::LogFilterParameters filter_parameters;
  filter_parameters.minimum_block_number = from_block;
  filter_parameters.maximum_block_number = to_block;

  // And setup the log filter.
  if (parameters.address) {
    filter_parameters.log_filter.addresses = parameters.address->list;
  }
  if (parameters.topics) {
    for (const auto& selector : *parameters.topics) {
      auto& selector_set = filter_parameters.log_filter.topic_selectors.emplace_back();
      if (selector) {
        selector_set = selector->list;
      }
    }
  }

  shared_resources.Modify([&](APISharedResources::State& state) {
    // This filter is guaranteed to receive logs above for blocks above this block number. If this
    // is empty, no block has finished yet.
    Optional<LedgerBlockNumber> last_finished_block_number;
    auto result = state.filter_manager.TryAddLogFilter(
        request_details.connection_id, filter_parameters, last_finished_block_number);

    if (!result) {
      on_response(RPCError{"too many active filters currently running"});
      return;
    }

    FilterId& filter_id = result.value();

    // Lookup the actual filter object.
    Optional<APIFilterManager::Filter&> filter = state.filter_manager.GetFilter(filter_id);
    // This must exist as we just made it.
    RELEASE_ASSERT(filter);

    if (!last_finished_block_number) {
      // The chain has not finished any blocks, meaning there is no existing data to sync to the
      // newly created filter.
      on_response(Response(filter_id));
      return;
    }

    // And add all existing logs between the configured blocks to the filter, up to
    // last_finished_block_number. This is because the subscription itself won't add these logs.
    LedgerBlockNumber to_block_number = std::min(to_block, *last_finished_block_number);

    // Verify that the range is within the limit, deleting the filter and returning with an error if
    // not.
    if (to_block_number >
        from_block + chain_parameters.local_parameters.api_parameters.maximum_logs_block_range) {
      state.filter_manager.RemoveFilter(filter_id);
      on_response(RPCError{
          fmt::format("executed block range in the filter query exceeds {}",
                      chain_parameters.local_parameters.api_parameters.maximum_logs_block_range)});
      return;
    }

    // Then collect all logs from these blocks.
    std::vector<APIEthTransactionReceiptLog> all_logs;
    Result<void> log_result = shared_resources.GetHistoryReader().ForEachLogInBlockRange(
        from_block, to_block_number, filter_parameters.log_filter,
        [&](const history::HistoricalLedgerBlock& block,
            const history::HistoricalTransactionBundle& bundle, const TransactionId& transaction_id,
            const TransactionView& transaction,
            const history::HistoricalTransactionReceipt& transaction_receipt,
            std::size_t log_index) {
          // This log matches the filter. Add it as a pending log.
          APIFilterManager::FilterLog filter_log;
          filter_log.block_hash = block.ledger_block.ledger_block_hash;
          filter_log.block_number = block.ledger_block.consensus_block.block_number;
          filter_log.log.log = transaction_receipt.transaction_receipt.logs[log_index];
          filter_log.log.log_index_in_block =
              transaction_receipt.first_log_index_in_block + log_index;
          filter_log.log.transaction_id = transaction_id;
          filter_log.log.transaction_index_in_block =
              transaction_receipt.paid_transaction_index_in_block;
          filter->pending_logs->emplace_back(std::move(filter_log));
        });
    if (!log_result) {
      return on_response(RPCError("missing block data"));
    }

    // And then respond with the filter ID.
    on_response(Response(filter_id));
  });
}

APINewBlockFilterRPCHandler::APINewBlockFilterRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APINewBlockFilterRPCHandler::HandleRequest(
    RequestDetails request_details, Request, std::function<void(RPCResult<Response>)> on_response) {
  // Add a filter to new blocks.
  auto result = shared_resources.Modify([&](APISharedResources::State& state) {
    return state.filter_manager.TryAddBlockFilter(request_details.connection_id);
  });

  if (!result) {
    on_response(RPCError{"too many active filters currently running"});
    return;
  }

  FilterId& filter_id = result.value();

  // And respond with the filter ID.
  on_response(Response(filter_id));
}

APINewPendingTransactionRPCHandler::APINewPendingTransactionRPCHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APINewPendingTransactionRPCHandler::HandleRequest(
    RequestDetails request_details, Request, std::function<void(RPCResult<Response>)> on_response) {
  // Add a filter to new transactions.
  auto result = shared_resources.Modify([&](APISharedResources::State& state) {
    return state.filter_manager.TryAddNewTransactionFilter(request_details.connection_id);
  });

  if (!result) {
    on_response(RPCError{"too many active filters currently running"});
    return;
  }

  FilterId& filter_id = result.value();

  // And respond with the filter ID.
  on_response(Response(filter_id));
}

APIUninstallFilterRPCHandler::APIUninstallFilterRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIUninstallFilterRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
  bool removed = shared_resources.Modify([&](APISharedResources::State& state) {
    return state.filter_manager.RemoveFilter(std::get<0>(request.items),
                                             request_details.connection_id);
  });
  on_response(Response(removed));
}

APIGetFilterChangesRPCHandler::APIGetFilterChangesRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetFilterChangesRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  shared_resources.Modify([&](APISharedResources::State& state) {
    // Lookup the filter.
    Optional<APIFilterManager::Filter&> filter =
        state.filter_manager.GetFilter(std::get<0>(request.items));
    if (!filter) {
      // This filter does not exist.
      on_response(Response(std::string("[]")));
      return;
    }

    // This filter exists and is about to be flushed. Renew its expiry time as it is about to be
    // used.
    filter->ResetExpirtyTimer();

    if (filter->pending_ledger_block_hashes) {
      // This was a block filter. Serialise the pending block hashes.
      std::string encoded_response;
      json::SerialiseJSON(*filter->pending_ledger_block_hashes, encoded_response);

      // Then clear the filter.
      filter->pending_ledger_block_hashes->clear();

      // And respond.
      on_response(Response(std::move(encoded_response)));
      return;
    }

    if (filter->pending_transaction_ids) {
      // This was a transaction filter. Serialise the pending transaction hashes.
      std::string encoded_response;
      json::SerialiseJSON(*filter->pending_transaction_ids, encoded_response);

      // Then clear the filter.
      filter->pending_transaction_ids->clear();

      // And respond.
      on_response(Response(std::move(encoded_response)));
      return;
    }

    if (filter->pending_logs) {
      // This was a logs filter. Collect the pending logs.
      std::vector<APIEthTransactionReceiptLog> all_logs;
      for (const auto& log : *filter->pending_logs) {
        APIEthTransactionReceiptLog& log_event = all_logs.emplace_back();
        log_event.address = log.log.log.address;
        log_event.topics.assign(log.log.log.topics.begin(), log.log.log.topics.end());
        log_event.data = json::HexEncodedBytes::FromSpan(log.log.log.data);
        log_event.blockNumber = log.block_number;
        log_event.transactionHash = log.log.transaction_id;
        log_event.transactionIndex = log.log.transaction_index_in_block;
        log_event.blockHash = log.block_hash;
        log_event.logIndex = log.log.log_index_in_block;
      }

      // And encode the response, which uses backing memory from `filter->pending_logs`.
      std::string encoded_response;
      json::SerialiseJSON(all_logs, encoded_response);

      // Then clear the filter.
      filter->pending_logs->clear();

      // And respond.
      on_response(Response(std::move(encoded_response)));
      return;
    }

    // We should never reach here.
    RELEASE_ASSERT(false);
  });
}

APIGetFilterLogsRPCHandler::APIGetFilterLogsRPCHandler(const ChainParameters& chain_parameters,
                                                       APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APIGetFilterLogsRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  shared_resources.Modify([&](APISharedResources::State& state) {
    // Lookup the filter.
    Optional<APIFilterManager::Filter&> filter =
        state.filter_manager.GetFilter(std::get<0>(request.items));
    if (!filter) {
      // This filter does not exist.
      on_response(RPCError("filter does not exist"));
      return;
    }

    if (!filter->log_parameters) {
      // This was not a log filter.
      on_response(RPCError("wrong filter type"));
      return;
    }

    // Get the log parameters.
    const APIFilterManager::LogFilterParameters& log_parameters = *filter->log_parameters;

    // Trim the block range to the latest block.
    LedgerBlockNumber latest_block_number =
        shared_resources.GetHistoryReader().GetLatestBlockNumber();
    LedgerBlockNumber from_block_number =
        std::min(log_parameters.minimum_block_number, latest_block_number);
    LedgerBlockNumber to_block_number =
        std::min(log_parameters.maximum_block_number, latest_block_number);

    // Verify that the range is within the limit.
    if (to_block_number > from_block_number +
            chain_parameters.local_parameters.api_parameters.maximum_logs_block_range) {
      on_response(RPCError{
          fmt::format("block range exceeds {}",
                      chain_parameters.local_parameters.api_parameters.maximum_logs_block_range)});
      return;
    }

    // Then collect all logs from these blocks.
    std::vector<APIEthTransactionReceiptLog> all_logs;
    Result<void> log_result = shared_resources.GetHistoryReader().ForEachLogInBlockRange(
        from_block_number, to_block_number, log_parameters.log_filter,
        [&](const history::HistoricalLedgerBlock& block,
            const history::HistoricalTransactionBundle& bundle, const TransactionId& transaction_id,
            const TransactionView& transaction,
            const history::HistoricalTransactionReceipt& transaction_receipt,
            std::size_t log_index) {
          const TransactionLog& log = transaction_receipt.transaction_receipt.logs[log_index];
          APIEthTransactionReceiptLog& eth_log = all_logs.emplace_back();
          eth_log.address = log.address;
          eth_log.topics.assign(log.topics.begin(), log.topics.end());
          eth_log.data = json::HexEncodedBytes::FromSpan(log.data.span());
          eth_log.blockNumber = block.ledger_block.consensus_block.block_number;
          eth_log.transactionHash = transaction_id;
          eth_log.transactionIndex = transaction_receipt.paid_transaction_index_in_block;
          eth_log.blockHash = block.ledger_block.ledger_block_hash;
          eth_log.logIndex = transaction_receipt.first_log_index_in_block + log_index;
        });
    if (!log_result) {
      return on_response(RPCError{"missing block data"});
    }

    // And respond with these logs.
    on_response(std::move(all_logs));
  });
}

}  // namespace somnia::api