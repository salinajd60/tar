#include "somnia/storage/storage_archive_source.h"

namespace somnia {

StorageArchiveSource::StorageArchiveSource(const std::string& database_directory,
                                           const StorageDatabaseParameters& parameters)
: parameters{parameters}
, cache_directory{fmt::format("{}/storage_archive_cache", database_directory)} {
  // Make sure the cache directory exists.
  CreateDirectoryIfNotExists(cache_directory);
  event_loop.SetRepeatedTimer(
      std::chrono::milliseconds(parameters.local_parameters.storage_archive_request_tick_rate_ms),
      [this] { Tick(); });
}

void StorageArchiveSource::Tick() {
  // Check each in flight request for either timeout, or a returned status code, in which case we
  // handle the response and fire the callback if the status code indicates success. If the request
  // has returned or timed out it is removed from in_flight_requests, otherwise it is left for the
  // next tick.
  auto it = in_flight_requests.begin();
  while (it != in_flight_requests.end()) {
    const auto& archive_name = it->first;
    auto& archive_request_info = it->second;
    if (!archive_request_info.status) {
      // We have not received a response for this request yet.
      if (MonotonicClock::now() - archive_request_info.start_time >
          parameters.local_parameters.archive_timeout) {
        // The request has timed out, set status 408 which will be caught in the next tick.
        spdlog::info("Timed out downloading {} to {}", archive_request_info.request_url,
                     archive_request_info.download_file_name);
        archive_request_info.status = 408;
      }
      ++it;
    } else {
      if (*archive_request_info.status == 200) {
        spdlog::info("Successfully downloaded {} to {}", archive_request_info.request_url,
                     archive_request_info.download_file_name);
        spdlog::info("Storage archive request for {} succeeded.", archive_name);

        // This request succeeded, which will have downloaded the file. Move the file to the correct
        // location.
        MoveFile(archive_request_info.download_file_name, archive_request_info.cache_file_path);

        // Then fire the callback.
        archive_request_info.on_response(archive_request_info.cache_file_path);
      } else {
        // This request failed, so we don't fire the callback.
        spdlog::warn("Storage archive request for {} failed with status code {}", archive_name,
                     *archive_request_info.status);
        if (archive_request_info.count_failure) {
          ++num_request_failures;
        }
      }
      // Stop the node trying to request this archive again in the future.
      previously_requested_archives.emplace(archive_name);

      // And remove it from the in flight requests.
      in_flight_requests.erase(it++);
    }
  }
}

void StorageArchiveSource::RequestArchive(const std::string& folder, const Hash& archive_hash,
                                          bool count_failure,
                                          std::function<void(std::string)> on_response) {
  // This class should only be enabled if we have archiving enabled.
  RELEASE_ASSERT(parameters.local_parameters.archive_url);

  // Acquire a lock as this function can be called from any thread.
  std::lock_guard guard{lock};

  // Calculate the name of this archive.
  std::string archive_name = fmt::format("{}/{}", folder, archive_hash);

  // See if we already have this archive request in flight.
  if (in_flight_requests.contains(archive_name)) {
    // Fail this request, as we already have one in-flight which will respond.
    return;
  }

  if (previously_requested_archives.contains(archive_name)) {
    // The node has already attempted to request this archive, so we don't try again.
    return;
  }
  spdlog::info("StorageDatabase starting storage request for {}", archive_name);

  // Create the folder which we use for our storage archive cache. This is kept constant so
  // that we can re-use the archives on restarts.
  CreateDirectoryIfNotExists(fmt::format("{}/{}", cache_directory, folder));

  // See if we locally have the storage archive cached in the temporary folder.
  std::string cache_file_path = fmt::format("{}/{}", cache_directory, archive_name);
  if (PathExists(cache_file_path)) {
    // We already have this archive in our local cache. Fire the callback immediately.
    spdlog::info("Using storage archive from local cache at {}", cache_file_path);
    on_response(cache_file_path);
    return;
  }

  // We do not have this archive in our local cache. Try and download it with a timeout. We first
  // download with a temporary suffix, then rename after.
  std::string request_url =
      ReplaceSubstring(*parameters.local_parameters.archive_url, "{archive_name}", archive_name);
  std::string download_file_name = cache_file_path + ".tmp";
  spdlog::info("Downloading storage archive from {} to {}", request_url, cache_file_path);

  std::unique_ptr<http::Client> client = http::Client::RunSingleGETRequest(
      event_loop, request_url, [this, archive_name](const http::HTTPResponse& response) {
        ArchiveRequestInfo& request = in_flight_requests.at(archive_name);
        RELEASE_ASSERT(!request.status);
        request.status = response.status_code;
      });

  client->DownloadFirstResponseToFile(download_file_name);
  client->EnableProgressLogging(download_file_name);

  ArchiveRequestInfo archive_request_info{
      std::move(client), {},          MonotonicClock::now(), request_url, download_file_name,
      cache_file_path,   on_response, count_failure};
  in_flight_requests.emplace(archive_name, std::move(archive_request_info));
}

bool StorageArchiveSource::IsRequestInFlight(const std::string& archive_folder,
                                             const Hash& archive_hash) {
  // This class should only be enabled if we have archiving enabled.
  RELEASE_ASSERT(parameters.local_parameters.archive_url);

  // Acquire a lock as this function can be called from any thread.
  std::lock_guard guard{lock};

  // Calculate the name of this archive.
  std::string archive_name = fmt::format("{}/{}", archive_folder, archive_hash);

  // See if this request is in flight.
  return in_flight_requests.contains(archive_name);
}

std::uint64_t StorageArchiveSource::GetNumInFlightRequests() const {
  std::lock_guard guard{lock};
  return in_flight_requests.size();
}

std::uint64_t StorageArchiveSource::GetNumRequestFailures() const {
  return num_request_failures;
}
}  // namespace somnia