#pragma once

#include "somnia/backend/common.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/data_chains/data_chain_id.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/json.h"
#include "somnia/lib/optional.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/parameters/transaction_injection/transaction_injection_parameters.h"
#include "somnia/smash/smash.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::backend {

struct DecodeStage {
  DecodeStage(const ChainParameters& chain_parameters, CompressedDisruptor& compressed_disruptor,
              TransactionDisruptor& transaction_disruptor)
  : chain_parameters{chain_parameters}
  , consumer{compressed_disruptor.CreateConsumer("decode_consumer", true)}
  , producer{transaction_disruptor.GetProducer()} {
    // Initialize the decode stage with scheduled transaction injections.
    InitializeInjectedTransactions();
  }

  void Start() {
    background_thread =
        std::make_unique<BackgroundThread>("decode_stage", [this](const IsRunningFlag& running) {
          while (running) {
            consumer.BlockingDequeueObjects(
                [&](auto& message) { Match(message, [&](auto& m) { ProcessInput(m); }); });
          }
        });
  }

  void Stop() {
    background_thread.reset();
  }

private:
  ChainParameters chain_parameters;
  CompressedDisruptor::Consumer& consumer;
  TransactionDisruptor::Producer& producer;
  DataChainDecompressor data_chain_decompressor;
  std::unique_ptr<BackgroundThread> background_thread;
  Optional<const VersionedProtocolParameters&> current_versioned_parameters;
  EpochNumber current_epoch = 0;

  UnorderedMap<TransactionInjection::Time, TransactionInjection::RawTransactions,
               TransactionInjection::Time::Hasher>
      scheduled_transaction_injections;

  void ProcessInput(LedgerBlockStarted& message) {
    // Set the current versioned parameters.
    current_versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            message.consensus_block.block_number);

    // Forward this message to the transaction disruptor.
    producer.BlockingQueueObject(message);

    // And process any transactions that should be injected at the start of this block.
    ProcessInjectedTransactions(message.consensus_block.block_number, false);
  }

  void ProcessInput(const CompressedDataChainBlock& compressed_block) {
    // Verify that the compressed data size is correct. This should always be true under the
    // Byzantine assumption given that this is checked when signing head commitments.
    RELEASE_ASSERT(compressed_block.data_chain_block_data.size() ==
                   compressed_block.data_chain_block_resources.compressed_bytes);

    // Decompress this data chain block, expecting the decompressed size contained in the block
    // resources.
    static thread_local std::vector<std::uint8_t> decompressed_data;
    decompressed_data.clear();
    bool successfully_decompressed = data_chain_decompressor.AddDataChainBlock(
        compressed_block.data_chain_id, compressed_block.data_chain_block_data,
        compressed_block.data_chain_block_resources.uncompressed_bytes, decompressed_data);
    if (!successfully_decompressed) {
      // Decompression failed. Drop the block.
      return;
    }
    RELEASE_ASSERT(decompressed_data.size() ==
                   compressed_block.data_chain_block_resources.uncompressed_bytes);

    // And then count the number of transactions and validation gas contained in the data chain
    // block.
    smash::SmashDecoder transaction_decoder{decompressed_data};
    ByteSpanConst encoded_transaction_bundle;
    std::uint64_t total_num_transactions = 0;
    std::uint64_t total_validation_gas = 0;
    while (transaction_decoder.TryRead(encoded_transaction_bundle)) {
      total_num_transactions +=
          TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle);
      RELEASE_ASSERT(current_versioned_parameters);
      total_validation_gas += TransactionBundleDecoder::GetValidationGas(
          chain_parameters, *current_versioned_parameters, encoded_transaction_bundle);
    }

    if (total_validation_gas != compressed_block.data_chain_block_resources.validation_gas) {
      // This block had a different amount of validation gas to its header. Drop it.
      return;
    }

    // Then add the data chain block to be decoded.
    producer.BlockingAllocateObject(
        [&](auto& output_object, disruptor::DisruptorSlabAllocator& allocator) {
          DecodedDataChainBlock& decoded_data_chain_block =
              output_object.template emplace<DecodedDataChainBlock>();
          decoded_data_chain_block.data_chain_id = compressed_block.data_chain_id;
          decoded_data_chain_block.data_chain_block_hash = compressed_block.data_chain_block_hash;

          // Add the encoded transaction bundle data.
          decoded_data_chain_block.encoded_transaction_bundles.assign(allocator, decompressed_data);

          // And allocate space for the transactions. These will be decoded in the validate stage.
          decoded_data_chain_block.transactions.resize(allocator, total_num_transactions);
          decoded_data_chain_block.transaction_ids.resize(allocator, total_num_transactions);
        });
  }

  void ProcessInput(LedgerBlockFinished& message) {
    // Process any transactions that should be injected at the end of this block.
    ProcessInjectedTransactions(message.block_number, true);

    // Add the latency sample for the decoding.
    message.latency_metrics.time_finished_decoding = RealClock::now();

    if (chain_parameters.protocol_parameters.IsLastBlockInEpoch(message.block_number)) {
      // We have now finished this epoch. Clean up all data chains from this epoch and below.
      data_chain_decompressor.RemoveAllDataChainsBeforeEpoch(
          chain_parameters.protocol_parameters.GetBlockEpochNumber(message.block_number) + 1);
    }

    // Forward this message to the transaction disruptor.
    producer.BlockingQueueObject(message);
  }

  void ProcessInput(EpochFinishedMessage& message) {
    // Set the next epoch.
    current_epoch = message.epoch_number + 1;
    // Forward this message to the transaction disruptor.
    producer.BlockingQueueObject(message);
  }

  void ProcessInput(ShutdownPipeline& message) {
    // Forward this message to the transaction disruptor.
    producer.BlockingQueueObject(message);
  }

  void InitializeInjectedTransactions() {
    for (const auto& injection : chain_parameters.protocol_parameters
                                     .injected_transaction_parameters.scheduled_injections) {
      RELEASE_ASSERT(!scheduled_transaction_injections.contains(injection.time) &&
                     "Scheduled transaction injections must occur at unique times.");

      scheduled_transaction_injections.emplace(injection.time, injection.raw_transactions);
    }
  }
  void ProcessInjectedTransactions(LedgerBlockNumber block_number, bool is_end_of_block) {
    // Check if there are any transactions scheduled to be injected at this time.
    TransactionInjection::Time current_time{block_number, is_end_of_block};
    if (!scheduled_transaction_injections.contains(current_time)) {
      return;
    }

    // We have transactions to inject at this time.
    const auto& transactions_to_inject_this_block =
        scheduled_transaction_injections.at(current_time);
    // Smash encode the injected raw transactions into single transactions.
    smash::SmashEncoder block_encoder;
    for (const auto& transaction : transactions_to_inject_this_block) {
      std::vector<std::uint8_t> transaction_data = HexToBytes(transaction);
      block_encoder.Write(transaction_data);
    }

    // Produce an artificial `DecodedDataChainBlock` and allocate it to the Disruptor for the rest
    // of the backend stages to action.
    producer.BlockingAllocateObject(
        [&](auto& output_object, disruptor::DisruptorSlabAllocator& allocator) {
          // Allocate an artificial data chain block belonging to the ZeroAddress.

          // TODO: Consider a special data chain owner/hash for hard forks. This is currently
          // flexible to change as this information is not part of the state or history.
          DecodedDataChainBlock& decoded_data_chain_block =
              output_object.template emplace<DecodedDataChainBlock>();
          decoded_data_chain_block.data_chain_id = DataChainId{ZeroAddress(), current_epoch};
          decoded_data_chain_block.data_chain_block_hash = ZeroHash();

          // And add it to our decoded data chain block.
          std::vector<std::uint8_t> block_data;
          block_encoder.MoveIntoVector(block_data);
          decoded_data_chain_block.encoded_transaction_bundles.assign(allocator, block_data);

          // And allocate space for the transactions. These will be decoded in the validate stage.
          decoded_data_chain_block.transactions.resize(allocator,
                                                       transactions_to_inject_this_block.size());
          decoded_data_chain_block.transaction_ids.resize(allocator,
                                                          transactions_to_inject_this_block.size());
        });
  }
};

}  // namespace somnia::backend