#pragma once

#include "somnia/api/api_common.h"
#include "somnia/lib/compression.h"
#include "somnia/smash/smash.h"

namespace somnia::api {

template <typename StringType>
struct RecordedRpc {
  // Details of the sending connection.
  RequestDetails request_details;

  // The RPC method name
  std::string method;

  // The timestamp of the request, in milliseconds.
  std::uint64_t request_timestamp;

  // The full json encoded API request body.
  StringType json_encoded_request;

  auto CollectProperties() const {
    return smash::Properties(request_details, method, request_timestamp, json_encoded_request);
  }
};

using RecordedRpcView = RecordedRpc<std::string_view>;
using RecordedRpcOwned = RecordedRpc<std::string>;

struct RecordedRpcWriter {
  RecordedRpcWriter(const std::string& filename) : writer{filename} {}

  void RecordRequest(RecordedRpcView request) {
    static thread_local smash::SmashEncoder encoder;
    encoder.Reset();

    static thread_local std::vector<std::uint8_t> compressed_output;
    compressed_output.clear();

    // Encode and compress the request.
    encoder.Write(request);
    compressor.Compress(encoder.GetBuffer(), compressed_output);

    // Write the length of the compressed message as a 32-byte unsigned integer.
    writer.AddStaticType<std::uint32_t>(compressed_output.size());

    // And write the compressed message.
    writer.AddData(compressed_output);
  }

private:
  ZstdCompression compressor{ZstdCompression::Mode::kStreaming, {}};
  FileWriter writer;
};

struct RecordedRpcReader {
  RecordedRpcReader(const std::string& filename) : reader{filename} {}

  bool ReadNextRpc(RecordedRpcOwned& rpc_request) {
    if (!reader.HasMoreData()) {
      spdlog::debug("No more data for next RPC.");
      return false;
    }

    // First, read the length of the compressed message as a 32-byte unsigned integer.
    std::uint32_t rpc_request_size;
    bool size_read_result = reader.ReadStaticType(rpc_request_size);

    if (!size_read_result) {
      spdlog::warn("RecordedRpcReader failed to parse RPC request size.");
      return false;
    }

    // Then, read that number of bytes from the buffer as the compressed RPC request data.
    compressed_request_buffer.resize(rpc_request_size);
    bool compressed_read_result = reader.ReadSizedData(compressed_request_buffer);

    if (!compressed_read_result) {
      spdlog::warn("RecordedRpcReader failed to parse compressed RPC data.");
      return false;
    }

    // Then, decompress the RPC request.
    bool decompress_result = decompressor.Decompress(
        compressed_request_buffer, decompressed_request_buffer, 1ull * 1024 * 1024 * 1024);

    if (!decompress_result) {
      spdlog::warn("RecordedRpcReader failed to decompress RPC data.");
      return false;
    }

    // And decode the smash data into an owned RecordedRpc.
    smash::SmashDecoder request_decoder{decompressed_request_buffer};
    bool smash_decode_result = request_decoder.TryRead(rpc_request);
    if (!smash_decode_result) {
      spdlog::warn("RecordedRpcReader failed to decode RPC smash data.");
      return false;
    }

    return true;
  }

private:
  FileReader reader;
  ZstdCompression decompressor{ZstdCompression::Mode::kStreaming, {}};
  std::vector<std::uint8_t> compressed_request_buffer;
  std::vector<std::uint8_t> decompressed_request_buffer;
};
}  // namespace somnia::api