#pragma once

#include "somnia/lib/blake.h"
#include "somnia/lib/common.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/protocol/resource_system_parameters.h"
#include "storage_archive_source.h"
#include "storage_database_protocol_sharing.h"
#include "storage_key.h"
#include "storage_parameters.h"

namespace somnia {

// The application can add a "validator" for a given key type. This is a requirement for the key to
// be requestable over the network, or loaded from a storage archive. This validation means we can
// load values from untrusted sources, and validate them ourselves.
struct StorageDatabaseValidator {
  virtual ~StorageDatabaseValidator() = default;

  // This must be callable from any thread.
  virtual bool ValidateValue(const StorageKey& key, StorageValueView value) = 0;
};
// This validator will pass any value.
struct UntrustedStorageDatabaseValidator : StorageDatabaseValidator {
  virtual bool ValidateValue(const StorageKey& key, StorageValueView value) override {
    return true;
  }
};

// The StorageDatabase is where we place all state that is not the actual world state (i.e. the Ice
// databases). This includes data chain blocks, ledger blocks, transactions, transaction receipts,
// etc.
//
// We then read from the StorageDatabase when serving API requests, or reading data required for the
// protocol, such as data chain blocks.
//
// The keys added are defined in `StorageKey`. They are a known enum (`StorageKeyType`), and 32
// bytes of data. The values are arbitrary sized byte strings.
//
// The majority of methods (documented inline) are thread safe, so we just share a single
// StorageDatabase across the codebase.
//
// # Pruning and storage classes
//
// The StorageDatabase generally contains data which is added and not updated (such as hash
// addressed data), and data that can grow very quickly (for example all transaction receipts). The
// StorageDatabase therefore supports pruning the data which is added to, in order to fit a target
// disk size set in the parameters.
//
// We are, however, required to keep some types of data (which we refer to as "protocol temporary"
// data), for at least N epochs, defined in the storage parameters. We are also required to keep
// some types of data forever, which we refer to as "protocol permanent" data. The rest of the data
// does not have to be kept for the protocol to operate, but is useful data to serve API requests.
// We call this "history" data. Each key type is associated one of these "storage classes" in
// `GetStorageClassOfKeyType`.
//
// Every tick, the storage database then checks its own disk size, and if it is over the target it
// tries to prune enough data to come under the target, such that the above storage class rules are
// obeyed.
//
// # Sharing protocol data
//
// The StorageDatabase has an additional feature: if the database is missing some "protocol
// temporary" or "protocol permanent" data, the caller can choose to request that data from some
// node in the network. The StorageDatabase handles all of this, and internally uses a
// ResourceSystem to actually do the sharing.
//
// The protocol requires nodes to keep this protocol data for at least some number of epochs, so as
// long as the node is up to date, it is able to assume nodes in the network representing 2f + 1
// votes will contain the data they are looking for, so long as the node is asking for the data due
// to something that has reached consensus.
//
// # Implementation
//
// The StorageDatabase stores all of its data in a separate RocksDB database for each
// StorageKeyType.
//
// Typically, RocksDB stores its data in a log-structured-merge-tree (LSM), which requires it to
// rewrite the data when it "compacts" data into lower levels. This rewriting is called "write
// amplification". It is bad for SSD health, but it also multiplies the disk bandwidth that we need
// in the steady state. This is a problem for our use case, because we are putting a high write
// bandwidth through this database.
//
// To help this, RocksDB has an optional feature called BlobDB, which stores the data in separate
// files (called blob files), and instead just keeps a pointer to the file in the LSM tree, so that
// recompacting that tree is very low bandwidth.
//
// We therefore use BlobDB, so all of our keys that are larger than some small limit are kept as
// blobs. We have had to modify RocksDB slightly to avoid rewriting the blob files during
// compaction, while still garbage collecting them from the disk.
//
// We then also do things slightly unusually to support the separate pruning types of each storage
// class. RocksDB has a FIFO mode, which we could have used on some storage classes with separate
// column families. However, the built in FIFO mode keeps a very shallow tree, which is a problem
// for read speed, and it does not play nicely with the custom "minimum epoch" logic we have for the
// PROTOCOL_TEMPORARY data.
//
// We instead use the normal LSM compaction mode, but run a custom "compaction filter", which prunes
// out data based on the epoch it was added in, during compaction. We track the epoch it was added
// in by using RocksDB's user-defined timestamps, and reading those timestamps during compaction
// filtering.
//
// When the database disk size exceeds the threshold, we then update which epochs we want to prune
// out, and run a full manual compaction.
//
struct StorageDatabase {
  struct RocksDbImpl;

  StorageDatabase(const std::string& database_directory,
                  const StorageDatabaseParameters& parameters, bool read_only = false);
  ~StorageDatabase();

  NON_COPYABLE_OR_MOVABLE(StorageDatabase);

  // If added for a storage key type, this StorageDatabase will be able to share keys of this type,
  // and use the given validator to validate data received from other nodes or storage archives.
  //
  // The validator must outlive this storage database. This method is not thread safe with any other
  // methods.
  void AddValidator(StorageKeyType key_type, StorageDatabaseValidator& validator);

  // The StorageDatabase can optionally be setup to be able to request and share protocol storage
  // class entries with other nodes on the network. The `peer_network_transport` and
  // `message_sender` must outlive the storage database, or the first call to `StopProtocolSharing`.
  void SetupProtocolSharing(const Address& our_address,
                            PeerNetworkTransportInterface& peer_network_transport,
                            StorageDatabaseProtocolSharingMessageSender& message_sender);
  // The caller can optionally call this to shutdown all accesses to `peer_network_transport` and
  // `message_sender`, meaning those can be destroyed after this call. This is not thread safe with
  // any other methods.
  void StopProtocolSharing();

  // If called, the node will share this key type for any requests for protocol data from other
  // nodes. A validator must have been added for this key type in order to call this.
  // SetupProtocolSharing must have already been called.
  void AllowProtocolSharing(StorageKeyType key_type);

  // These methods must be called from the same thread, but they can be called concurrently with the
  // fully thread safe methods.
  void Tick();
  // This is called when an epoch is finished, along with the ledger block hash of the last block in
  // the epoch. All writes made after this call are considered part of the next epoch, until this is
  // called again. All writes from the finished epoch are committed to disk.
  //
  // This is only called after all ledger blocks in this epoch have been executed and then written
  // to the storage database, as well as the PBFT finalised network receipt for this epoch. A node
  // can then use `GetFinalLedgerBlockHashInFinishedEpoch` to discover for which epochs this is
  // locally true.
  void EpochFinished(EpochNumber epoch_number, Hash final_ledger_block_hash);

  // The following methods are fully thread safe.
  void ReceivedProtocolSharingMessage(StorageDatabaseProtocolSharingMessage message);
  NO_DISCARD bool GetOrRequestProtocolData(const StorageKey& key, StorageValue& value,
                                           bool disable_peer_requesting = false);
  void RequestProtocolData(const StorageKey& key, bool skip_presence_check = false);
  // All of the keys must be of the same storage key type.
  void RequestProtocolDataBulk(Span<const StorageKey> keys, bool skip_presence_check = false);
  NO_DISCARD bool GetData(const StorageKey& key, StorageValue& value);
  Result<void> TryGetData(const StorageKey& key, StorageValue& value);
  // All keys must be of the same key type.
  void GetDataBulk(
      Span<const StorageKey> keys,
      std::function<void(std::size_t, std::size_t, std::vector<Optional<StorageValue>>&)> callback);
  void GetDataChecked(const StorageKey& key, StorageValue& value);
  StorageValue GetDataChecked(const StorageKey& key);
  std::string GetDatabaseDirectory();
  // This will call the given callback for all values ever set with `SetData` for this key, that
  // have not yet been pruned. The versions are called from most recent to oldest. If the callback
  // returns false, the iteration will stop. If the value is not present, the callback will not be
  // called.
  void ForEachVersionOfData(const StorageKey& key,
                            FunctionView<bool(const StorageValue&)> on_value);
  NO_DISCARD bool HasData(const StorageKey& key);
  void HasDataBulk(Span<const StorageKey> keys, Span<std::uint8_t> result_per_key);
  void SetData(const StorageKey& key, const StorageValueView& value);
  void SetData(const StorageKey& key, ByteSpanConst value);
  // This will treat this key as if it was just added for the purposes of pruning PROTOCOL_TEMPORARY
  // data.
  void TouchProtocolTemporaryKey(const StorageKey& key);
  // This is a bulk method for `TouchProtocolTemporaryKey`, which is a lot more efficient when used
  // with lots of keys. All keys must be of the same key type.
  void TouchProtocolTemporaryKeys(Span<const StorageKey> keys);
  void FlushAllInMemoryData();
  void FlushInMemoryData(const std::vector<StorageKeyType>& storage_key_types);
  // This will force a RocksDB compaction on all databases. This is used during testing.
  void ForceFullCompaction();
  // This will return the ledger block hash of the final block in the epoch, iff the epoch was
  // committed to disk after it finished.
  Optional<Hash> GetFinalLedgerBlockHashInFinishedEpoch(EpochNumber epoch_number);
  // A storage archive is a list of storage keys and values that are stored into a file. These can
  // then be loaded into another storage database which will validate and then store these values.
  //
  // All storage keys must locally exist, otherwise this will return false. The caller can also
  // optionally pass additional keys that are not in this storage database.
  bool CreateStorageArchive(
      std::vector<StorageKey> storage_keys, const std::string& output_file_path,
      const std::vector<std::pair<StorageKey, StorageValue>>& additional_entries = {});
  // Only storage keys which have a protocol validator can be loaded into a storage database. This
  // node will locally validate all values so there is no need to trust the creator of this archive
  // for safety (or liveness as the node can still request keys from the network).
  bool LoadStorageArchive(const std::string& archive_file_path);
  // If archive downloading is enabled, this will attempt to asynchronously download the archive,
  // and load it into the storage database if successful. `GetNumStorageArchiveRequestFailures` will
  // only be incremented on failure if `count_failure` is true.
  void RequestStorageArchive(const std::string& archive_folder, const Hash& archive_hash,
                             bool count_failure = true);
  // This will check if there is currently an archive request in-flight.
  bool IsStorageArchiveRequestInFlight(const std::string& archive_folder, const Hash& archive_hash);
  std::uint64_t GetNumInFlightStorageArchiveRequests() const;
  std::uint64_t GetNumStorageArchiveRequestFailures() const;
  // This will restore a storage database backup taken using the `backup_epoch_interval` parameter
  // into the target directory, which will then be a valid storage database path. This will use the
  // latest backup for each storage key type, and will exit fatally if the target directory exists.
  static void RestoreStorageDatabaseFromBackup(const std::string& backup_directory,
                                               const std::string& target_directory);
  // These are helpers that get and set smash serialised keys. We only place keys into the
  // storage database ourselves, and we validate all keys added from other nodes, so we can
  // assume the smash deserialisation will succeed.
  template <typename T>
    requires(smash::IsValidSmashType<T>)
  NO_DISCARD bool GetOrRequestSmashProtocolData(const StorageKey& key, T& value,
                                                bool disable_peer_requesting = false) {
    static thread_local StorageValue serialised_value;
    if (!GetOrRequestProtocolData(key, serialised_value, disable_peer_requesting)) {
      return false;
    }

    smash::DeserialiseFromBufferChecked(StringViewToByteSpan(serialised_value), value);
    return true;
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  NO_DISCARD bool GetSmashData(const StorageKey& key, T& value) {
    static thread_local StorageValue serialised_value;
    if (!GetData(key, serialised_value)) {
      return false;
    }

    smash::DeserialiseFromBufferChecked(StringViewToByteSpan(serialised_value), value);
    return true;
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  Optional<T> GetSmashData(const StorageKey& key) {
    T value;
    if (GetSmashData(key, value)) {
      return value;
    } else {
      return std::nullopt;
    }
  }

  // All keys must be of the same key type.
  template <typename T>
    requires(smash::IsValidSmashType<T>)
  void GetSmashDataBulk(Span<const StorageKey> keys, Span<Optional<T>> values) {
    RELEASE_ASSERT(keys.size() == values.size());

    std::size_t index = 0;
    GetDataBulk(keys,
                [&](std::size_t /*from_index*/, std::size_t /*to_index*/,
                    const std::vector<Optional<StorageValue>>& serialised_values) {
                  for (std::size_t i = 0; i < serialised_values.size(); ++i) {
                    if (serialised_values[i]) {
                      values[index].emplace();
                      smash::DeserialiseFromBufferChecked(
                          StringViewToByteSpan(*serialised_values[i]), *values[index]);
                    } else {
                      values[index].reset();
                    }
                    ++index;
                  }
                });
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  T GetSmashDataOrDefault(const StorageKey& key, const T& default_value) {
    static thread_local StorageValue serialised_value;
    if (!GetData(key, serialised_value)) {
      return default_value;
    }

    T value;
    smash::DeserialiseFromBufferChecked(StringViewToByteSpan(serialised_value), value);
    return value;
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  void GetSmashDataChecked(const StorageKey& key, T& value) {
    static thread_local StorageValue serialised_value;
    GetDataChecked(key, serialised_value);
    smash::DeserialiseFromBufferChecked(StringViewToByteSpan(serialised_value), value);
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  T GetSmashDataChecked(const StorageKey& key) {
    T value;
    GetSmashDataChecked(key, value);
    return value;
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  Result<void> TryGetSmashData(const StorageKey& key, T& value) {
    static thread_local StorageValue serialised_value;
    TRY(TryGetData(key, serialised_value));
    smash::DeserialiseFromBufferChecked(StringViewToByteSpan(serialised_value), value);
    return ResultOk();
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  Result<T> TryGetSmashData(const StorageKey& key) {
    T value;
    TRY(TryGetSmashData(key, value));
    return value;
  }

  template <typename T>
    requires(smash::IsValidSmashType<T>)
  void SetSmashData(const StorageKey& key, const T& value) {
    SetData(key, ByteSpanToStringView(smash::SerialiseToBuffer(value)));
  }

private:
  struct PerKeyTypeMetrics {
    ThreadSafeCounterMetric<std::uint64_t> num_bytes_read;
    ThreadSafeCounterMetric<std::uint64_t> num_entries_read;
    ThreadSafeCounterMetric<std::uint64_t> num_bytes_written;
    ThreadSafeCounterMetric<std::uint64_t> num_entries_written;

    PerKeyTypeMetrics(StorageKeyType key_type);
  };

  // This is data stored in the database for each epoch when it finishes.
  struct EpochData {
    // The last ledger block hash of this epoch.
    Hash final_ledger_block_hash;

    auto CollectProperties() const {
      return smash::Properties(smash::Tombstone<smash::TombstonedStruct>(), final_ledger_block_hash,
                               smash::Tombstone<std::uint64_t>());
    }
  };

  std::string database_directory;
  StorageDatabaseParameters parameters;
  bool read_only;
  UnorderedMap<StorageKeyType, StorageDatabaseValidator*> validators;
  RealClock::time_point next_prune_check = RealClock::now();
  RealClock::time_point next_metrics_update = RealClock::now();
  UnorderedMap<std::string, std::unique_ptr<GaugeMetric<std::uint64_t>>> rocksdb_metrics;
  std::vector<std::unique_ptr<PerKeyTypeMetrics>> per_key_type_metrics;
  std::atomic<EpochNumber> current_epoch_number = 0;
  BackgroundShardedExecutor bulk_read_executor;
  std::unique_ptr<BackgroundThread> backup_thread;
  Optional<StorageArchiveSource> storage_archive_source;
  Optional<StorageDatabaseProtocolSharing> protocol_sharing;
  std::atomic_bool backup_in_progress = false;

  // We store the RocksDB members using the PIMPL pattern to avoid forward declaring them.
  std::unique_ptr<RocksDbImpl> rocksdb_impl;

  std::uint64_t GetActiveDatabaseSizeOnDisk(StorageKeyType storage_key_type);
  void MaybePruneDatabase();
  void OpenDatabases();
  void OpenDatabase(StorageKeyType storage_key_type);
  void CreateBackup();
  void LoadCurrentTimestampForDb(StorageKeyType key_type, std::string& timestamp_buffer);
};

}  // namespace somnia
