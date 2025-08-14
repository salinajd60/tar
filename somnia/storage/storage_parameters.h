#pragma once

#include "somnia/protocol/resource_system_parameters.h"

namespace somnia {

struct StorageDatabaseProtocolParameters {
  HELP(
      "All PROTOCOL_TEMPORARY data is guaranteed to be kept until at least this number of epochs "
      "has elapsed")
  EpochNumber protocol_temporary_min_age_in_epochs = 4;
};

struct StorageDatabaseLocalParameters {
  HELP(
      "If the database size on the disk exceeds this threshold, we will prune data to get under "
      "this limit. If zero, no data will be pruned")
  std::uint64_t target_database_size_bytes = 1ull * 1024 * 1024 * 1024 * 1024;

  HELP("The storage database will be configured to use this number of bytes of cache.")
  std::uint64_t cache_size_bytes = 6ull * 1024 * 1024 * 1024;

  HELP("Whether to enable compression on the disk database")
  bool enable_compression = true;

  // We share PROTOCOL_TEMPORARY and PROTOCOL_PERMANENT data via a resource system, if we do not
  // have it locally.
  ResourceSystemParameters protocol_resource_system_parameters;

  HELP(
      "This is the number of threads which will execute bulk reads in the storage database. "
      "RocksDB's MultiGet does not actually run effective async IO (as we don't build with folly), "
      "and so we run batch reads over a thread pool instead. These threads are only scheduled to "
      "actually make reads, so these are rarely on the core")
  std::uint64_t num_bulk_read_workers = 24;

  HELP(
      "The maximum number of keys to read in a single bulk read. This is a suggested maximum, and "
      "the "
      "can actually read any number of keys.")
  std::uint64_t max_keys_per_bulk_read = 1000;

  HELP(
      "If set, the storage database will take backups after every `backup_epoch_interval` epochs, "
      "and place them into this directory")
  Optional<std::string> backup_directory;

  HELP("The epoch interval at which we take backups")
  EpochNumber backup_epoch_interval = 16;

  HELP("The interval at which we check for pruning in milliseconds")
  std::uint64_t prune_check_interval_ms = 10000;

  HELP("If false, calls to FlushInMemoryData will return before the data is flushed.")
  bool wait_for_in_memory_flushes = true;

  HELP("Whether to fully disable the write-ahead log. This is used for faster tests.")
  bool disable_write_ahead_log = false;

  HELP(
      "Whether to validate the data downloaded from storage archives. This is used for faster "
      "replays from trusted archives.")
  bool validate_storage_archives = true;

  HELP(
      "If set, the node will attempt to download storage archives this archive URL. This source "
      "does not need to be trusted for safety or liveness.")
  Optional<std::string> archive_url;

  HELP("The timeout for downloading storage archives from the archive URL")
  MonotonicClock::duration archive_timeout = std::chrono::minutes(30);

  HELP(
      "After an archive request has completed, it cannot be requested again for this amount of "
      "time.")
  MonotonicClock::duration archive_cooldown_time = std::chrono::minutes(10);

  HELP(
      "The storage database protocol sharer will not process more than this many messages per "
      "tick.")
  std::uint64_t max_storage_database_protocol_sharing_pending_bytes = 64 * 1024 * 1024;

  HELP(
      "The storage database protocol sharer will not process more data when the protocol network "
      "exceeds this byte usage.")
  std::uint64_t max_storage_database_protocol_sharing_networking_bytes = 1ull * 1024 * 1024 * 1024;

  HELP("The storage database protocol sharer will not queue more than this many messages.")
  std::uint64_t max_storage_database_protocol_sharing_messages_queued = 100000;

  HELP("The storage database will not prune more than this many files per tick.")
  std::uint64_t max_storage_database_sst_files_pruned_per_tick = 10000;

  HELP("The archive requests will be polled based on this tick rate.")
  std::uint64_t storage_archive_request_tick_rate_ms = 100;
};

struct StorageDatabaseParameters {
  // All nodes must agree on these parameters.
  StorageDatabaseProtocolParameters protocol_parameters;

  // The node can locally change these parameters.
  StorageDatabaseLocalParameters local_parameters;
};

}  // namespace somnia