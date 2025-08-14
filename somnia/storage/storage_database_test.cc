#include "somnia/storage/storage_database.h"

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/storage/storage_archive_manager.h"
#include "somnia/storage/storage_key.h"
#include "somnia/test/common.h"
#include "somnia/transport/http_server.h"
#include "somnia/transport/peer_network.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

static constexpr StorageKeyType kProtocolTemporaryKeyType = StorageKeyType::SNAPSHOT_BLOB;
static constexpr StorageKeyType kProtocolPermanentKeyType = StorageKeyType::GENESIS_SNAPSHOT_BLOB;
static constexpr StorageKeyType kHistoryKeyType =
    StorageKeyType::HISTORICAL_TRANSACTION_BUNDLE_POINTERS;

std::string RandomValue(std::size_t size) {
  std::string value;
  value.resize(size, 'a');
  GenerateRandomBytes(ByteSpan(reinterpret_cast<std::uint8_t*>(value.data()), value.size()));
  return value;
}

// Implement the serialiser for StorageDatabaseProtocolSharingMessage to just serialise it directly.
template <>
inline void ProtocolMessageSerialiser<StorageDatabaseProtocolSharingMessage>::EncodeProtocolMessage(
    smash::SmashEncoder& encoder, const StorageDatabaseProtocolSharingMessage& message) {
  encoder.Write(message);
}

// And create a `StorageDatabaseProtocolSharingMessageSender` that can use this serialiser.
struct TestStorageDatabaseProtocolSharingMessageSender
: StorageDatabaseProtocolSharingMessageSender {
  void SendMessageToPeer(ProtocolOutgoingRouter& protocol_outgoing_router, const Address& peer,
                         const StorageDatabaseProtocolSharingMessage& message) override {
    protocol_outgoing_router.SendMessageToPeer(peer, message);
  }

  void SendMessageToPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                          const std::vector<Address>& peers,
                          const StorageDatabaseProtocolSharingMessage& message) override {
    protocol_outgoing_router.BroadcastMessageToPeers(peers, message);
  }

  void BroadcastMessageToAllPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                                  const StorageDatabaseProtocolSharingMessage& message) override {
    protocol_outgoing_router.BroadcastMessageToAllPeers(message);
  }
};

TEST(StorageDatabaseTest, Pruning) {
  // Create a storage database, with a target database size of 500KB.
  StorageDatabaseParameters parameters;
  parameters.local_parameters.prune_check_interval_ms = 0;
  // This significantly speeds up the tests.
  parameters.local_parameters.wait_for_in_memory_flushes = false;
  parameters.local_parameters.target_database_size_bytes = 5000000;
  // Make sure PROTOCOL_TEMPORARY data is kept for 60 epochs.
  parameters.protocol_parameters.protocol_temporary_min_age_in_epochs = 60;
  StorageDatabase database{NewTestWorkDir("storage_db"), parameters};

  // This adds 100KB of data per epoch, roughly proportional to the data we expect in each storage
  // class. In this test we use decimal KB as it is easier to interpret the actual amount of disk
  // space saved.
  auto add_keys_in_epoch = [&](EpochNumber epoch_number) {
    database.SetData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number),
                     RandomValue(1000));
    database.SetData(StorageKey::KeyFromInt(kProtocolPermanentKeyType, epoch_number),
                     RandomValue(1000));
    database.SetData(StorageKey::KeyFromInt(kHistoryKeyType, epoch_number), RandomValue(98000));
    database.EpochFinished(epoch_number, HashFromInt(epoch_number));
  };

  // Run 100 epochs, adding 100KB in each epoch, split across storage classes.
  for (EpochNumber epoch_number = 0; epoch_number < 100; epoch_number++) {
    add_keys_in_epoch(epoch_number);
  }

  // Make sure each epoch is considered finished.
  for (EpochNumber epoch_number = 0; epoch_number < 100; epoch_number++) {
    ASSERT_EQ(database.GetFinalLedgerBlockHashInFinishedEpoch(epoch_number),
              Optional(HashFromInt(epoch_number)));
  }

  // Then flush all in memory data.
  database.FlushAllInMemoryData();

  // Make sure we can still access all data.
  for (EpochNumber epoch_number = 0; epoch_number < 100; epoch_number++) {
    ASSERT_TRUE(database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number)));
    ASSERT_TRUE(database.HasData(StorageKey::KeyFromInt(kProtocolPermanentKeyType, epoch_number)));
    ASSERT_TRUE(database.HasData(StorageKey::KeyFromInt(kHistoryKeyType, epoch_number)));
  }

  // Then tick the database, which should attempt to prune the database to 500KB, which is half of
  // the epochs.
  database.Tick();

  std::uint64_t num_present_history_epochs = 0;
  for (EpochNumber epoch_number = 0; epoch_number < 100; epoch_number++) {
    // The last 60 epochs should have PROTOCOL_TEMPORARY data, but the rest is allowed to have been
    // removed.
    if (epoch_number >= 40) {
      ASSERT_TRUE(
          database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number)));
    }

    // All PROTOCOL_PERMANENT data should have been kept.
    ASSERT_TRUE(database.HasData(StorageKey::KeyFromInt(kProtocolPermanentKeyType, epoch_number)));

    // Around half of the epochs should not have history data, but its non-deterministic exactly
    // which key gets pruned due to it depending on RocksDB compaction.
    if (database.HasData(StorageKey::KeyFromInt(kHistoryKeyType, epoch_number))) {
      num_present_history_epochs++;
    }
  }
  ASSERT_LT(num_present_history_epochs, 70);

  // Add 100 more epochs.
  for (EpochNumber epoch_number = 100; epoch_number < 200; epoch_number++) {
    add_keys_in_epoch(epoch_number);
  }

  // And tick again.
  database.Tick();

  // And make sure only the most recent epochs are kept.
  num_present_history_epochs = 0;
  for (EpochNumber epoch_number = 100; epoch_number < 200; epoch_number++) {
    // The last 60 epochs should have PROTOCOL_TEMPORARY data, but the rest is allowed to have been
    // removed.
    if (epoch_number >= 140) {
      ASSERT_TRUE(
          database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number)));
    }

    // All PROTOCOL_PERMANENT data should have been kept.
    ASSERT_TRUE(database.HasData(StorageKey::KeyFromInt(kProtocolPermanentKeyType, epoch_number)));

    // Around half of the new epochs should not have history data, but its non-deterministic exactly
    // which key gets pruned due to it depending on RocksDB compaction.
    if (database.HasData(StorageKey::KeyFromInt(kHistoryKeyType, epoch_number))) {
      num_present_history_epochs++;
    }
  }
  ASSERT_LT(num_present_history_epochs, 70);
}

TEST(StorageDatabaseTest, KeyTouching) {
  // Create a storage database, with a target database size of 1KB.
  StorageDatabaseParameters parameters;
  parameters.local_parameters.prune_check_interval_ms = 0;
  // This significantly speeds up the tests.
  parameters.local_parameters.wait_for_in_memory_flushes = false;
  parameters.local_parameters.target_database_size_bytes = 1000;
  // Make sure PROTOCOL_TEMPORARY data is kept for 10 epochs.
  parameters.protocol_parameters.protocol_temporary_min_age_in_epochs = 10;
  StorageDatabase database{NewTestWorkDir("storage_db"), parameters};

  // This adds 10KB of PROTOCOL_TEMPORARY data per epoch.
  auto add_keys_in_epoch = [&](EpochNumber epoch_number) {
    database.SetData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number),
                     RandomValue(10000));
    database.EpochFinished(epoch_number, HashFromInt(epoch_number));
  };

  // Run 20 epochs.
  for (EpochNumber epoch_number = 0; epoch_number < 20; epoch_number++) {
    add_keys_in_epoch(epoch_number);
  }

  // Then flush all in memory data.
  database.FlushAllInMemoryData();

  // Then touch the key for epoch 3.
  database.TouchProtocolTemporaryKey(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, 3));

  // Make sure we can still access all data.
  std::vector<StorageValue> values_before_prune;
  for (EpochNumber epoch_number = 0; epoch_number < 20; epoch_number++) {
    ASSERT_TRUE(database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number)));
    database.GetDataChecked(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number),
                            values_before_prune.emplace_back());
  }

  // Then tick the database, which should attempt to prune the database to 10KB, but keeping the
  // last 10 epochs.
  database.Tick();
  database.ForceFullCompaction();

  // Tick again, to make sure more data is not deleted.
  database.Tick();
  database.ForceFullCompaction();

  for (EpochNumber epoch_number = 0; epoch_number < 20; epoch_number++) {
    // The last 10 epochs should have PROTOCOL_TEMPORARY data, but the rest is allowed to have been
    // removed, except epoch 3, which has been touched.
    if (epoch_number >= 10 || epoch_number == 3) {
      ASSERT_TRUE(
          database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number)));

      StorageValue value_after_prune;
      database.GetDataChecked(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, epoch_number),
                              value_after_prune);
      ASSERT_BYTES_EQ(StringViewToByteSpan(value_after_prune),
                      StringViewToByteSpan(values_before_prune[epoch_number]));
    }
  }
}

TEST(StorageDatabaseTest, ReadOnly) {
  // Create a writable storage database.
  std::string database_path = NewTestWorkDir("storage_db");
  StorageDatabase writable_database{database_path, {}, false};

  // Add a key protocol key (which gets placed on the WAL and is therefore visible to the
  // read-only database).
  writable_database.SetData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, 0),
                            RandomValue(10000));
  ASSERT_TRUE(writable_database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, 0)));

  // Finish the epoch.
  writable_database.EpochFinished(0, HashFromInt(0));

  // Then open a read-only database over the same path.
  StorageDatabase read_database{database_path, {}, true};

  // And try and read the value.
  ASSERT_TRUE(read_database.HasData(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, 0)));

  // And try and read the finalised epoch.
  ASSERT_EQ(read_database.GetFinalLedgerBlockHashInFinishedEpoch(0), Optional(HashFromInt(0)));
}

TEST(StorageDatabaseTest, DuplicateEpochs) {
  // If the node restarts from a new epoch (e.g. it has stalled), the storage database can get told
  // it has finished out of order epochs. Make sure this does not crash.
  StorageDatabaseParameters parameters;
  parameters.local_parameters.wait_for_in_memory_flushes = false;
  StorageDatabase database{NewTestWorkDir("storage_db"), parameters};

  // Finish 10 epochs.
  for (std::size_t i = 0; i < 10; i++) {
    database.EpochFinished(i, HashFromInt(i));
  }

  // Verify the epochs.
  for (std::size_t i = 0; i < 10; i++) {
    ASSERT_EQ(database.GetFinalLedgerBlockHashInFinishedEpoch(i), Optional(HashFromInt(i)));
  }

  // Then "re-finish" the last 5, simulating if the chain went back to epoch 5.
  for (std::size_t i = 5; i < 10; i++) {
    database.EpochFinished(i, HashFromInt(1000 + i));
  }

  // Verify the epochs.
  for (std::size_t i = 0; i < 10; i++) {
    ASSERT_EQ(database.GetFinalLedgerBlockHashInFinishedEpoch(i),
              Optional(HashFromInt(i < 5 ? i : 1000 + i)));
  }
}

TEST(StorageDatabaseTest, StorageArchive) {
  // Create a storage database to create an archive.
  StorageDatabase export_database{NewTestWorkDir("storage_db"), {}};

  // Create some keys which will be placed into an archive.
  std::vector<StorageKey> added_keys;
  std::vector<StorageValue> added_values;
  for (std::size_t i = 0; i < 10; i++) {
    added_keys.emplace_back(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, i));
    added_values.emplace_back(RandomValue(1000));
    export_database.SetData(added_keys.back(), added_values.back());
  }

  // Create an archive.
  std::string archive_file = fmt::format("{}/test.bin", NewTestWorkDir("storage_archive").string());
  export_database.CreateStorageArchive(added_keys, archive_file);

  // Then create a different database to import the archive.
  StorageDatabase import_database{NewTestWorkDir("storage_db"), {}};

  // Setup protocol sharing of the key type.
  UntrustedStorageDatabaseValidator mock_protocol_validator;
  MockedPeerNetworkTransport peer_network_transport;
  TestStorageDatabaseProtocolSharingMessageSender message_sender;
  import_database.SetupProtocolSharing(AddressFromInt(1), peer_network_transport, message_sender);
  import_database.AddValidator(kProtocolTemporaryKeyType, mock_protocol_validator);
  import_database.AllowProtocolSharing(kProtocolTemporaryKeyType);

  // And load the archive, which should succeed.
  ASSERT_TRUE(import_database.LoadStorageArchive(archive_file));

  // This should have loaded all of the correct values.
  for (std::size_t i = 0; i < 10; i++) {
    StorageValue value;
    ASSERT_TRUE(import_database.GetData(added_keys[i], value));
    ASSERT_BYTES_EQ(value, added_values[i]);
  }

  // Stop the protocol sharing so that the network transport can be shutdown.
  import_database.StopProtocolSharing();
}

TEST(StorageDatabaseTest, TimestampContinuesFromArchive) {
  // Create a storage database that will create an archive
  StorageDatabase export_database{NewTestWorkDir("storage_db"), {}};

  // Finish a few epochs.
  for (std::size_t i = 0; i < 10; i++) {
    export_database.EpochFinished(i, HashFromInt(i));
  }

  // Set some values in this epoch.
  std::vector<StorageKey> keys;
  std::vector<StorageValue> initial_values;
  for (std::size_t i = 0; i < 10; i++) {
    keys.emplace_back(StorageKey::KeyFromInt(kProtocolTemporaryKeyType, i));
    initial_values.emplace_back(RandomValue(1000));
    export_database.SetData(keys.back(), initial_values.back());
  }

  // Create an archive.
  std::string archive_file = fmt::format("{}/test.bin", NewTestWorkDir("storage_archive").string());
  export_database.CreateStorageArchive(keys, archive_file);

  // Then create a different database to import the archive.
  StorageDatabase import_database{NewTestWorkDir("storage_db"), {}};

  // Setup protocol sharing of the key type.
  UntrustedStorageDatabaseValidator mock_protocol_validator;
  MockedPeerNetworkTransport peer_network_transport;
  TestStorageDatabaseProtocolSharingMessageSender message_sender;
  import_database.SetupProtocolSharing(AddressFromInt(1), peer_network_transport, message_sender);
  import_database.AddValidator(kProtocolTemporaryKeyType, mock_protocol_validator);
  import_database.AllowProtocolSharing(kProtocolTemporaryKeyType);

  // And load the archive, which should succeed.
  ASSERT_TRUE(import_database.LoadStorageArchive(archive_file));

  // This should have loaded all of the correct values.
  for (std::size_t i = 0; i < 10; i++) {
    StorageValue value;
    ASSERT_TRUE(import_database.GetData(keys[i], value));
    ASSERT_BYTES_EQ(value, initial_values[i]);
  }

  // Then overwrite each value slot with a new value on epoch 0.
  std::vector<StorageValue> new_values;
  for (const StorageKey& key : keys) {
    new_values.emplace_back(RandomValue(1000));
    import_database.SetData(key, new_values.back());
  }

  // Assert that queries on this epoch reads the latest values, as it should respect the internal
  // StorageDatabase timestamp.
  for (std::size_t i = 0; i < 10; i++) {
    StorageValue value;
    ASSERT_TRUE(import_database.GetData(keys[i], value));
    ASSERT_BYTES_EQ(value, new_values[i]);
  }

  // Stop the protocol sharing so that the network transport can be shutdown.
  import_database.StopProtocolSharing();
}

TEST(StorageDatabaseTest, GetAllVersions) {
  // Create a storage database.
  StorageDatabase database{NewTestWorkDir("storage_db"), {}};

  // Write some keys.
  for (std::size_t i = 0; i < 10; i++) {
    database.SetData(StorageKey::KeyFromInt(kHistoryKeyType, i), "final");
  }
  database.FlushAllInMemoryData();

  // Load all versions of these keys.
  for (std::size_t i = 0; i < 10; i++) {
    std::vector<std::string> all_versions;
    database.ForEachVersionOfData(StorageKey::KeyFromInt(kHistoryKeyType, i),
                                  [&](const StorageValue& value) {
                                    all_versions.emplace_back(value);
                                    return true;
                                  });
    ASSERT_THAT(all_versions, ::testing::ElementsAre("final"));
  }

  // Write the same keys again.
  for (std::size_t i = 0; i < 10; i++) {
    database.SetData(StorageKey::KeyFromInt(kHistoryKeyType, i), "final2");
  }
  database.FlushAllInMemoryData();

  // Load all versions of these keys.
  for (std::size_t i = 0; i < 10; i++) {
    std::vector<std::string> all_versions;
    database.ForEachVersionOfData(StorageKey::KeyFromInt(kHistoryKeyType, i),
                                  [&](const StorageValue& value) {
                                    all_versions.emplace_back(value);
                                    return true;
                                  });
    ASSERT_THAT(all_versions, ::testing::ElementsAre("final2", "final"));
  }

  // Write the same keys multiple times without flushing.
  for (std::size_t i = 0; i < 10; i++) {
    database.SetData(StorageKey::KeyFromInt(kHistoryKeyType, i), "final2 (1)");
    database.SetData(StorageKey::KeyFromInt(kHistoryKeyType, i), "final2 (1) last copy");
  }

  // Load all versions of these keys.
  for (std::size_t i = 0; i < 10; i++) {
    std::vector<std::string> all_versions;
    database.ForEachVersionOfData(StorageKey::KeyFromInt(kHistoryKeyType, i),
                                  [&](const StorageValue& value) {
                                    all_versions.emplace_back(value);
                                    return true;
                                  });
    ASSERT_THAT(all_versions,
                ::testing::ElementsAre("final2 (1) last copy", "final2 (1)", "final2", "final"));
  }

  // Get the latest version of these keys.
  for (std::size_t i = 0; i < 10; i++) {
    std::string value;
    ASSERT_TRUE(database.GetData(StorageKey::KeyFromInt(kHistoryKeyType, i), value));
    ASSERT_EQ(value, "final2 (1) last copy");
  }
}

TEST(StorageDatabaseTest, Backup) {
  // Create a storage database that will be backed up.
  StorageDatabaseParameters backup_parameters;
  backup_parameters.local_parameters.backup_directory = NewTestWorkDir("backup");
  backup_parameters.local_parameters.backup_epoch_interval = 1;
  std::unique_ptr<StorageDatabase> backup_database =
      std::make_unique<StorageDatabase>(NewTestWorkDir("storage_db"), backup_parameters);

  // Set some values.
  std::vector<StorageKey> keys;
  std::vector<StorageValue> values;
  for (std::size_t i = 0; i < 10; i++) {
    keys.emplace_back(StorageKey::KeyFromInt(kProtocolPermanentKeyType, i));
    values.emplace_back(RandomValue(1000));
    backup_database->SetData(keys.back(), values.back());
  }

  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Finish the epoch, this must create a backup.
  backup_database->EpochFinished(1, HashFromInt(1));

  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Destroy the backup database. This blocks on the backup finishing.
  backup_database.reset();

  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Then restore from this backup into a new directory.
  std::string restore_directory = fmt::format("{}/restored", NewTestWorkDir("restore").string());
  StorageDatabase::RestoreStorageDatabaseFromBackup(
      *backup_parameters.local_parameters.backup_directory, restore_directory);

  // And open this database.
  StorageDatabase restored_database{restore_directory, {}};

  // And expect the same keys to be present.
  for (std::size_t i = 0; i < 10; i++) {
    StorageValue value;
    ASSERT_TRUE(restored_database.GetData(keys[i], value));
    ASSERT_BYTES_EQ(value, values[i]);
  }
}

TEST(StorageDatabaseTest, TarArchive) {
  std::vector<StorageKey> keys;
  std::vector<StorageValue> values;
  std::string path_a = NewTestWorkDir("storage_db");
  {
    StorageDatabase storage_database{path_a, {}};
    // Set some values.
    for (std::size_t j = 0; j < 10; j++) {
      keys.emplace_back(StorageKey::KeyFromInt(kHistoryKeyType, j));
      values.emplace_back(RandomValue(1000));
      storage_database.SetData(keys.back(), values.back());
    }
  }
  StorageArchiveManager::BackupToTar(path_a, fmt::format("{}/archive.tar", path_a));

  std::string path_b = NewTestWorkDir("storage_db");
  StorageArchiveManager::RestoreFromTar(path_b, fmt::format("{}/archive.tar", path_a), false);

  // Check the restored database can be opened and contains the correct keys/values.
  StorageDatabase storage_database{path_b, {}};
  for (int i = 0; i < keys.size(); i++) {
    StorageValue value;
    ASSERT_TRUE(storage_database.GetData(keys[i], value));
    ASSERT_EQ(value, values[i]);
  }
}