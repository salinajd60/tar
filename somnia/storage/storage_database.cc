#include "somnia/storage/storage_database.h"

#include "somnia/lib/common_basic.h"
#include "somnia/lib/compression.h"
#include "somnia/protocol/resource_system.h"

#include <rocksdb/compaction_filter.h>
#include <rocksdb/db.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/rate_limiter.h>
#include <rocksdb/slice_transform.h>
#include <rocksdb/sst_file_reader.h>
#include <rocksdb/statistics.h>
#include <rocksdb/table.h>
#include <rocksdb/utilities/backup_engine.h>
#include <rocksdb/utilities/object_registry.h>
#include <thread>

namespace somnia {

inline PerEnumMetric<StorageKeyType, GaugeMetric<std::uint64_t>> kDatabaseDiskSize{
    "storage_database_disk_size"};

PACKED_STRUCT_START
struct StorageDatabaseTimestamp {
  // StorageDatabase read/writes are timestamped on both the rocksDB database sequence number (which
  // is strictly increasing on each operation on the DB), and the epoch number (which is set
  // whenever an epoch is completed by the node.).

  // The sequence number is used as the true timestamp for the purposes of comparing read/write
  // timings.
  rocksdb::SequenceNumber sequence_number;

  // The epoch number is attached on the timestamp only to be used as reference when pruning. It
  // is not taken into consideration in comparing two different timestamp values for reads/writes.
  EpochNumber epoch_number;

  bool operator<(const StorageDatabaseTimestamp& other) const {
    return sequence_number < other.sequence_number;
  }

  bool operator>(const StorageDatabaseTimestamp& other) const {
    return sequence_number > other.sequence_number;
  }

  bool operator==(const StorageDatabaseTimestamp& other) const {
    return sequence_number == other.sequence_number;
  }

  bool operator!=(const StorageDatabaseTimestamp& other) const {
    return !(*this == other);
  }
};
PACKED_STRUCT_END
static_assert(!traits::HasAnyPaddingBytes<StorageDatabaseTimestamp>);
static constexpr std::size_t kTimestampSize = sizeof(StorageDatabaseTimestamp);

// Data storage and rocksdb::Slice constants to minimum and maximum values of
// StorageDatabaseTimestamp.

// A maximum timestamp Slice is one where all bits are set to 1.
static const std::array<char, kTimestampSize> kMaximumTimestampData = []() {
  std::array<char, kTimestampSize> data;
  data.fill(std::numeric_limits<std::uint8_t>::max());
  return data;
}();
static const rocksdb::Slice kMaximumTimestamp =
    rocksdb::Slice(kMaximumTimestampData.data(), kMaximumTimestampData.size());

// A minimum timestamp Slice is one where all bits are set to 0.
static const std::array<char, kTimestampSize> kMinimumTimestampData = []() {
  std::array<char, kTimestampSize> data;
  data.fill(std::numeric_limits<std::uint8_t>::min());
  return data;
}();
static const rocksdb::Slice kMinimumTimestamp =
    rocksdb::Slice(kMinimumTimestampData.data(), kMinimumTimestampData.size());

// A rocksdb::Comparator implementation that is compatible with the StorageDatabase timestamp
// format. This must be implemented in order to operate rocksdb with a user-defined timestamp.
//
// This implementation is based on rocksDB's reference implementation of a bytewise comparator with
// timestamp (i.e. rocksdb::ComparatorWithU64TsImpl<BytewiseComparatorImpl>), which we cannot use
// here as our timestamp type is larger than 8 bytes.
struct StorageDatabaseTimestampComparator : public rocksdb::Comparator {
public:
  StorageDatabaseTimestampComparator() : rocksdb::Comparator(kTimestampSize) {
    RELEASE_ASSERT(timestamp_size() == kTimestampSize);
  }

  // The name of the comparator.  Used to check for comparator mismatches (i.e., a DB created with
  // one comparator is accessed using a different comparator.
  const char* Name() const override {
    return "somnia.StorageDatabaseTimestampComparator";
  }

  // These functions must be overridden as it is pure virtual in base class.
  // We follow rocksdb::ComparatorWithU64TsImpl<> here, which leaves these functions
  // unimplemented.
  // TODO: While this is correct behaviour,  implementing these can reduce the space
  // requirements for internal rocksDB data structures like index blocks.
  void FindShortestSeparator(std::string* start, const rocksdb::Slice& limit) const override {}
  virtual void FindShortSuccessor(std::string* key) const override {}

  // Return what this Comparator considers as the maximum timestamp.
  virtual rocksdb::Slice GetMaxTimestamp() const override {
    return kMaximumTimestamp;
  }

  // Return what this Comparator considers as the min timestamp.
  virtual rocksdb::Slice GetMinTimestamp() const override {
    return kMinimumTimestamp;
  }

  // Return a human readable user-defined timestamp for debugging.
  virtual std::string TimestampToString(const rocksdb::Slice& timestamp_slice) const override {
    RELEASE_ASSERT(timestamp_slice.size() == sizeof(StorageDatabaseTimestamp));
    StorageDatabaseTimestamp timestamp;
    memcpy(&timestamp, timestamp_slice.data(), timestamp_slice.size());
    return fmt::format("SeqNo:{} Epoch:{}", timestamp.sequence_number, timestamp.epoch_number);
  }

  // For two events e1 and e2 whose timestamps are t1 and t2 respectively,
  // Returns value:
  // < 0  iff t1 < t2
  // == 0 iff t1 == t2
  // > 0  iff t1 > t2
  // Note that an all-zero byte array will be the smallest (oldest) timestamp
  // of the same length, and a byte array with all bits 1 will be the largest.
  int Compare(const rocksdb::Slice& a, const rocksdb::Slice& b) const override {
    int ret = CompareWithoutTimestamp(a, true, b, true);
    if (ret != 0) {
      return ret;
    }
    // Compare timestamp.
    // For the same user key with different timestamps, larger (newer) timestamp comes first. This
    // follows rocksdb::ComparatorWithU64TsImpl<> semantics.
    return -CompareTimestamp(ExtractTimestampFromUserKey(a), ExtractTimestampFromUserKey(b));
  }

  int CompareTimestamp(const rocksdb::Slice& ts1, const rocksdb::Slice& ts2) const override {
    RELEASE_ASSERT(ts1.size() == kTimestampSize);
    RELEASE_ASSERT(ts2.size() == kTimestampSize);

    const StorageDatabaseTimestamp& timestamp1 =
        *reinterpret_cast<const StorageDatabaseTimestamp*>(ts1.data());
    const StorageDatabaseTimestamp& timestamp2 =
        *reinterpret_cast<const StorageDatabaseTimestamp*>(ts2.data());
    if (timestamp1 < timestamp2) {
      return -1;
    } else if (timestamp1 > timestamp2) {
      return 1;
    } else {
      return 0;
    }
  }

  int CompareWithoutTimestamp(const rocksdb::Slice& a, bool a_has_ts, const rocksdb::Slice& b,
                              bool b_has_ts) const override {
    // A timestamped user key must be at least as big as the timestamp.
    RELEASE_ASSERT(!a_has_ts || a.size() >= kTimestampSize);
    RELEASE_ASSERT(!b_has_ts || b.size() >= kTimestampSize);
    rocksdb::Slice lhs = a_has_ts ? StripTimestampFromUserKey(a) : a;
    rocksdb::Slice rhs = b_has_ts ? StripTimestampFromUserKey(b) : b;
    return lhs.compare(rhs);
  }

  virtual bool EqualWithoutTimestamp(const rocksdb::Slice& a,
                                     const rocksdb::Slice& b) const override {
    return 0 == CompareWithoutTimestamp(a, true, b, true);
  }

private:
  rocksdb::Slice ExtractTimestampFromUserKey(const rocksdb::Slice& user_key) const {
    RELEASE_ASSERT(user_key.size() >= kTimestampSize);
    return rocksdb::Slice(user_key.data() + user_key.size() - kTimestampSize, kTimestampSize);
  }

  rocksdb::Slice StripTimestampFromUserKey(const rocksdb::Slice& user_key) const {
    assert(user_key.size() >= kTimestampSize);
    return rocksdb::Slice(user_key.data(), user_key.size() - kTimestampSize);
  }
};

static StorageDatabaseTimestampComparator somnia_comparator;

struct DatabaseImpl {
  rocksdb::DB* database = nullptr;
  rocksdb::BackupEngine* backup_engine = nullptr;
};

struct StorageDatabase::RocksDbImpl {
  PerStorageKeyTypeArray<Optional<DatabaseImpl>> databases_per_key_type = {};
  std::shared_ptr<rocksdb::Cache> cache;
  std::shared_ptr<rocksdb::Statistics> statistics = rocksdb::CreateDBStatistics();

  DatabaseImpl& GetDatabase(StorageKeyType storage_key_type) {
    // Make sure we are accessing a valid database.
    RELEASE_ASSERT(databases_per_key_type[static_cast<std::size_t>(storage_key_type)]);
    return *databases_per_key_type[static_cast<std::size_t>(storage_key_type)];
  }
};

StorageDatabase::StorageDatabase(const std::string& database_directory,
                                 const StorageDatabaseParameters& parameters, bool read_only)
: database_directory{database_directory}
, parameters{parameters}
, read_only{read_only}
, bulk_read_executor{"st_db_bulk", parameters.local_parameters.num_bulk_read_workers} {
  // Create the input directory.
  CreateDirectoryIfNotExists(database_directory);

  if (!read_only) {
    // If this is a writable database, we delete all temporary files on startup, so they do not
    // pollute the disk after restarts. Note that if a node is already using these files they will
    // still be able to as they will retain an open file handle.
    if (PathExists(fmt::format("{}/temporaries", database_directory))) {
      DeleteFileOrDirectory(fmt::format("{}/temporaries", database_directory));
    }

    // Also delete the databases for all storage key types that should be cleared on open.
    ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
      if (StorageKeyTypeClearedOnOpen(storage_key_type)) {
        std::string key_type_directory =
            fmt::format("{}/db/{}", database_directory, storage_key_type);
        if (PathExists(key_type_directory)) {
          spdlog::info("Clearing storage database key type at {}", key_type_directory);
          DeleteFileOrDirectory(key_type_directory);
        }
      }
    });
  }

  // Add the per key metrics.
  for (std::size_t i = 0; i < static_cast<std::size_t>(StorageKeyType::kNumValues); i++) {
    StorageKeyType storage_key_type = static_cast<StorageKeyType>(i);
    per_key_type_metrics.emplace_back(std::make_unique<PerKeyTypeMetrics>(storage_key_type));
  }

  // Open the rocksDB databases.
  OpenDatabases();

  if (parameters.local_parameters.archive_url) {
    // We are enabling archive downloading, create the storage archive source.
    storage_archive_source.emplace(database_directory, parameters);
  }
}

StorageDatabase::~StorageDatabase() {
  // Wait for any in-progress backup to finish.
  backup_thread.reset();

  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    delete rocksdb_impl->GetDatabase(storage_key_type).database;
  });
}

void StorageDatabase::AddValidator(StorageKeyType key_type, StorageDatabaseValidator& validator) {
  RELEASE_ASSERT(!validators.count(key_type));
  validators.emplace(key_type, &validator);
}

void StorageDatabase::SetupProtocolSharing(
    const Address& our_address, PeerNetworkTransportInterface& peer_network_transport,
    StorageDatabaseProtocolSharingMessageSender& message_sender) {
  RELEASE_ASSERT(!protocol_sharing);
  protocol_sharing.emplace(*this, our_address, peer_network_transport, message_sender);
}

void StorageDatabase::StopProtocolSharing() {
  protocol_sharing.reset();
}

void StorageDatabase::AllowProtocolSharing(StorageKeyType key_type) {
  // We can only share PROTOCOL data (as we know the network should have these keys available).
  RELEASE_ASSERT(GetStorageClassOfKeyType(key_type) == StorageClass::PROTOCOL_PERMANENT ||
                 GetStorageClassOfKeyType(key_type) == StorageClass::PROTOCOL_TEMPORARY);
  // This key type must have a validator to be protocol shared.
  RELEASE_ASSERT(validators.contains(key_type));
  // We must have already enabled protocol sharing.
  RELEASE_ASSERT(protocol_sharing);
  protocol_sharing->SetupProtocolSharing(key_type, *validators.at(key_type));
}

void StorageDatabase::Tick() {
  TIMED_BLOCK(storage_database_tick)

  if (RealClock::now() > next_prune_check) {
    // See if we need to prune the database.
    MaybePruneDatabase();
    next_prune_check = RealClock::now() +
        std::chrono::milliseconds(parameters.local_parameters.prune_check_interval_ms);
  }

  if (RealClock::now() > next_metrics_update) {
    // Pull out all metrics from RocksDB and add them to our metrics.
    next_metrics_update = RealClock::now() + std::chrono::seconds(5);

    std::map<std::string, std::uint64_t> all_metrics;
    bool success = rocksdb_impl->statistics->getTickerMap(&all_metrics);
    RELEASE_ASSERT(success);

    // Then add them as Somnia metrics.
    for (const auto& [name, value] : all_metrics) {
      if (!rocksdb_metrics.count(name)) {
        rocksdb_metrics.emplace(name,
                                std::make_unique<GaugeMetric<std::uint64_t>>(
                                    "rocksdb_metrics", MetricLabels{{"name", name}}));
      }
      rocksdb_metrics.at(name)->Set(value);
    }
  }
}

void StorageDatabase::ReceivedProtocolSharingMessage(
    StorageDatabaseProtocolSharingMessage message) {
  if (protocol_sharing) {
    protocol_sharing->ReceivedMessage(std::move(message));
  }
}

bool StorageDatabase::GetOrRequestProtocolData(const StorageKey& key, StorageValue& value,
                                               bool disable_peer_requesting) {
  // Try and get the data locally.
  if (GetData(key, value)) {
    // We had the data locally.
    return true;
  }

  // We do not have the data locally. Request it and return false.
  if (!disable_peer_requesting) {
    RequestProtocolData(key, true);
  }
  return false;
}

void StorageDatabase::RequestProtocolData(const StorageKey& key, bool skip_presence_check) {
  if (read_only) {
    // Read only databases cannot request protocol data.
    return;
  }

  if (!skip_presence_check && HasData(key)) {
    // We already have this key locally.
    return;
  }

  // We must have a validator for this key type if we are requesting this data.
  RELEASE_ASSERT(validators.contains(key.key_type));

  // We must have enabled protocol sharing.
  RELEASE_ASSERT(protocol_sharing);

  // Request the key.
  protocol_sharing->RequestProtocolData(key);
}

void StorageDatabase::RequestProtocolDataBulk(Span<const StorageKey> keys,
                                              bool skip_presence_check) {
  if (read_only) {
    // Read only databases cannot request protocol data.
    return;
  }

  // Determine which keys we already have locally using a bulk read.
  std::vector<std::uint8_t> has_key;
  has_key.resize(keys.size());
  if (!skip_presence_check) {
    HasDataBulk(keys, has_key);
  }

  // Then request each missing key.
  for (std::size_t i = 0; i < keys.size(); i++) {
    if (has_key[i] != 0) {
      // We locally have this key already.
      continue;
    }

    // We must have a validator for this key type if we are requesting this data.
    RELEASE_ASSERT(validators.contains(keys[i].key_type));

    // We must have enabled protocol sharing.
    RELEASE_ASSERT(protocol_sharing);

    // Request the key.
    protocol_sharing->RequestProtocolData(keys[i]);
  }
}

bool StorageDatabase::GetData(const StorageKey& key, StorageValue& value) {
  // Read the value from the database.
  rocksdb::ReadOptions read_options;
  read_options.timestamp = &kMaximumTimestamp;
  auto status = rocksdb_impl->GetDatabase(key.key_type)
                    .database->Get(read_options, key.KeyStringView(), &value);

  if (status.code() == rocksdb::Status::kNotFound) {
    // We do not have this key locally.
    return false;
  } else if (!status.ok()) {
    // An error occurred reading the key.
    spdlog::error("Failed to read storage database key: {}", status.ToString());
    RELEASE_ASSERT(false);
    return false;
  }

  // We have the key locally.
  per_key_type_metrics[static_cast<std::size_t>(key.key_type)]->num_bytes_read.Increment(
      value.size());
  per_key_type_metrics[static_cast<std::size_t>(key.key_type)]->num_entries_read.Increment();
  return true;
}

Result<void> StorageDatabase::TryGetData(const StorageKey& key, StorageValue& value) {
  if (!GetData(key, value)) {
    return ResultError();
  } else {
    return ResultOk();
  }
}

// clang-format off
// Generic function to bulk read data from RocksDB. This is currently used
// by GetDataBulk and HasDataBulk,
// The template parameter T is the vector type of the data to be read from the database.
// The template parameter CallbackFunctor is callback function the caller provided.
// The template parameter FoundPredicate is a function used to create the value if the storage value was found.
// The template parameter NotFoundPredicate is a function used to create the value if the storage value was not found.
// clang-format on
template <typename T, typename CallbackFunctor, typename FoundPredicate, typename NotFoundPredicate>
void GetDataBulk(StorageDatabase::RocksDbImpl& rocksdb_impl,
                 BackgroundShardedExecutor& bulk_read_executor, Span<const StorageKey>& keys,
                 std::size_t chunk_size, CallbackFunctor callback, FoundPredicate on_found,
                 NotFoundPredicate on_not_found) {
  if (keys.empty()) {
    // No keys to read.
    return;
  }

  // Determine how many chunks we need to read.
  std::size_t chunks = IntCeilDiv(keys.size(), chunk_size);

  for (std::size_t chunk_index = 0; chunk_index < chunks; ++chunk_index) {
    std::size_t from_key_index = chunk_index * chunk_size;
    std::size_t to_key_index = std::min(from_key_index + chunk_size, keys.size());
    Span<const StorageKey> keys_to_read =
        keys.subspan(from_key_index, to_key_index - from_key_index);
    T values(keys_to_read.size());

    // Lookup the database. This is the same for all keys as they are all the same key type.
    auto* database = rocksdb_impl.GetDatabase(keys[0].key_type).database;

    // Create the bulk data for rocksdb.
    std::vector<rocksdb::Slice> key_slices;
    std::vector<rocksdb::PinnableSlice> value_slices;
    std::vector<rocksdb::Status> statuses;
    key_slices.resize(keys_to_read.size());
    value_slices.resize(keys_to_read.size());
    statuses.resize(keys_to_read.size());
    for (std::size_t i = 0; i < keys_to_read.size(); i++) {
      key_slices[i] = keys_to_read[i].KeyStringView();
      // All keys must have the same key type.
      RELEASE_ASSERT(keys_to_read[i].key_type == keys_to_read[0].key_type);
    }

    // Then run the MultiGet's over the thread pool we have dedicated for bulk reads. This is
    // because MultiGet in our build does not actually run the disk reads asynchronously, so we run
    // multiple MultiGet's over a number of threads.
    bulk_read_executor.ParallelForEachIndex(
        0, keys_to_read.size(), [&](std::size_t from_key_index, std::size_t to_key_index) {
          if (from_key_index == to_key_index) {
            // Nothing to load.
            return;
          }

          // Run the multi-get.
          rocksdb::ReadOptions read_options;
          read_options.timestamp = &kMaximumTimestamp;
          read_options.async_io = true;
          database->MultiGet(read_options, database->DefaultColumnFamily(),
                             to_key_index - from_key_index, &key_slices[from_key_index],
                             &value_slices[from_key_index], &statuses[from_key_index], false);
        });

    for (std::size_t i = 0; i < keys_to_read.size(); i++) {
      if (statuses[i].ok()) {
        // The value existed.
        values[i] = on_found(value_slices[i]);
      } else if (statuses[i].code() == rocksdb::Status::kNotFound) {
        // This key did not exist.
        values[i] = on_not_found(value_slices[i]);
      } else {
        // An error occurred reading the key.
        spdlog::error("Failed to read storage database key: {}", statuses[i].ToString());
        RELEASE_ASSERT(false);
        return;
      }

      // Reset all of the value slices regardless.
      value_slices[i].Reset();
    }

    // Inform the caller of the chunk just read.
    callback(from_key_index, to_key_index, values);
    values.clear();
  }
}

void StorageDatabase::GetDataBulk(
    Span<const StorageKey> keys,
    std::function<void(std::size_t, std::size_t, std::vector<Optional<StorageValue>>&)> callback) {
  ::somnia::GetDataBulk<std::vector<Optional<StorageValue>>>(
      *rocksdb_impl, bulk_read_executor, keys, parameters.local_parameters.max_keys_per_bulk_read,
      [&](std::size_t from_index, std::size_t to_index,
          std::vector<Optional<StorageValue>>& values) {
        // Add the metrics for the read values.
        for (const auto& value : values) {
          if (value) {
            per_key_type_metrics[static_cast<std::size_t>(keys[0].key_type)]
                ->num_bytes_read.Increment(value->size());
            per_key_type_metrics[static_cast<std::size_t>(keys[0].key_type)]
                ->num_entries_read.Increment();
          }
        }

        // Then fire the callback.
        callback(from_index, to_index, values);
      },
      [](const auto& value_slice) { return value_slice.ToString(); },
      [](const auto& value_slice) { return Optional<StorageValue>{}; });
}

void StorageDatabase::GetDataChecked(const StorageKey& key, StorageValue& value) {
  bool result = GetData(key, value);
  RELEASE_ASSERT(result);
}

StorageValue StorageDatabase::GetDataChecked(const StorageKey& key) {
  StorageValue value;
  GetDataChecked(key, value);
  return value;
}

std::string StorageDatabase::GetDatabaseDirectory() {
  return database_directory;
}

void StorageDatabase::ForEachVersionOfData(const StorageKey& key,
                                           FunctionView<bool(const StorageValue&)> on_value) {
  // When you use user-space timestamps, RocksDB keeps around all versions of a key's value, as any
  // read can specify a timestamp which they would like to read the value from.
  //
  // We can use this timestamp to repeatedly read the value from older and older timestamps, until
  // there is no value anymore.
  //
  // Our user-space timestamp is ordered by the RocksDB sequence number, which is placed in the
  // first 8 bytes of the timestamp. We should therefore start reading from the maximum possible
  // sequence number.
  StorageDatabaseTimestamp current_timestamp;
  current_timestamp.sequence_number = std::numeric_limits<std::uint64_t>::max();
  current_timestamp.epoch_number = current_epoch_number;

  // Create a slice which points to this timestamp.
  static_assert(sizeof(current_timestamp) == kTimestampSize);
  rocksdb::Slice current_timestamp_slice{
      ByteSpanToStringView(StaticTypeToByteSpan(current_timestamp))};

  // Then read each value, dropping the current sequence number as we go to read older and older
  // values.
  StorageValue value;
  while (true) {
    std::string read_timestamp_string;
    rocksdb::ReadOptions read_options;
    read_options.timestamp = &current_timestamp_slice;
    auto status =
        rocksdb_impl->GetDatabase(key.key_type)
            .database->Get(read_options, key.KeyStringView(), &value, &read_timestamp_string);

    if (status.code() == rocksdb::Status::kNotFound) {
      // We do not have this key locally from this old of a version. Stop.
      break;
    } else if (!status.ok()) {
      // An error occurred reading the key.
      spdlog::fatal("Failed to read storage database key: {}", status.ToString());
    }

    // We have the key locally. Fire the callback.
    if (!on_value(value)) {
      // The user has decided to stop iterating.
      break;
    }

    // Otherwise find out the timestamp of this key.
    RELEASE_ASSERT(read_timestamp_string.size() == sizeof(StorageDatabaseTimestamp));
    const StorageDatabaseTimestamp& read_timestamp =
        *reinterpret_cast<const StorageDatabaseTimestamp*>(read_timestamp_string.data());

    // And set the next value to read to be one below this sequence number.
    if (read_timestamp.sequence_number == 0) {
      // We are at the very beginning of the database. Stop.
      break;
    }
    current_timestamp.sequence_number = read_timestamp.sequence_number - 1;

    // And update the metrics.
    per_key_type_metrics[static_cast<std::size_t>(key.key_type)]->num_bytes_read.Increment(
        value.size());
    per_key_type_metrics[static_cast<std::size_t>(key.key_type)]->num_entries_read.Increment();
  }
}

bool StorageDatabase::HasData(const StorageKey& key) {
  // Create an iterator to the key to determine if it exists without loading the blob that the key
  // points to.
  rocksdb::ReadOptions read_options;
  read_options.timestamp = &kMaximumTimestamp;
  // This stops the iterator loading in the blobs when we call seek.
  read_options.allow_unprepared_value = true;
  std::unique_ptr<rocksdb::Iterator> iterator{
      rocksdb_impl->GetDatabase(key.key_type).database->NewIterator(read_options)};

  // Seek to the key.
  iterator->Seek(key.KeyStringView());

  // Then determine if this is our key.
  if (iterator->Valid() && iterator->key() == key.KeyStringView()) {
    return true;
  } else {
    return false;
  }
}

void StorageDatabase::HasDataBulk(Span<const StorageKey> keys, Span<std::uint8_t> result_per_key) {
  if (keys.empty()) {
    // There are no keys to check.
    return;
  }

  // Sort the key indices by their RocksDB comparator, so that we are not seeking as far in each
  // iterator.
  RELEASE_ASSERT(keys.size() == result_per_key.size());
  std::vector<std::uint64_t> sorted_indices;
  sorted_indices.reserve(keys.size());
  for (std::size_t i = 0; i < keys.size(); i++) {
    sorted_indices.emplace_back(i);
  }
  std::sort(sorted_indices.begin(), sorted_indices.end(), [&](const auto& a, const auto& b) {
    return somnia_comparator.Compare(keys[a].KeyStringView(), keys[b].KeyStringView()) < 0;
  });

  // All keys must have the same key type.
  for (std::size_t i = 1; i < keys.size(); i++) {
    RELEASE_ASSERT(keys[i].key_type == keys[0].key_type);
  }

  // Then run the read over the bulk read thread pool.
  bulk_read_executor.ParallelForEachIndex(
      0, keys.size(), [&](std::size_t from_key_index, std::size_t to_key_index) {
        // Create an iterator to each key to determine if it exists without loading the blob that
        // the key points to.
        rocksdb::ReadOptions read_options;
        read_options.timestamp = &kMaximumTimestamp;
        // This stops the iterator loading in the blobs when we call seek.
        read_options.allow_unprepared_value = true;
        std::unique_ptr<rocksdb::Iterator> iterator{
            rocksdb_impl->GetDatabase(keys[0].key_type).database->NewIterator(read_options)};

        for (std::size_t i = from_key_index; i < to_key_index; i++) {
          // Load the next key.
          const StorageKey& key = keys[sorted_indices[i]];

          // Seek to the key.
          iterator->Seek(key.KeyStringView());

          // Then determine if this is our key.
          if (iterator->Valid() && iterator->key() == key.KeyStringView()) {
            result_per_key[sorted_indices[i]] = 1;
          } else {
            result_per_key[sorted_indices[i]] = 0;
          }
        }
      });
}

void StorageDatabase::SetData(const StorageKey& key, const StorageValueView& value) {
  // Create the write options.
  rocksdb::WriteOptions write_options;
  write_options.disableWAL = !StorageKeyTypeRequiresReliableWrites(key.key_type);

  REACHABLE("StorageDatabase::SetData");

  // This tells RocksDB to respond with `rocksdb::Status::Incomplete()` when backpressuring
  // instead of blocking the write. This way, the stall shows up in flamegraphs, and recovers with
  // a lower latency than RocksDB, who sleeps for 1ms.
  write_options.no_slowdown = true;

  // Encode the user-space timestamp which contains the current epoch number.
  static thread_local std::string timestamp_buffer;
  LoadCurrentTimestampForDb(key.key_type, timestamp_buffer);
  rocksdb::Slice timestamp(timestamp_buffer);

  // Write the value into the database, yielding the thread if RocksDB is backpressuring.
  while (true) {
    auto status = rocksdb_impl->GetDatabase(key.key_type)
                      .database->Put(write_options, key.KeyStringView(), timestamp, value);
    if (status == rocksdb::Status::Incomplete()) {
      // RocksDB is backpressuring writes. Yield and try again.
      std::this_thread::yield();
    } else if (!status.ok()) {
      spdlog::error("Failed to write storage database key into: {}", status.ToString());
      RELEASE_ASSERT(false);
    } else {
      // The write succeeded.
      break;
    }
  }

  // And count the writes for the metrics.
  per_key_type_metrics[static_cast<std::size_t>(key.key_type)]->num_bytes_written.Increment(
      value.size());
  per_key_type_metrics[static_cast<std::size_t>(key.key_type)]->num_entries_written.Increment();
}

void StorageDatabase::SetData(const StorageKey& key, ByteSpanConst value) {
  SetData(key, ByteSpanToStringView(value));
}

void StorageDatabase::TouchProtocolTemporaryKey(const StorageKey& key) {
  TouchProtocolTemporaryKeys({&key, 1});
}

void StorageDatabase::TouchProtocolTemporaryKeys(Span<const StorageKey> keys) {
  if (keys.empty()) {
    return;
  }

  // Lookup the database. This is the same for all keys as they are all the same key type.
  auto* database = rocksdb_impl->GetDatabase(keys[0].key_type).database;

  // Create the write batch with the size of our user-defined timestamps.
  rocksdb::WriteBatch batch{0, 0, 0, kTimestampSize};

  for (const StorageKey& key : keys) {
    // In order to touch a key, preventing it from being pruned in the pruning flow, we add a
    // special marker entry into the database that signifies that this key was last touched at the
    // current epoch number.
    //
    // This key is then read during compaction (in StorageClassCompactionFilter) whenever a
    // PROTOCOL_TEMPORARY key is being pruned, to determine if it should in fact be pruned.
    RELEASE_ASSERT(key.key_type == keys[0].key_type);
    StorageKey touched_key_marker = key.GetTouchedMarkerKey();

    // Encode the user-space timestamp which contains the current epoch number.
    static thread_local std::string timestamp_buffer;
    LoadCurrentTimestampForDb(key.key_type, timestamp_buffer);
    rocksdb::Slice timestamp(timestamp_buffer);

    // Write the touched key into the batch.
    auto status =
        batch.Put(database->DefaultColumnFamily(), touched_key_marker.KeyStringView(), timestamp,
                  ByteSpanToStringView(smash::SerialiseToBuffer(current_epoch_number.load())));
    RELEASE_ASSERT(status.ok());
  }

  // And then flush the batch.
  rocksdb::WriteOptions write_options;
  write_options.disableWAL = !StorageKeyTypeRequiresReliableWrites(keys[0].key_type);
  auto status = database->Write(write_options, &batch);
  if (!status.ok()) {
    spdlog::error("Failed to write storage database touched key batch into: {}", status.ToString());
    RELEASE_ASSERT(false);
  }
}

void StorageDatabase::EpochFinished(EpochNumber epoch_number, Hash final_ledger_block_hash) {
  TIMED_BLOCK(storage_database_epoch_finished)
  spdlog::info("StorageDatabase finished epoch {} with block {}", epoch_number,
               final_ledger_block_hash);

  // Move to the next epoch.
  current_epoch_number = epoch_number + 1;

  // When we add data to the storage database, we write most keys to the WAL, but for HISTORY
  // keys, which are high throughput and fully recoverable by replaying an epoch, we skip writing
  // to the WAL. We are able to skip these because if the node crashes and restarts, it will
  // replay from the start of that epoch, writing that state back into the database.
  //
  // However, we need to make sure that, in the case of a node crash (and a quick enough restart),
  // it does in fact play back any missed epochs. To do this, we flush all data to disk after an
  // epoch finishes, and strictly afterwards write a key which dictates the "last flushed epoch
  // number", along with the final block hash of that epoch. When the node starts, it can use that
  // key to decide which epoch and block to start from (this happens in the BootstrapActor).
  FlushAllInMemoryData();

  // After flushing the memory, we store the committed epoch data, with the final ledger block hash
  // as an internal key.
  EpochData epoch_data;
  epoch_data.final_ledger_block_hash = final_ledger_block_hash;

  // Then set the epoch data.
  SetSmashData(StorageKey::KeyFromInt(StorageKeyType::INTERNAL_EPOCH_DATA, epoch_number),
               epoch_data);

  if (parameters.local_parameters.backup_directory &&
      (epoch_number % parameters.local_parameters.backup_epoch_interval) == 0) {
    // We need to create a backup this epoch.
    CreateBackup();
  }
}

Optional<Hash> StorageDatabase::GetFinalLedgerBlockHashInFinishedEpoch(EpochNumber epoch_number) {
  Optional<EpochData> epoch_data = GetSmashData<EpochData>(
      StorageKey::KeyFromInt(StorageKeyType::INTERNAL_EPOCH_DATA, epoch_number));
  if (epoch_data) {
    return epoch_data->final_ledger_block_hash;
  } else {
    return std::nullopt;
  }
}

bool StorageDatabase::CreateStorageArchive(
    std::vector<StorageKey> storage_keys, const std::string& output_file_path,
    const std::vector<std::pair<StorageKey, StorageValue>>& additional_entries) {
  // We encode a storage key and storage value one after another, and ZSTD compress the result.
  FileWriter file_writer{output_file_path};

  auto add_key_value = [](smash::SmashEncoder& encoder, ZstdCompression& compressor,
                          std::vector<std::uint8_t>& compressed_data, const StorageKey& key,
                          const StorageValue& value, bool last_key = false) {
    // Encode the key followed by the value.
    encoder.Reset();
    encoder.Write(key);
    encoder.Write(value);

    // Compress the value into ZSTD.
    compressed_data.clear();
    // This is creating a frame per thread.  Once we are at the last
    // key, we need to close the frame.
    compressor.Compress(encoder.GetBuffer(), compressed_data,
                        last_key ? ZstdCompression::EndDirective::kEnd
                                 : ZstdCompression::EndDirective::kFlush);
  };

  // Sort the keys by their key type, so we can bulk read them.
  std::unordered_map<StorageKeyType, std::vector<StorageKey>> sorted_keys;
  for (StorageKey& storage_key : storage_keys) {
    auto it = sorted_keys.find(storage_key.key_type);
    if (it == sorted_keys.end()) {
      sorted_keys.emplace(storage_key.key_type, std::vector<StorageKey>());
      sorted_keys[storage_key.key_type].reserve(storage_keys.size());
    }
    sorted_keys[storage_key.key_type].emplace_back(std::move(storage_key));
  }

  for (auto& [key_type, keys] : sorted_keys) {
    bool missing_key = false;
    // Read the keys in bulk.  This is spread across a thread pool.
    GetDataBulk(keys,
                [&](std::size_t from_index, std::size_t /*to_index*/,
                    std::vector<Optional<StorageValue>>& storage_values) {
                  if (missing_key) {
                    // We are locally missing this value so should delete the file and return false.
                    return;
                  }

                  std::vector<std::vector<std::uint8_t>> compressed_data(storage_values.size());
                  // Perform the compression in parallel as well.
                  bulk_read_executor.ParallelForEachIndex(
                      0, storage_values.size(),
                      [&](std::size_t from_key_index, std::size_t to_key_index) {
                        smash::SmashEncoder the_encoder;
                        ZstdCompression compressor{ZstdCompression::Mode::kStreaming, {}};
                        for (std::size_t j = from_key_index; j < to_key_index; ++j) {
                          // The clear the data, this will be used to verify that we have the
                          // data
                          compressed_data[j].clear();

                          if (!storage_values[j]) {
                            // We are locally missing this value so should delete the file and
                            // return false.
                            missing_key = true;
                            return;
                          }

                          const StorageKey& key = keys[j + from_index];
                          const StorageValue& value = *storage_values[j];
                          add_key_value(the_encoder, compressor, compressed_data[j], key, value,
                                        j + 1 == to_key_index);
                        }
                      });

                  // This is a shortcut given that the thread pool may have already found a missing
                  // storage value.
                  if (missing_key) {
                    return;
                  }

                  // Then write the compressed data to the file.
                  for (std::size_t j = 0; j < storage_values.size(); ++j) {
                    const std::vector<std::uint8_t>& compressed = compressed_data[j];
                    // This is the same as missing a storage value.
                    if (compressed.empty()) {
                      missing_key = true;
                      return;
                    }
                    file_writer.AddStaticType<std::uint64_t>(compressed.size());
                    file_writer.AddData(compressed);
                  }
                });

    if (missing_key) {
      // We are locally missing some value(s) so should delete the file and return
      // false.
      DeleteFileOrDirectory(output_file_path);
      return false;
    }
  }

  // Then add any additional entries.
  std::vector<std::vector<std::uint8_t>> compressed_data(additional_entries.size());
  bulk_read_executor.ParallelForEachIndex(
      0, additional_entries.size(), [&](std::size_t from_key_index, std::size_t to_key_index) {
        smash::SmashEncoder the_encoder;
        ZstdCompression compressor{ZstdCompression::Mode::kStreaming, {}};
        for (std::size_t j = from_key_index; j < to_key_index; ++j) {
          const StorageKey& key = additional_entries[j].first;
          const StorageValue& value = additional_entries[j].second;
          add_key_value(the_encoder, compressor, compressed_data[j], key, value,
                        j + 1 == to_key_index);
        }
      });
  for (std::size_t i = 0; i < compressed_data.size(); ++i) {
    const std::vector<std::uint8_t>& compressed = compressed_data[i];
    file_writer.AddStaticType<std::uint64_t>(compressed.size());
    file_writer.AddData(compressed);
    compressed_data[i].clear();
  }
  compressed_data.clear();

  return true;
}

bool StorageDatabase::LoadStorageArchive(const std::string& archive_file_path) {
  // Load the file.
  FileReader file_reader{archive_file_path};

  // And read the keys and values, each pair ZSTD compressed then prefixed by its encoded size.
  ZstdCompression decompressor{ZstdCompression::Mode::kStreaming, {}};
  std::vector<std::uint8_t> compressed_data;
  std::vector<std::uint8_t> decompressed_data;
  std::size_t num_added_keys = 0;
  std::size_t num_processed_keys = 0;
  MonotonicClock::time_point next_log_time = MonotonicClock::now() + std::chrono::seconds(5);
  while (file_reader.HasMoreData()) {
    // Read the next pair encoded size.
    std::uint64_t encoded_size;
    if (!file_reader.ReadStaticType(encoded_size)) {
      return false;
    }

    if (file_reader.GetBytesRemaining() < encoded_size) {
      // There is not enough bytes remaining.
      return false;
    }

    // Read the compressed data.
    compressed_data.resize(encoded_size);
    RELEASE_ASSERT(file_reader.ReadSizedData(compressed_data));

    // Then decompress the data.
    decompressed_data.clear();
    if (!decompressor.Decompress(compressed_data, decompressed_data, 1ull * 1024 * 1024 * 1024)) {
      // The compressed format is incorrect.
      return false;
    }

    // Then deserialise the storage key and storage value.
    smash::SmashDecoder decoder{decompressed_data};
    StorageKey key;
    StorageValue value;
    if (!decoder.TryRead(key) || !decoder.TryRead(value)) {
      return false;
    }
    num_processed_keys++;

    // Log out a status report, as these can take a long time to load.
    if (MonotonicClock::now() >= next_log_time) {
      spdlog::info("StorageDatabase adding storage archive {}: {} keys processed, {} keys added",
                   archive_file_path, num_processed_keys, num_added_keys);
      next_log_time = MonotonicClock::now() + std::chrono::seconds(5);
    }

    if (HasData(key)) {
      // We already have this key, skip.
      continue;
    }

    if (parameters.local_parameters.validate_storage_archives) {
      // And validate the value.
      if (!validators.count(key.key_type)) {
        spdlog::warn("Validator missing for key type {}. Skipping.", key.key_type);
        continue;
      }
      StorageDatabaseValidator& validator = *validators.at(key.key_type);
      if (!validator.ValidateValue(key, value)) {
        spdlog::warn("Storage database received invalid key {} in storage archive", key);
        return false;
      }
    }

    // The value is valid. Add the value.
    SetData(key, value);
    num_added_keys++;
  }

  spdlog::info(
      "Storage database successfully loaded storage archive with {} keys, adding {} locally.",
      num_processed_keys, num_added_keys);
  return true;
}

void StorageDatabase::RequestStorageArchive(const std::string& archive_folder,
                                            const Hash& archive_hash, bool count_failure) {
  if (storage_archive_source) {
    storage_archive_source->RequestArchive(
        archive_folder, archive_hash, count_failure,
        [this, archive_folder, archive_hash](std::string file_path) {
          // This archive has been downloaded, try and load it into the storage database.
          if (!LoadStorageArchive(file_path)) {
            spdlog::warn("Loading storage archive {}/{} into the storage database failed.",
                         archive_folder, archive_hash);
          }
        });
  }
}

bool StorageDatabase::IsStorageArchiveRequestInFlight(const std::string& archive_folder,
                                                      const Hash& archive_hash) {
  return storage_archive_source &&
      storage_archive_source->IsRequestInFlight(archive_folder, archive_hash);
}

std::uint64_t StorageDatabase::GetNumInFlightStorageArchiveRequests() const {
  return storage_archive_source ? storage_archive_source->GetNumInFlightRequests() : 0;
}

std::uint64_t StorageDatabase::GetNumStorageArchiveRequestFailures() const {
  return storage_archive_source && storage_archive_source->GetNumRequestFailures();
}

void StorageDatabase::FlushAllInMemoryData() {
  std::vector<StorageKeyType> storage_key_types_to_flush;
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    if (StorageKeyTypeRequiresReliableWrites(storage_key_type)) {
      // We only need to flush the key types which do not write to the WAL, as that is the only data
      // which will be lost if the process ends now. Forcing a flush does impact performance (e.g.
      // recently written data will now need to be read from disk), so we choose to avoid this where
      // possible.
      return;
    }

    storage_key_types_to_flush.emplace_back(storage_key_type);
  });
  FlushInMemoryData(storage_key_types_to_flush);
}

void StorageDatabase::FlushInMemoryData(const std::vector<StorageKeyType>& storage_key_types) {
  // Run the flush of each database in parallel, as each flush calls an fsync on the disk data.
  ParallelForEachOnNewThreads(storage_key_types.size(), [&](std::size_t index) {
    StorageKeyType storage_key_type = storage_key_types[index];
    auto& database = rocksdb_impl->GetDatabase(storage_key_type);

    rocksdb::FlushOptions flush_options;
    flush_options.wait = parameters.local_parameters.wait_for_in_memory_flushes;
    auto status = database.database->Flush(flush_options);
    if (!status.ok()) {
      spdlog::error("Failed to flush storage database key {}: {}", storage_key_type,
                    status.ToString());
      RELEASE_ASSERT(false);
    }
  });
}

void StorageDatabase::ForceFullCompaction() {
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    auto& database = rocksdb_impl->GetDatabase(storage_key_type);
    rocksdb::CompactRangeOptions compaction_options;
    compaction_options.bottommost_level_compaction = rocksdb::BottommostLevelCompaction::kForce;
    auto status = database.database->CompactRange(compaction_options, nullptr, nullptr);
    RELEASE_ASSERT(status.ok());
  });
}

std::uint64_t StorageDatabase::GetActiveDatabaseSizeOnDisk(StorageKeyType storage_key_type) {
  auto& database = rocksdb_impl->GetDatabase(storage_key_type);

  // Find the total size of the database on disk by adding the SST files and the blob files.
  rocksdb::ColumnFamilyMetaData metadata;
  database.database->GetColumnFamilyMetaData(&metadata);

  // Add the blob files.
  uint64_t total_database_size = 0;
  for (const auto& blob_file : metadata.blob_files) {
    total_database_size += blob_file.total_blob_bytes;
  }

  // Add the SST files.
  for (const auto& level : metadata.levels) {
    for (const auto& file : level.files) {
      total_database_size += file.size;
    }
  }

  return total_database_size;
}

void StorageDatabase::MaybePruneDatabase() {
  // Find the total size of the database on disk, across all storage key types.
  std::uint64_t total_database_size = 0;
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    std::size_t disk_size = GetActiveDatabaseSizeOnDisk(storage_key_type);
    kDatabaseDiskSize.Get(storage_key_type).Set(disk_size);
    total_database_size += disk_size;
  });

  if (parameters.local_parameters.target_database_size_bytes == 0) {
    // We have disabled pruning.
    return;
  }

  if (total_database_size <= parameters.local_parameters.target_database_size_bytes) {
    // The database is under the target size, so nothing more to prune.
    return;
  }

  spdlog::info(
      "Storage database has size {}, over the limit of {}. Attempting to prune SST files to "
      "under this limit.",
      total_database_size, parameters.local_parameters.target_database_size_bytes);

  // Pause all background compaction across all databases, to avoid race conditions between
  // collecting the deletable SST files and deleting them. This is resumed after each iteration.
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    auto& database = rocksdb_impl->GetDatabase(storage_key_type);
    auto status = database.database->PauseBackgroundWork();
    if (!status.ok()) {
      spdlog::fatal("Failed to pause compaction on database {}: {}", storage_key_type,
                    status.ToString());
    }
  });

  // Collect all deletable SST files across all databases.
  struct DeletableSSTFile {
    StorageKeyType storage_key_type;
    std::uint64_t file_creation_time;
    std::string file_name;
    std::string full_file_path;
    std::uint64_t file_size;
  };
  std::vector<DeletableSSTFile> deletable_sst_files;
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    StorageClass storage_class = GetStorageClassOfKeyType(storage_key_type);
    if (storage_class == StorageClass::PROTOCOL_PERMANENT) {
      // We can never prune PROTOCOL_PERMANENT data.
      return;
    }

    if (storage_class == StorageClass::LOCAL_PERMANENT) {
      // We can never prune LOCAL_PERMANENT data, as it is managed manually.
      return;
    }

    // Load the table properties of this database, which collects the current SST files and their
    // timestamps.
    auto& database = rocksdb_impl->GetDatabase(storage_key_type);
    rocksdb::TablePropertiesCollection table_properties_collection;
    database.database->GetPropertiesOfAllTables(database.database->DefaultColumnFamily(),
                                                &table_properties_collection);

    // Then load the live files metadata, which tells us which level each SST file is in.
    std::vector<rocksdb::LiveFileMetaData> live_file_metadata;
    database.database->GetLiveFilesMetaData(&live_file_metadata);

    // Use these files to find the last rocksdb level.
    int last_level = 0;
    for (const rocksdb::LiveFileMetaData& sst_file : live_file_metadata) {
      last_level = std::max(last_level, sst_file.level);
    }

    // Then go through each SST file, adding the files on the bottom level that are not currently
    // undergoing compaction.
    for (const rocksdb::LiveFileMetaData& sst_file : live_file_metadata) {
      // Determine if this file is in the last level. We can only prune last level SST files.
      if (sst_file.level != last_level) {
        continue;
      }

      // Calculate the full SST file path.
      std::string full_path = sst_file.directory + sst_file.name;

      // Look this up in the properties map, which should exist, but there could technically be a
      // compaction race condition here.
      if (!table_properties_collection.contains(full_path)) {
        spdlog::warn("Skipping SST file {} which is not in properties collection.", full_path);
        continue;
      }
      const rocksdb::TableProperties& sst_properties = *table_properties_collection.at(full_path);

      // Load the maximum user-defined timestamp. These are placed in well known property names in
      // RocksDB.
      RELEASE_ASSERT(sst_properties.user_collected_properties.contains("rocksdb.timestamp_max"));
      const std::string& timestamp_max_string =
          sst_properties.user_collected_properties.at("rocksdb.timestamp_max");
      RELEASE_ASSERT(timestamp_max_string.size() == kTimestampSize);
      const StorageDatabaseTimestamp& timestamp_max =
          *reinterpret_cast<const StorageDatabaseTimestamp*>(timestamp_max_string.data());

      // Then find the maximum epoch number of any key in this SST file.
      EpochNumber maximum_epoch_number = timestamp_max.epoch_number;

      // Then see if this means we cannot prune this SST file.
      if (storage_class == StorageClass::PROTOCOL_TEMPORARY &&
          maximum_epoch_number +
                  parameters.protocol_parameters.protocol_temporary_min_age_in_epochs >=
              current_epoch_number) {
        // This SST file contains keys we must keep.
        continue;
      }

      // We are allowed to prune this file. Add it as a candidate.
      DeletableSSTFile file;
      file.file_name = sst_file.name;
      file.full_file_path = full_path;
      file.file_creation_time = sst_properties.file_creation_time;
      file.storage_key_type = storage_key_type;
      file.file_size = sst_file.size;
      deletable_sst_files.emplace_back(file);
    }
  });
  spdlog::info("StorageDatabase found {} prunable SST files.", deletable_sst_files.size());

  // Then sort the files by their creation time, as we prune the oldest SST files first.
  std::sort(deletable_sst_files.begin(), deletable_sst_files.end(),
            [](const DeletableSSTFile& a, const DeletableSSTFile& b) {
              return a.file_creation_time < b.file_creation_time;
            });

  // Then try and delete SST files until we have likely pruned to under the limit. We limit the
  // number of files we delete each tick to not starve the tick.
  RELEASE_ASSERT(total_database_size >= parameters.local_parameters.target_database_size_bytes);
  std::uint64_t target_bytes_to_delete =
      total_database_size - parameters.local_parameters.target_database_size_bytes;
  std::uint64_t bytes_deleted_so_far = 0;
  for (std::size_t file_index = 0; file_index < deletable_sst_files.size() &&
       file_index < parameters.local_parameters.max_storage_database_sst_files_pruned_per_tick;
       file_index++) {
    const DeletableSSTFile& file = deletable_sst_files[file_index];
    auto& database = rocksdb_impl->GetDatabase(file.storage_key_type);
    if (bytes_deleted_so_far >= target_bytes_to_delete) {
      // We have deleted enough. Stop.
      break;
    }

    // Before the SST file gets deleted, we scan through the file to determine if any of the
    // deleted keys have been "touched" newer than the allowed epoch. In this case, we re-set the
    // touched key into the database. We only need to do this for PROTOCOL_TEMPORARY data, as that
    // is the only data which we are required to keep based on the epoch.
    //
    // We need to do this before we delete the SST file, so that we can still read the values. We
    // can't use the values from the `SstFileReader` as they may be blob pointers, and the
    // `SstFileReader` does not support resolving those.
    if (GetStorageClassOfKeyType(file.storage_key_type) == StorageClass::PROTOCOL_TEMPORARY) {
      rocksdb::SstFileReader sst_reader{database.database->GetOptions()};
      auto status = sst_reader.Open(file.full_file_path);
      if (!status.ok()) {
        // This SST file could not be opened, most likely as it has been deleted automatically by
        // RocksDB between being added to the set of deletable files and now. Skip to the next
        // file.
        spdlog::info("StorageDatabase failed to open SST file reader for {}, trying next file. {}",
                     file.full_file_path, status.ToString());
        continue;
      }
      rocksdb::ReadOptions iterator_options;
      iterator_options.timestamp = &kMaximumTimestamp;
      std::unique_ptr<rocksdb::Iterator> sst_iterator{sst_reader.NewIterator(iterator_options)};
      for (sst_iterator->SeekToFirst(); sst_iterator->Valid(); sst_iterator->Next()) {
        // Load the storage key and timestamp.
        RELEASE_ASSERT(sst_iterator->key().size() == sizeof(StorageKey));
        const StorageKey& storage_key =
            *reinterpret_cast<const StorageKey*>(sst_iterator->key().data());
        RELEASE_ASSERT(sst_iterator->timestamp().size() == sizeof(StorageDatabaseTimestamp));
        const StorageDatabaseTimestamp& storage_timestamp =
            *reinterpret_cast<const StorageDatabaseTimestamp*>(sst_iterator->timestamp().data());

        if (storage_key.IsTouchedMarkerKey()) {
          // This key is itself a touched marker key, so it can be pruned.
          continue;
        }

        // Otherwise, look for a touched marker key for this storage key in the database.
        StorageKey touched_marker_key = storage_key.GetTouchedMarkerKey();
        EpochNumber last_touched_epoch_number;
        if (!GetSmashData(touched_marker_key, last_touched_epoch_number)) {
          // This key has not been touched, so we can prune it.
          continue;
        }

        if (last_touched_epoch_number +
                parameters.protocol_parameters.protocol_temporary_min_age_in_epochs <
            current_epoch_number) {
          // This key has been touched a long enough time ago, so we can prune it.
          continue;
        }

        // This key cannot yet be pruned, but we are removing this entire SST file. We need to
        // ensure the current value remains in the database, so we lookup the current value of
        // this exact version of this key, and re-add that to the database in the memtable. We
        // cannot use `sst_iterator->value()` as that does not resolve blob pointers.
        rocksdb::ReadOptions read_options;
        rocksdb::Slice storage_timestamp_slice{reinterpret_cast<const char*>(&storage_timestamp),
                                               sizeof(StorageDatabaseTimestamp)};
        read_options.timestamp = &storage_timestamp_slice;
        StorageValue value;
        status = database.database->Get(read_options, storage_key.KeyStringView(), &value);
        // This must succeed as this SST is still in the database.
        if (!status.ok()) {
          // An error occurred reading the key.
          spdlog::fatal("Failed to read storage database key {} during pruning: {}", storage_key,
                        status.ToString());
        }

        // Then write this value, with the same timestamp, back into the database.
        rocksdb::WriteOptions write_options;
        // We have paused background work during the prune, meaning the current memtables cannot
        // be flushed. If we completely fill up the current memtables, this Put would then block,
        // as its trying to add to a memtable that is too large but cannot be flushed. In this
        // case, we ask RocksDB to fail the write instead of blocking, and we cancel this prune
        // for a later time when the memtable is not full.
        write_options.no_slowdown = true;
        status = database.database->Put(write_options, storage_key.KeyStringView(),
                                        storage_timestamp_slice, value);
        if (!status.ok()) {
          if (status == rocksdb::Status::Incomplete()) {
            // The condition described above has occured. Stop the prune and wait for a later time
            // when the memtable is not full. Resume background work and then exit.
            spdlog::warn("StorageDatabase cancelling prune due to full memtable.");
            ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
              auto& database = rocksdb_impl->GetDatabase(storage_key_type);
              auto status = database.database->ContinueBackgroundWork();
              if (!status.ok()) {
                spdlog::fatal("Failed to resume compaction on database {}: {}", storage_key_type,
                              status.ToString());
              }
            });
            return;
          }

          // An error occurred reading the key.
          spdlog::fatal("Failed to write storage database key {} during pruning: {}", storage_key,
                        status.ToString());
        }
      }
    }

    // Then try and delete the file. This will only succeed if the file is not currently
    // undergoing compaction, and is on the lowest level.
    auto status = database.database->DeleteFile(file.file_name);
    if (!status.ok()) {
      // The deletion failed, so we should try the next file.
      spdlog::info("StorageDatabase failed to delete SST file {}, trying next file. {}",
                   file.full_file_path, status.ToString());
      continue;
    }

    // The deletion succeeded.
    bytes_deleted_so_far += file.file_size;
    spdlog::info(
        "StorageDatabase successfully deleted SST file {} in {}. We have now deleted {} bytes "
        "out of target {}.",
        file.full_file_path, file.storage_key_type, bytes_deleted_so_far, target_bytes_to_delete);
  }

  // Then resume the background compactions for all databases.
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    auto& database = rocksdb_impl->GetDatabase(storage_key_type);
    auto status = database.database->ContinueBackgroundWork();
    if (!status.ok()) {
      spdlog::fatal("Failed to resume compaction on database {}: {}", storage_key_type,
                    status.ToString());
    }
  });
}

void StorageDatabase::OpenDatabases() {
  spdlog::info("Opening storage database at {}/db", database_directory);

  // Create the rocksdb PIMPL struct.
  rocksdb_impl = std::make_unique<RocksDbImpl>();

  // We share the same cache across blocks and blobs from all instances.
  rocksdb_impl->cache = rocksdb::NewLRUCache(parameters.local_parameters.cache_size_bytes);

  // Open the database for each key type. This can be done in parallel.
  std::vector<std::thread> open_db_threads;
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    open_db_threads.emplace_back([this, storage_key_type] {
      rocksdb_impl->databases_per_key_type[static_cast<std::size_t>(storage_key_type)].emplace();
      OpenDatabase(storage_key_type);
    });
  });
  for (auto& thread : open_db_threads) {
    thread.join();
  }

  REACHABLE("StorageDatabase::OpenDatabases");
}

void StorageDatabase::OpenDatabase(StorageKeyType storage_key_type) {
  // Setup the database options.
  rocksdb::Options options;
  options.create_if_missing = true;

  // Add the statistics.
  options.statistics = rocksdb_impl->statistics;

  // We do not use rocksDB snapshots so can enable unordered writes for higher write
  // throughput.
  options.unordered_write = true;

  if (StorageKeyTypeShouldUseHighThroughputMemtable(storage_key_type)) {
    // These are high-throughput storage keys, and they are only written by a single core.
    //
    // In order to support a higher write throughput, we use a hash-map based memtable. This is
    // much faster, but does not support lock-free concurrent writes, which is why we don't apply
    // this to every key type.
    options.memtable_factory.reset(rocksdb::NewHashLinkListRepFactory(1000000));
    options.allow_concurrent_memtable_write = false;
    options.enable_pipelined_write = false;
    options.unordered_write = false;
    options.prefix_extractor.reset(rocksdb::NewCappedPrefixTransform(sizeof(StorageKey)));
  }

  // This is the size of each memtable, and therefore each uncompressed level 0 SST
  // file.
  options.write_buffer_size = 128ull * 1024 * 1024;
  // We allow 1GB of memtables to be kept in memory, as data is often read immediately after
  // writing, so this is the most effective cache for our data.
  options.max_write_buffer_number = 8;

  // Allow L0 to L1 compactions and flushes to run in parallel.
  options.max_subcompactions = 4;
  options.max_background_compactions = 4;
  options.max_background_flushes = 4;

  // Setup user-space timestamps.
  options.comparator = &somnia_comparator;

  // Prepopulate the blob cache when we flush data, assuming it will be read soon.
  options.prepopulate_blob_cache = rocksdb::PrepopulateBlobCache::kFlushOnly;

  // We use BlobDB, which stores the actual values in separate blob files. This means we are not
  // re-writing large entries when we do compaction.
  options.enable_blob_files = true;

  // Only entries above this size will be placed into separate blobs.
  options.min_blob_size = 128;

  // Enable garbage collection of blobs, which compacts blob files which contain a lot of
  // expired keys.
  options.enable_blob_garbage_collection = true;

  // We have patched RocksDB to not run blob GC during standard compaction, as we run and prune
  // blobs ourselves. We do however still want to clean up blob files which have a lot of garbage,
  // so we configure the garbage collection parameters to force a blob file to be GCed if its
  // garbage exceeds 70%.
  options.blob_garbage_collection_age_cutoff = 1.0;
  options.blob_garbage_collection_force_threshold = 0.70;

  // Set the blob cache, shared with all instances.
  options.blob_cache = rocksdb_impl->cache;

  if (parameters.local_parameters.enable_compression) {
    // Compress only the blobs with ZSTD, as the keys are mainly hashes.
    options.compression = rocksdb::kNoCompression;
    options.blob_compression_type = rocksdb::kZSTD;

    // Use four threads to flush data, as that can be expensive when compressing a high
    // throughput.
    options.env->SetBackgroundThreads(4, rocksdb::Env::Priority::HIGH);
  } else {
    // Do not compress blobs or blocks.
    options.compression = rocksdb::kNoCompression;
    options.blob_compression_type = rocksdb::kNoCompression;
  }

  // Setup the block cache.
  rocksdb::BlockBasedTableOptions table_options;
  table_options.prepopulate_block_cache =
      rocksdb::BlockBasedTableOptions::PrepopulateBlockCache::kFlushOnly;
  table_options.block_cache = rocksdb_impl->cache;
  options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table_options));

  // Open the database.
  std::string in_database_directory = fmt::format("{}/db/{}", database_directory, storage_key_type);
  CreateDirectoryIfNotExists(in_database_directory);
  rocksdb::Status status;
  auto& database = rocksdb_impl->GetDatabase(storage_key_type);
  if (read_only) {
    // RocksDB read-only databases will load the given database by loading the MANIFEST, and then
    // loading each SST file. If it is loading a database which is currently changing or undergoing
    // compaction, there is a race condition where it will load the MANIFEST, then fail to load one
    // of the SST files as it has been deleted by the primary due to a compaction. This comes out as
    // a "corruption" error. If this happens, the only thing we can do is wait and try again, which
    // is what we do here, up to a limit.
    //
    // We set `max_open_files` to -1 to force the read-only database to open all SST files up front,
    // which "forces" this race condition to happen at open time, allowing us to retry. If the
    // primary deletes an SST file while this read-only database is open, the read-only database
    // will still be able to access the file as it has it open.
    options.max_open_files = -1;
    for (std::size_t retry_index = 0; retry_index < 10; retry_index++) {
      // Try and open the database as read-only.
      status = rocksdb::DB::OpenForReadOnly(options, in_database_directory, &database.database);

      if (status.code() == rocksdb::Status::kCorruption) {
        // This is the failure case mentioned above. Sleep and retry.
        auto retry_duration = std::chrono::seconds(1ull << retry_index);
        spdlog::info(
            "Failed to open read-only RocksDB database due to deleted SST files, retrying again "
            "after {}. Rocks error: {}",
            retry_duration, status.ToString());
        std::this_thread::sleep_for(retry_duration);
        continue;
      }

      if (!status.ok()) {
        spdlog::fatal("Failed to open RocksDB database with error {}", status.ToString());
      }

      // The open was successful.
      break;
    }
  } else {
    status = rocksdb::DB::Open(options, in_database_directory, &database.database);
  }

  // This must succeed.
  if (!status.ok()) {
    spdlog::fatal("Opening the storage database failed: {}", status.ToString());
  }

  if (parameters.local_parameters.backup_directory) {
    // Open the backup engine.
    std::string backup_directory =
        fmt::format("{}/{}", *parameters.local_parameters.backup_directory, storage_key_type);
    CreateDirectoryIfNotExists(backup_directory);
    spdlog::info(
        "Storage database opening backup directory at {}, and will create a backup every {} "
        "epochs.",
        backup_directory, parameters.local_parameters.backup_epoch_interval);

    // The RocksDB backup engine requires access to the user comparator via the "object registry",
    // which we provide here.
    rocksdb::ObjectRegistry::Default()->AddLibrary(
        "somnia",
        [](rocksdb::ObjectLibrary& library, const std::string&) {
          library.AddFactory<StorageDatabaseTimestampComparator>(
              "somnia.StorageDatabaseTimestampComparator",
              [](const auto& name, const auto*,
                 const auto*) -> StorageDatabaseTimestampComparator* {
                RELEASE_ASSERT(name == "somnia.StorageDatabaseTimestampComparator");
                return &somnia_comparator;
              });
          return 1;
        },
        "");

    rocksdb::BackupEngineOptions backup_engine_options(backup_directory);
    status = rocksdb::BackupEngine::Open(backup_engine_options, rocksdb::Env::Default(),
                                         &database.backup_engine);
    if (!status.ok()) {
      spdlog::fatal("Opening the storage database backup engine failed: {}", status.ToString());
    }
  }
}

void StorageDatabase::CreateBackup() {
  // Create a backup on each database. We run this on a dedicated background thread as it can take
  // a long time and we don't want to block the tick.
  //
  // If there is already a backup in progress, don't start another one.
  if (backup_in_progress) {
    spdlog::info("StorageDatabase skipping backup due to another backup currently in progress.");
    return;
  }

  // Reset the existing backup thread.
  backup_thread.reset();

  // Then start a new backup on a new background thread.
  backup_in_progress = true;
  backup_thread = std::make_unique<BackgroundThread>("store_backup", [this](IsRunningFlag&) {
    ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
      if (!StorageKeyTypeRequiresBackups(storage_key_type)) {
        spdlog::info("Storage database skipping backup for {} as it is not required.",
                     storage_key_type);
        return;
      }

      spdlog::info("Storage database creating backup for {}", storage_key_type);
      rocksdb::CreateBackupOptions create_backup_options;
      // Flush all data before our backups are created, as we sometimes don't write to the
      // write-ahead-log.
      create_backup_options.flush_before_backup = true;

      // Create the backup.
      rocksdb::BackupID backup_id;
      auto& database = rocksdb_impl->GetDatabase(storage_key_type);
      rocksdb::Status status = database.backup_engine->CreateNewBackup(
          create_backup_options, database.database, &backup_id);
      if (!status.ok()) {
        spdlog::fatal("Storage database failed to create backup: {}", status.ToString());
      }

      spdlog::info("Storage database created backup for {}: {}", storage_key_type, backup_id);
    });
    backup_in_progress = false;
  });
}

void StorageDatabase::RestoreStorageDatabaseFromBackup(const std::string& backup_directory,
                                                       const std::string& target_directory) {
  if (PathExists(target_directory)) {
    spdlog::fatal("Refusing to restore storage database backup into {} as it already exists.",
                  target_directory);
  }

  spdlog::info("Restoring latest storage database backup from {} into {}.", backup_directory,
               target_directory);
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    if (!StorageKeyTypeRequiresBackups(storage_key_type)) {
      spdlog::info("Storage database skipping restore for {} as its backup is not required.",
                   storage_key_type);
      return;
    }

    // Find the RocksDB paths for this storage key type.
    std::string storage_key_type_backup_directory =
        fmt::format("{}/{}", backup_directory, storage_key_type);
    std::string storage_key_type_target_directory =
        fmt::format("{}/db/{}", target_directory, storage_key_type);
    spdlog::info("Restoring RocksDB backup from {} into {}.", storage_key_type_backup_directory,
                 storage_key_type_target_directory);
    CreateDirectoryIfNotExists(storage_key_type_target_directory);

    // Then run the restore.
    rocksdb::BackupEngineReadOnly* backup_engine;
    rocksdb::Status status = rocksdb::BackupEngineReadOnly::Open(
        rocksdb::Env::Default(), rocksdb::BackupEngineOptions(storage_key_type_backup_directory),
        &backup_engine);
    if (!status.ok()) {
      spdlog::fatal("Failed to open backup engine for {}. This is fatal.", storage_key_type);
    }
    status = backup_engine->RestoreDBFromLatestBackup(storage_key_type_target_directory,
                                                      storage_key_type_target_directory);
    if (!status.ok()) {
      spdlog::fatal("Failed to restore backup for {}. This is fatal.", storage_key_type);
    }
    delete backup_engine;
  });
  spdlog::info("Restored latest storage database backup from {} into {}.", backup_directory,
               target_directory);
}

void StorageDatabase::LoadCurrentTimestampForDb(StorageKeyType key_type,
                                                std::string& timestamp_buffer) {
  rocksdb::DB& db = *rocksdb_impl->GetDatabase(key_type).database;

  StorageDatabaseTimestamp timestamp;
  timestamp.sequence_number = db.GetLatestSequenceNumber();
  timestamp.epoch_number = current_epoch_number;

  timestamp_buffer.resize(sizeof(StorageDatabaseTimestamp));
  memcpy(timestamp_buffer.data(), &timestamp, sizeof(StorageDatabaseTimestamp));
}

StorageDatabase::PerKeyTypeMetrics::PerKeyTypeMetrics(StorageKeyType key_type)
: num_bytes_read{"storage_database_num_bytes_read",
                 MetricLabels{{"type", fmt::format("{}", key_type)}}}
, num_entries_read{"storage_database_num_entries_read",
                   MetricLabels{{"type", fmt::format("{}", key_type)}}}
, num_bytes_written{"storage_database_num_bytes_written",
                    MetricLabels{{"type", fmt::format("{}", key_type)}}}
, num_entries_written{"storage_database_num_entries_written",
                      MetricLabels{{"type", fmt::format("{}", key_type)}}} {}

void ForEachStorageKeyType(FunctionView<void(StorageKeyType)> func) {
  for (std::size_t i = 0; i < static_cast<std::size_t>(StorageKeyType::kNumValues); i++) {
    if (!magic_enum::enum_contains<StorageKeyType>(i) ||
        static_cast<StorageKeyType>(i) == StorageKeyType::kNumValues) {
      // This is not a valid storage key type.
      continue;
    }

    func(static_cast<StorageKeyType>(i));
  }
}

}  // namespace somnia
