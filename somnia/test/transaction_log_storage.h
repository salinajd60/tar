#pragma once

#include "somnia/genesis/genesis_block_generator.h"
#include "somnia/genesis/genesis_state.h"
#include "somnia/lib/common.h"
#include "somnia/lib/logging.h"

namespace somnia {

// Transaction logs can be taken on a local deployment by using `tools/create_transaction_log.sh`.
// The snapshots get uploaded to this google bucket:
// https://console.cloud.google.com/storage/browser/somnia-test-assets/transaction_logs
//
// This struct is able to download these logs given a log hash, and will cache them locally.
struct TransactionLogStorage {
  static void ApplyStoredTransactionLog(const Hash& hash,
                                        GenesisBlockGenerator& genesis_block_generator,
                                        bool allow_failures = false) {
    // Load the filename for this hash.
    std::string filename = fmt::format("somnia_transaction_log_{}.bin", hash);
    spdlog::info("Loading transaction log {}", filename);

    // See if the file is already in our cache folder.
    std::string cache_file_path = fmt::format("{}/{}", kCacheFolder, filename);
    if (!PathExists(cache_file_path)) {
      // The file is not in our cache. Download it from the google bucket.
      DownloadFromGoogleBucket(filename, cache_file_path);
    }

    // The file is now in our cache. Apply it to the genesis block generator.
    genesis_block_generator.ApplyTransactionLog(cache_file_path, allow_failures);
  }

private:
  static inline const std::string kCacheFolder = "/tmp/somnia_transaction_log_cache";

  static void DownloadFromGoogleBucket(const std::string& remote_filename,
                                       const std::string& local_path) {
    spdlog::info("Downloading transaction log {} from google bucket to {}", remote_filename,
                 local_path);
    auto [success, _] = RunShellCommand(
        fmt::format("gcloud storage cp \"gs://somnia-test-assets/transaction_logs/{}\" \"{}\"",
                    remote_filename, local_path));
    if (!success) {
      spdlog::warn("Failed to download file from gcloud.");
      RELEASE_ASSERT(false);
    }
  }
};

}  // namespace somnia