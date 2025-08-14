#pragma once

#include "somnia/lib/common.h"
#include "somnia/transport/http_client.h"
#include "storage_parameters.h"

namespace somnia {

// This class is responsible for downloading and locally caching storage archives. The API is
// exposed via the StorageDatabase.
//
// This class is fully thread-safe.
struct StorageArchiveSource {
  StorageArchiveSource(const std::string& database_directory,
                       const StorageDatabaseParameters& parameters);
  NON_COPYABLE_OR_MOVABLE(StorageArchiveSource);

  // This will fire an asynchronous callback containing a file path for the downloaded archive, only
  // if the request succeeded. The callback will be fired from an arbitrary thread. If the request
  // is already in progress, or the download fails, the callback will not be fired.
  void RequestArchive(const std::string& folder, const Hash& archive_hash, bool count_failure,
                      std::function<void(std::string)> on_response);
  bool IsRequestInFlight(const std::string& archive_folder, const Hash& archive_hash);
  std::uint64_t GetNumInFlightRequests() const;
  std::uint64_t GetNumRequestFailures() const;

private:
  struct ArchiveRequestInfo {
    std::unique_ptr<http::Client> client;
    Optional<http::HTTPStatus> status;
    MonotonicClock::time_point start_time;
    std::string request_url;
    std::string download_file_name;
    std::string cache_file_path;
    std::function<void(std::string)> on_response;
    bool count_failure;
  };

  StorageDatabaseParameters parameters;
  std::string cache_directory;
  mutable std::recursive_mutex lock;
  UnorderedMap<std::string, ArchiveRequestInfo> in_flight_requests;
  std::atomic<std::uint64_t> num_request_failures = 0;
  // We only let the node try and request each storage archive once, as this is only an optimistic
  // optimisation, the node will be able to request any data from peers if this fails.
  UnorderedSet<std::string> previously_requested_archives;
  event_loop::EventLoop event_loop{"stor_arch"};
  BackgroundThread event_loop_thread{"event_loop", [this](const IsRunningFlag& is_running) {
                                       event_loop.BlockingRunEventLoop(is_running);
                                     }};

  void Tick();
};

}  // namespace somnia