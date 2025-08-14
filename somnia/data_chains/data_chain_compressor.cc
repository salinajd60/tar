#include "somnia/data_chains/data_chain_compressor.h"

namespace somnia {

inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainCompressorUncompressedBytes{
    "data_chain_compressor_uncompressed_bytes"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainCompressorCompressedBytes{
    "data_chain_compressor_compressed_bytes"};

DataChainCompressor::DataChainCompressor(const ChainParameters& chain_parameters)
: background_task{"dc_compressor",
                  chain_parameters.local_parameters.max_data_chain_compression_input_queue} {
  // Setup the compressor.
  zstd_buffer.resize(ZstdCompression::RecommendedOutputBufferSize());
  compression_parameters.Buffer = zstd_buffer;
  compression_parameters.CompressionLevel = 12;
  compressor =
      std::make_unique<ZstdCompression>(ZstdCompression::Mode::kStreaming, compression_parameters);

  // And start the background task.
  background_task.Start([this](InputMessage&& input_message) {
    return Match(
        std::move(input_message),
        [&](EpochStartedMessage&&) {
          // We have started a new epoch. Reset the compressor.
          compressor = std::make_unique<ZstdCompression>(ZstdCompression::Mode::kStreaming,
                                                         compression_parameters);
          return OutputMessage{std::nullopt};
        },
        [&](UncompressedBlock&& uncompressed_block) {
          // This is a block which needs to be compressed.
          if (uncompressed_block.metadata.epoch_number < current_epoch_number) {
            // This is a block for an epoch before the current epoch. We therefore no longer care
            // about the result (all outputs of this epoch will be skipped), so skip the
            // compression.
            return OutputMessage{std::nullopt};
          }

          // Compress this block using the compressor.
          std::vector<std::uint8_t> compressed_output;
          compressor->Compress(uncompressed_block.data, compressed_output);
          // Set the compressed size in the resources.
          uncompressed_block.metadata.data_chain_block_resources.compressed_bytes =
              compressed_output.size();
          kDataChainCompressorUncompressedBytes.Increment(uncompressed_block.data.size());
          kDataChainCompressorCompressedBytes.Increment(compressed_output.size());
          return OutputMessage{CompressedBlock{std::move(compressed_output),
                                               std::move(uncompressed_block.metadata)}};
        });
  });
}

void DataChainCompressor::StartEpoch(EpochNumber epoch_number) {
  // Update the current epoch number.
  current_epoch_number = epoch_number;

  // And then enqueue an epoch started message, to reset the compressor on the background thread.
  background_task.AddInput(EpochStartedMessage{epoch_number});
}

bool DataChainCompressor::CanAddAnotherDataChainBlock() const {
  return background_task.IsSpaceForInput();
}

void DataChainCompressor::AddDataChainBlock(UncompressedBlock&& uncompressed_data) {
  background_task.AddInput(std::move(uncompressed_data));
}

DataChainDecompressor::DataChainDecompressor() {
  zstd_buffer.resize(ZstdCompression::RecommendedOutputBufferSize());
  decompression_parameters.Buffer = zstd_buffer;
}

bool DataChainDecompressor::AddDataChainBlock(const DataChainId& data_chain_id,
                                              ByteSpanConst compressed_data,
                                              std::uint64_t expected_decompressed_size,
                                              std::vector<std::uint8_t>& decompressed_data) {
  DataChainState& data_chain_state = GetDataChainState(data_chain_id);
  if (UNLIKELY(data_chain_state.has_error)) {
    // This data chain has had a decompression error so we are dropping all blocks (by returning a
    // zeroed decompressed data).
    decompressed_data.clear();
    return false;
  }

  // Otherwise decompress this block, with a maximum decompressed limit of the expected size.
  bool result = data_chain_state.decompressor->Decompress(compressed_data, decompressed_data,
                                                          expected_decompressed_size);
  if (!result) {
    // Decompressing this block failed. ZSTD is backwards and forwards compatible so this will be
    // a deterministic failure across all nodes.
    //
    // If decompression fails, we drop this block and all future blocks on this data chain.
    spdlog::warn("Failed to decompress data chain block on {}", data_chain_id);
    data_chain_state.has_error = true;
    decompressed_data.clear();
    return false;
  } else {
    // Decompressing succeeded. Make sure it is the expected size, as it could be below the maximum
    // size we gave to Zstd.
    if (decompressed_data.size() != expected_decompressed_size) {
      spdlog::warn(
          "Decompressed data chain block on {} was the incorrect size. Expected {} got {}.",
          data_chain_id, expected_decompressed_size, decompressed_data.size());
      data_chain_state.has_error = true;
      decompressed_data.clear();
      return false;
    }
  }

  return true;
}

void DataChainDecompressor::RemoveAllDataChainsBeforeEpoch(EpochNumber epoch_number) {
  std::vector<DataChainId> data_chains_to_remove;
  for (const auto& [data_chain_id, _] : data_chains) {
    if (data_chain_id.data_chain_epoch_number < epoch_number) {
      data_chains_to_remove.emplace_back(data_chain_id);
    }
  }
  for (const auto& data_chain_id : data_chains_to_remove) {
    data_chains.erase(data_chain_id);
  }
  spdlog::info("Garbage collecting {} data chain decompressors up to epoch {}",
               data_chains_to_remove.size(), epoch_number);
}

DataChainDecompressor::DataChainState&
DataChainDecompressor::GetDataChainState(const DataChainId& data_chain_id) {
  auto it = data_chains.find(data_chain_id);
  if (it == data_chains.end()) {
    DataChainState data_chain_state;
    data_chain_state.decompressor = std::make_unique<ZstdCompression>(
        ZstdCompression::Mode::kStreaming, decompression_parameters);
    it = data_chains.emplace_hint(it, data_chain_id, std::move(data_chain_state));
  }
  return it->second;
}

}  // namespace somnia