#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/compression.h"

namespace somnia::gremlin {

struct TransactionLogReader {
  TransactionLogReader(const std::string& filename);

  // Reads just the raw transactions from the log, skipping their associated consensus block
  bool ReadRawTransaction(std::vector<std::uint8_t>& raw_transaction);

private:
  FileReader reader;
  ZstdCompression decompressor{ZstdCompression::Mode::kStreaming, {}};

  // Used as temp storage when reading compressed data.
  std::vector<std::uint8_t> compressed_storage;
  std::vector<std::uint8_t> skipped_decompressed_storage;

  void ReadMessage(std::vector<uint8_t>& message_output);
  void SkipMessage();
};

}  // namespace somnia::gremlin