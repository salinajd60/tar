#pragma once

#include "somnia/data_chains/data_chain_id.h"
#include "somnia/lib/background_task.h"
#include "somnia/lib/compression.h"
#include "somnia/parameters/parameters.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/state/block.h"

namespace somnia {

// Each data chain compresses it's payload using streaming compression. We use ZSTD streaming
// compression for this.
//
// The order that blocks are passed to the decompressor must exactly match the order they were
// passed to the compressor.
//
// Compression is executed on a background pipeline.
struct DataChainCompressor {
  struct BlockMetadata {
    EpochNumber epoch_number;
    FrontendResources data_chain_block_resources;
    DataChainBlockNumber block_number;
  };

  struct UncompressedBlock {
    std::vector<std::uint8_t> data;
    BlockMetadata metadata;
  };

  struct CompressedBlock {
    std::vector<std::uint8_t> data;
    BlockMetadata metadata;
  };

  DataChainCompressor(const ChainParameters& chain_parameters);

  void StartEpoch(EpochNumber epoch_number);
  bool CanAddAnotherDataChainBlock() const;
  void AddDataChainBlock(UncompressedBlock&& uncompressed_data);

  // This will collect all compressed blocks for the current epoch number, in order. It will skip
  // any blocks not for the current epoch number (e.g. from the end of a previous epoch).
  template <typename Func>
  void CollectCompressedBlocks(Func&& func) {
    EpochNumber epoch_number = current_epoch_number;
    background_task.CollectOutputs([&](OutputMessage&& output_message) {
      if (output_message.compressed_block &&
          output_message.compressed_block->metadata.epoch_number == epoch_number) {
        func(std::move(*output_message.compressed_block));
      }
    });
  }

private:
  struct EpochStartedMessage {
    EpochNumber epoch_number;
  };

  using InputMessage = std::variant<EpochStartedMessage, UncompressedBlock>;

  struct OutputMessage {
    Optional<CompressedBlock> compressed_block;
  };

  std::vector<std::uint8_t> zstd_buffer;
  ZstdCompression::Parameters compression_parameters;
  std::unique_ptr<ZstdCompression> compressor;
  BackgroundTask<InputMessage, OutputMessage> background_task;
  std::atomic<EpochNumber> current_epoch_number = 0;
};

struct DataChainDecompressor {
  DataChainDecompressor();

  bool AddDataChainBlock(const DataChainId& data_chain_id, ByteSpanConst compressed_data,
                         std::uint64_t expected_decompressed_size,
                         std::vector<std::uint8_t>& decompressed_data);
  void RemoveAllDataChainsBeforeEpoch(EpochNumber epoch_number);

private:
  struct DataChainState {
    bool has_error = false;
    std::unique_ptr<ZstdCompression> decompressor;
  };

  ZstdCompression::Parameters decompression_parameters;
  std::vector<std::uint8_t> zstd_buffer;
  UnorderedMap<DataChainId, DataChainState> data_chains;

  DataChainState& GetDataChainState(const DataChainId& data_chain_id);
};

}  // namespace somnia