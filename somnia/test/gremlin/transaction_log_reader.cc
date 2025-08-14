#include "somnia/test/gremlin/transaction_log_reader.h"

namespace somnia::gremlin {

TransactionLogReader::TransactionLogReader(const std::string& filename) : reader{filename} {}

// Reads just the raw transactions from the log, skipping their associated consensus block
bool TransactionLogReader::ReadRawTransaction(std::vector<std::uint8_t>& raw_transaction) {
  if (UNLIKELY(!reader.HasMoreData())) {
    return false;
  }
  // Format of transaction log is consensus block followed by transaction. We don't care about the
  // consensus block and so discard it.

  // Skip the consensus block.
  SkipMessage();

  // Then load the transaction.
  ReadMessage(raw_transaction);

  return true;
};

void TransactionLogReader::ReadMessage(std::vector<uint8_t>& message_output) {
  // Load the compressed data.
  std::uint32_t next_compressed_length;
  RELEASE_ASSERT(reader.ReadStaticType(next_compressed_length));
  compressed_storage.resize(next_compressed_length);
  RELEASE_ASSERT(reader.ReadSizedData(compressed_storage));

  // Decompress it.
  message_output.clear();
  RELEASE_ASSERT(
      decompressor.Decompress(compressed_storage, message_output, 1ull * 1024 * 1024 * 1024));
}

void TransactionLogReader::SkipMessage() {
  // Read the message (we need to do this so the decompressor can continue).
  ReadMessage(skipped_decompressed_storage);
  skipped_decompressed_storage.clear();
}

}  // namespace somnia::gremlin