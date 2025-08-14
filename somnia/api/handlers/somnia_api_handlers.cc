#include "somnia/api/handlers/somnia_api_handlers.h"

#include "eth_api_types.h"
#include "somnia/api/handlers/somnia_api_types.h"
#include "somnia/lib/compression.h"
#include "somnia/lib/memory_dump.h"
#include "somnia/storage/storage_database.h"

namespace somnia::api {

APIIsReadyRPCHandler::APIIsReadyRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIIsReadyRPCHandler::HandleRequest(RequestDetails, Request,
                                         std::function<void(RPCResult<Response>)> on_response) {
  on_response(shared_resources.NodeIsReady());
}

APIIsReadyWithErrorCodeHandler::APIIsReadyWithErrorCodeHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIIsReadyWithErrorCodeHandler::HandleRequest(
    RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response) {
  if (shared_resources.NodeIsReady()) {
    on_response(true);
  } else {
    on_response(RPCError{"Is not ready", std::nullopt, kJSONRPCInternalError});
  }
}

APIConnectToPeerRPCHandler::APIConnectToPeerRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIConnectToPeerRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  shared_resources.Modify([&](APISharedResources::State& state) {
    state.host_interface.ConnectToPeer(request.address, request.hostname, request.protocolPort,
                                       request.dataPort);
  });
  on_response(true);
}

APISubmitBatchedTransactionRPCHandler::APISubmitBatchedTransactionRPCHandler(
    const ChainParameters& chain_parameters, APISharedResources& shared_resources)
: chain_parameters{chain_parameters}, shared_resources{shared_resources} {}

void APISubmitBatchedTransactionRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response,
    std::function<void(Event)> on_event) {
  // Create a callback for when this transaction is submitted.
  auto on_submitted = [on_response = std::move(on_response)](
                          mempool::ProposerThread, mempool::MempoolResult<void> submission_result) {
    if (submission_result) {
      // The transaction was successfully added to the mempool.
      on_response(ResultOk{true});
    } else {
      // The transaction failed to be added to the mempool. Return the error.
      on_response(GetMempoolSubmissionError(submission_result.error()));
    }
  };

  // Create a callback for if the mempool has requested a merkle signature for the batch that this
  // transaction ends up in.
  auto request_merkle_signature = [on_event = std::move(on_event)](
                                      mempool::ProposerThread,
                                      mempool::SignMerkleRootRequest sign_merkle_root_request) {
    // Serialise this request and sent it as an event to the client.
    on_event(json::HexEncodedBytes::FromSpan(smash::SerialiseToBuffer(sign_merkle_root_request)));
  };

  // Then add the serialised `BatchedTransactionData` to the mempool.
  shared_resources.AddBatchedTransactionToMempool(std::move(request.data), std::move(on_submitted),
                                                  std::move(request_merkle_signature));
}

APISubmitMerkleBatchSignatureRPCHandler::APISubmitMerkleBatchSignatureRPCHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APISubmitMerkleBatchSignatureRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Deserialise the request into a mempool::SignMerkleRootResponse.
  mempool::SignMerkleRootResponse sign_merkle_root_response;
  if (!smash::DeserialiseFromBuffer(request, sign_merkle_root_response)) {
    on_response(RPCError("invalid serialisation"));
    return;
  }

  // Then submit this to the mempool.
  shared_resources.SubmitMerkleRootToMempool(std::move(sign_merkle_root_response));

  // And response with success.
  on_response(true);
}

void APIByteStringBenchmarkRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Forward the response.
  on_response(Response(json::HexEncodedBytes::FromSpan(request.data)));
}

APICreateTransactionLogRPCHandler::APICreateTransactionLogRPCHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APICreateTransactionLogRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Extract the block parameters from the request tuple
  const auto& [start_block_label, end_block_label] = request.items;

  // Determine the block range based on how many parameters were provided
  LedgerBlockNumber start_block_number = 0;
  LedgerBlockNumber end_block_number = shared_resources.GetHistoryReader().GetLatestBlockNumber();

  if (request.single_item) {
    // Single parameter provided: ["start_block"] -> start_block to latest
    start_block_number = start_block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());
  } else {
    // Check if both block labels are default-constructed (both are "latest")
    // This indicates an empty array was passed: [] -> block 0 to latest
    if (start_block_label.label_type == BlockLabel::LabelType::LATEST &&
        end_block_label.label_type == BlockLabel::LabelType::LATEST) {
      // This could be either empty array [] or ["latest", "latest"]
      start_block_number = 0;
    } else {
      // Two parameters provided: ["start_block", "end_block"]
      start_block_number =
          start_block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());
      end_block_number = end_block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());
    }
  }

  // Validate the block range
  if (start_block_number > end_block_number) {
    on_response(RPCError("Start block must be less than or equal to end block"));
    return;
  }

  if (end_block_number > shared_resources.GetHistoryReader().GetLatestBlockNumber()) {
    on_response(RPCError("End block must be less than or equal to latest block"));
    return;
  }

  // Create a filename that includes the block range.
  std::string temp_filename =
      fmt::format("/tmp/somnia_transaction_log_{}_{}_{}.bin", start_block_number, end_block_number,
                  TimePointToUnixMicros(RealClock::now()));
  spdlog::info("Creating transaction log from block: {} to block: {} on file: {}",
               start_block_number, end_block_number, temp_filename);

  // And create a compressed transaction log.
  ZstdCompression compressor{ZstdCompression::Mode::kStreaming, {}};
  HashedFileWriter writer{temp_filename};

  // We encode compressed "messages" one at a time.
  std::vector<std::uint8_t> compressed_data;
  auto write_message = [&](ByteSpanConst message) {
    // Compress the message.
    compressed_data.clear();
    compressor.Compress(message, compressed_data);

    // Then write the length delimited compressed message.
    writer.AddStaticType<std::uint32_t>(compressed_data.size());
    writer.AddData(compressed_data);
  };

  // Then iterate through the specified range of transaction bundles, adding the consensus block
  // each transaction was executed in, along with the transaction itself.
  Result<void> result = shared_resources.GetHistoryReader().ForEachBlockInRange(
      start_block_number, end_block_number + 1, [&](const history::HistoricalLedgerBlock& block) {
        for (const auto& transaction_bundle : block.transaction_bundles) {
          // Add the serialised consensus block.
          write_message(smash::SerialiseToBuffer(block.ledger_block.consensus_block));

          // Add the encoded transaction bundle.
          write_message(transaction_bundle.GetAssumingValid().encoded_transaction_bundle);
        }
      });

  // Then close the file.
  Hash log_hash = writer.Finalise();

  // See if we could successfully load each block.
  if (!result) {
    return on_response(RPCError{"missing block data"});
  }

  // And move the file to the hash of the log.
  std::string output_filename = fmt::format("/tmp/somnia_transaction_log_{}_{}_{}.bin",
                                            start_block_number, end_block_number, log_hash);
  MoveFile(temp_filename, output_filename);

  spdlog::info("Successfully created transaction log file at {}.", output_filename);

  // And respond with the filename.
  on_response(output_filename);
}

APINodePublicKeys::APINodePublicKeys(crypto::PublicKeys node_public_keys) {
  baked_response = EpochNodePublicKeys::FromPublicKeys(node_public_keys);
}

void APINodePublicKeys::HandleRequest(RequestDetails request_details, Request request,
                                      std::function<void(RPCResult<Response>)> on_response) const {
  on_response(baked_response);
}

void APIDumpMemoryRPCHandler::HandleRequest(RequestDetails, Request,
                                            std::function<void(RPCResult<Response>)> on_response) {
  // Create a temporary file to save the memory dump to.
  std::string filename =
      fmt::format("/tmp/somnia_memory_dump_{}.txt", TimePointToUnixMicros(RealClock::now()));

  // Then make the memory dump.
  DumpMemorySnapshot(filename);

  // And respond with the filename.
  on_response(filename);
}

APIGetSomniaBlockByHashRPCHandler::APIGetSomniaBlockByHashRPCHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetSomniaBlockByHashRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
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

  // Load the Somnia LedgerBlock.
  APISomniaLedgerBlock eth_block_data =
      APISomniaLedgerBlock::FromLedgerBlock(ledger_block->ledger_block);
  on_response(Response{std::move(eth_block_data)});
}

APIGetSomniaBlockByNumberRPCHandler::APIGetSomniaBlockByNumberRPCHandler(
    APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetSomniaBlockByNumberRPCHandler::HandleRequest(
    RequestDetails request_details, Request request,
    std::function<void(RPCResult<Response>)> on_response) {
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

  // Load the Somnia LedgerBlock.
  APISomniaLedgerBlock eth_block_data =
      APISomniaLedgerBlock::FromLedgerBlock(ledger_block->ledger_block);
  on_response(Response{std::move(eth_block_data)});
}

APIGetStatisticsRPCHandler::APIGetStatisticsRPCHandler(APISharedResources& shared_resources)
: shared_resources{shared_resources} {}

void APIGetStatisticsRPCHandler::HandleRequest(
    RequestDetails, Request request, std::function<void(RPCResult<Response>)> on_response) {
  // Unpack the request.
  const auto& [from_block_label, to_block_label] = request;

  // And find the block number range to lookup.
  LedgerBlockNumber from_block_number =
      from_block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());
  LedgerBlockNumber to_block_number =
      to_block_label.ResolveBlockNumber(shared_resources.GetHistoryReader());
  if (from_block_number > to_block_number) {
    return on_response(RPCError{"invalid range"});
  }

  // Then try and load the chain statistics for this block range.
  Result<ChainStatistics> chain_statistics =
      shared_resources.GetHistoryReader().GetChainStatisticsBetweenBlocks(from_block_number,
                                                                          to_block_number);
  if (!chain_statistics) {
    return on_response(RPCError::ShouldProxy("could not load statistics"));
  }

  // And respond with these statistics.
  on_response(APISomniaChainStatistics::FromChainStatistics(*chain_statistics));
}

}  // namespace somnia::api